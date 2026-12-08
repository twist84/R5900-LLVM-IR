#include "module_builder.h"
#include "../architecture/ee_scalar_constant.h"
#include "ee_opcode.h"
#include "ee_pcsx2_timing.h"
#include "ee_runtime.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace llvm
{
std::string module_builder::block_label(uint32_t pc)
{
    // Bare label name. Definitions: "bb_0x..:"; references: "label %bb_0x.."
    char buf[32];
    std::snprintf(buf, sizeof(buf), "bb_0x%x", pc);
    return buf;
}

// Only audited, nontrapping scalar GPR lowerings. Exclude V0 writes
// because their separate trace helper can call out. No memory, COP,
// control transfer, delay slot, HI/LO or exception is batched.
static bool can_count_alu_run(const ee::s_ee_instruction& ins)
{
    using ee::e_ee_opcode;
    if (ins.valid != ee::e_ee_valid::VALID ||
        ins.flow != ee::e_ee_flow::FLOW_NONE || ins.has_delay_slot)
    {
        return false;
    }
    switch (ins.opcode)
    {
    case e_ee_opcode::OP_ADDIU: case e_ee_opcode::OP_DADDIU:
    case e_ee_opcode::OP_ANDI: case e_ee_opcode::OP_ORI:
    case e_ee_opcode::OP_XORI: case e_ee_opcode::OP_LUI:
    case e_ee_opcode::OP_SLTI: case e_ee_opcode::OP_SLTIU:
        return ins.rt != 2u;
    case e_ee_opcode::OP_SPECIAL:
        if (ins.rd == 2u)
        {
            return false;
        }
        switch (ins.funct)
        {
        case 0x00u: case 0x02u: case 0x03u:
        case 0x04u: case 0x06u: case 0x07u:
        case 0x21u: case 0x23u: case 0x24u: case 0x25u:
        case 0x26u: case 0x27u: case 0x2au: case 0x2bu:
        case 0x2du: case 0x2fu: case 0x38u: case 0x3au:
        case 0x3bu: case 0x3cu: case 0x3eu: case 0x3fu:
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

void module_builder::emit_counted_alu_run(
    const std::vector<ee::s_ee_instruction>& block, size_t first, size_t end)
{
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string fast = "alu_count_fast_" + suffix;
    const std::string slow = "alu_count_observed_" + suffix;
    const std::string merge = "alu_count_merge_" + suffix;
    const std::string counted = newtemp();
    m_out += "  " + counted + " = call i1 @ee_try_count_alu_run(ptr %rt, i64 " +
             std::to_string(end - first);
    if (m_pcsx2_shadow)
    {
        uint64_t total_weight = 0u;
        for (size_t i = first; i < end; ++i)
        {
            const uint64_t weight = ee::pcsx2_opcode_weight(block[i]);
            if (weight == 0u || total_weight > UINT64_MAX - weight)
            {
                total_weight = 0u;
                break;
            }
            total_weight += weight;
        }
        m_out += ", ptr %cpu, i64 " + std::to_string(total_weight);
    }
    m_out += ")\n";
    m_out += "  br i1 " + counted + ", label %" + fast + ", label %" + slow + "\n";

    const auto incoming_lo = m_cur_lo;
    const auto incoming_hi = m_cur_hi;
    const auto incoming_dirty_lo = m_dirty_lo;
    const auto incoming_dirty_hi = m_dirty_hi;

    m_out += fast + ":\n";
    for (size_t index = first; index < end; ++index)
    {
        emit_insn(block[index], false, 0u, false, false);
    }
    const auto fast_lo = m_cur_lo;
    const auto fast_hi = m_cur_hi;
    const auto fast_dirty_lo = m_dirty_lo;
    const auto fast_dirty_hi = m_dirty_hi;
    m_out += "  br label %" + merge + "\n";

    m_cur_lo = incoming_lo;
    m_cur_hi = incoming_hi;
    m_mmi_vectors.clear();
    m_dirty_lo = incoming_dirty_lo;
    m_dirty_hi = incoming_dirty_hi;
    m_out += slow + ":\n";
    for (size_t index = first; index < end; ++index)
    {
        emit_insn(block[index], false, 0u);
    }
    m_out += "  br label %" + merge + "\n";
    m_out += merge + ":\n";

    // The two copies have identical tracking shape. Only changed SSA
    // values need PHIs; incoming values already dominate both copies.
    assert(m_dirty_lo == fast_dirty_lo && m_dirty_hi == fast_dirty_hi);
    const auto merge_values = [&](auto& values, const auto& fast_values)
    {
        assert(values.size() == fast_values.size());
        for (auto& item : values)
        {
            const std::string& fast_value = fast_values.at(item.first);
            if (item.second != fast_value)
            {
                const std::string joined = newtemp();
                m_out += "  " + joined + " = phi i64 [ " + fast_value +
                    ", %" + fast + " ], [ " + item.second + ", %" + slow + " ]\n";
                record_bits(joined, ee::scalar_constant::common_bits(
                    value_bits(fast_value), value_bits(item.second)));
                item.second = joined;
            }
        }
    };
    merge_values(m_cur_lo, fast_lo);
    merge_values(m_cur_hi, fast_hi);
}

void module_builder::emit_block(const std::vector<ee::s_ee_instruction>& block,
                                bool /*is_last*/, uint32_t /*entry_pc*/,
                                const std::set<uint8_t>& /*live_in*/,
                                const std::set<uint8_t>& live_out,
                                uint32_t fallthrough_pc,
                                bool is_terminator,
                                bool guarded_loop_header,
                                const std::map<uint32_t, ee::s_ee_instruction>* insn_map)
{
    using ee::e_ee_opcode;
    if (block.empty()) return;
    m_out += block_label(block[0].pc);
    m_out += ":\n";

    if (guarded_loop_header)
    {
        // The host may bind a slice to the next scheduled guest event.
        // Check cumulative compatibility slots at loop headers instead of
        // adding a callback to every translated instruction.
        const uint32_t pc = block[0].pc;
        const std::string event_suffix = std::to_string(pc);
        const std::string suffix = std::to_string(pc);
        const std::string continue_label = "loop_continue_" + suffix;
        const std::string is_null = newtemp();
        const std::string event_check = "event_budget_check_" + event_suffix;
        const std::string event_yield = "event_budget_yield_" + event_suffix;
        const std::string event_continue = "event_budget_continue_" + event_suffix;
        // Both the event deadline and legacy loop safepoint require a live
        // runtime. Share this null guard so hot guest loop headers pay for it
        // once instead of once per independent guard.
        m_out += "  " + is_null + " = icmp eq ptr %rt, null\n";
        m_out += "  br i1 " + is_null + ", label %" + continue_label +
                 ", label %" + event_check + "\n";
        m_out += event_check + ":\n";
        const std::string event_slot_ptr = newtemp();
        const std::string event_slot = newtemp();
        const std::string event_deadline_ptr = newtemp();
        const std::string event_deadline = newtemp();
        const std::string event_due = newtemp();
        m_out += "  " + event_slot_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime,
                     m_reference_instruction_slots)) + "\n";
        m_out += "  " + event_slot + " = load i64, ptr " + event_slot_ptr + "\n";
        m_out += "  " + event_deadline_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime,
                     m_event_budget_slot_deadline)) + "\n";
        m_out += "  " + event_deadline + " = load i64, ptr " +
                 event_deadline_ptr + "\n";
        m_out += "  " + event_due + " = icmp uge i64 " + event_slot + ", " +
                 event_deadline + "\n";
        m_out += "  br i1 " + event_due + ", label %" + event_yield +
                 ", label %" + event_continue + "\n";
        m_out += event_yield + ":\n";
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " +
                 state_field(6) + "\n";
        m_out += "  store i32 8, ptr " + state_field(7) + "\n";
        m_out += "  ret i32 8\n";
        m_out += event_continue + ":\n";

        // This guard executes before the first instruction in an
        // intra-function loop header. It is *not* an EE exception: the
        // host receives the exact resume PC and a distinct reason.
        // Null runtime and a zero limit keep older JIT clients working.
        // Incoming predecessors must flush their architectural GPR
        // changes; emit_function_cfg seeds all GPRs live at this header.
        const std::string enabled_label = "loop_enabled_" + suffix;
        const std::string tick_label = "loop_tick_" + suffix;
        const std::string decrement_label = "loop_decrement_" + suffix;
        const std::string exhausted_label = "loop_exhausted_" + suffix;
        m_out += "  br label %" + enabled_label + "\n";
        m_out += enabled_label + ":\n";
        const std::string limit_ptr = newtemp();
        const std::string limit = newtemp();
        const std::string disabled = newtemp();
        m_out += "  " + limit_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_loop_safepoint_limit)) +
                 "\n";
        m_out += "  " + limit + " = load i32, ptr " + limit_ptr + "\n";
        m_out += "  " + disabled + " = icmp eq i32 " + limit + ", 0\n";
        m_out += "  br i1 " + disabled + ", label %" + continue_label +
                 ", label %" + tick_label + "\n";
        m_out += tick_label + ":\n";
        const std::string remaining_ptr = newtemp();
        const std::string remaining = newtemp();
        const std::string empty = newtemp();
        m_out += "  " + remaining_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_loop_safepoint_remaining)) +
                 "\n";
        m_out += "  " + remaining + " = load i32, ptr " + remaining_ptr + "\n";
        m_out += "  " + empty + " = icmp eq i32 " + remaining + ", 0\n";
        const std::string probe_check_label = "loop_probe_check_" + suffix;
        m_out += "  br i1 " + empty + ", label %" + exhausted_label +
                 ", label %" + probe_check_label + "\n";

        // Host idle-loop probe: an armed header records the budget at its
        // first visit and yields at its next visit, after exactly one real
        // iteration. Unarmed (all-zero) probes fall through unchanged.
        const std::string probe_label = "loop_probe_" + suffix;
        const std::string probe_first_label = "loop_probe_first_" + suffix;
        const std::string probe_again_label = "loop_probe_again_" + suffix;
        const std::string probe_yield_label = "loop_probe_yield_" + suffix;
        m_out += probe_check_label + ":\n";
        std::string armed;
        for (uint32_t slot = 0u; slot < 4u; ++slot)
        {
            const std::string slot_ptr = newtemp();
            const std::string slot_pc = newtemp();
            const std::string slot_hit = newtemp();
            m_out += "  " + slot_ptr + " = getelementptr i8, ptr %rt, i64 " +
                     std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_pcs) +
                                    4u * slot) + "\n";
            m_out += "  " + slot_pc + " = load i32, ptr " + slot_ptr + "\n";
            m_out += "  " + slot_hit + " = icmp eq i32 " + slot_pc + ", " +
                     std::to_string(pc) + "\n";
            if (armed.empty())
            {
                armed = slot_hit;
            }
            else
            {
                const std::string combined = newtemp();
                m_out += "  " + combined + " = or i1 " + armed + ", " +
                         slot_hit + "\n";
                armed = combined;
            }
        }
        m_out += "  br i1 " + armed + ", label %" + probe_label +
                 ", label %" + decrement_label + "\n";
        m_out += probe_label + ":\n";
        const std::string state_ptr = newtemp();
        const std::string state = newtemp();
        const std::string first_visit = newtemp();
        m_out += "  " + state_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_state)) +
                 "\n";
        m_out += "  " + state + " = load i32, ptr " + state_ptr + "\n";
        m_out += "  " + first_visit + " = icmp eq i32 " + state + ", 0\n";
        m_out += "  br i1 " + first_visit + ", label %" + probe_first_label +
                 ", label %" + probe_again_label + "\n";
        m_out += probe_first_label + ":\n";
        const std::string hit_ptr = newtemp();
        const std::string budget_ptr = newtemp();
        m_out += "  store i32 1, ptr " + state_ptr + "\n";
        m_out += "  " + hit_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_hit_pc)) +
                 "\n";
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + hit_ptr + "\n";
        m_out += "  " + budget_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_remaining)) +
                 "\n";
        m_out += "  store i32 " + remaining + ", ptr " + budget_ptr + "\n";
        m_out += "  br label %" + decrement_label + "\n";
        m_out += probe_again_label + ":\n";
        const std::string hit_again_ptr = newtemp();
        const std::string hit_pc = newtemp();
        const std::string one_state = newtemp();
        const std::string same_pc = newtemp();
        const std::string yield_now = newtemp();
        m_out += "  " + hit_again_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_hit_pc)) +
                 "\n";
        m_out += "  " + hit_pc + " = load i32, ptr " + hit_again_ptr + "\n";
        m_out += "  " + one_state + " = icmp eq i32 " + state + ", 1\n";
        m_out += "  " + same_pc + " = icmp eq i32 " + hit_pc + ", " +
                 std::to_string(pc) + "\n";
        m_out += "  " + yield_now + " = and i1 " + one_state + ", " + same_pc + "\n";
        m_out += "  br i1 " + yield_now + ", label %" + probe_yield_label +
                 ", label %" + decrement_label + "\n";
        m_out += probe_yield_label + ":\n";
        const std::string probe_pc_ptr = state_field(6);
        const std::string probe_reason_ptr = state_field(7);
        m_out += "  store i32 2, ptr " + state_ptr + "\n";
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + probe_pc_ptr + "\n";
        m_out += "  store i32 6, ptr " + probe_reason_ptr + "\n";
        m_out += "  ret i32 6\n";

        m_out += decrement_label + ":\n";
        const std::string decremented = newtemp();
        m_out += "  " + decremented + " = sub i32 " + remaining + ", 1\n";
        m_out += "  store i32 " + decremented + ", ptr " + remaining_ptr + "\n";
        m_out += "  br label %" + continue_label + "\n";
        m_out += exhausted_label + ":\n";
        const std::string pc_ptr = state_field(6);
        const std::string reason_ptr = state_field(7);
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
        // Two distinct host-only outcomes use the *same* exact resume PC
        // after all predecessor delay-slot writes have committed. Default
        // mode preserves the prior terminal LOOP_BUDGET diagnostic.
        const std::string yield_flag_ptr = newtemp();
        const std::string yield_flag = newtemp();
        const std::string yield_enabled = newtemp();
        const std::string safepoint_exit = newtemp();
        m_out += "  " + yield_flag_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime,
                                         m_loop_safepoint_yield_enabled)) + "\n";
        m_out += "  " + yield_flag + " = load i32, ptr " + yield_flag_ptr + "\n";
        m_out += "  " + yield_enabled + " = icmp ne i32 " + yield_flag + ", 0\n";
        m_out += "  " + safepoint_exit + " = select i1 " + yield_enabled +
                 ", i32 6, i32 5\n";
        m_out += "  store i32 " + safepoint_exit + ", ptr " + reason_ptr + "\n";
        m_out += "  ret i32 " + safepoint_exit + "\n";
        m_out += continue_label + ":\n";
    }

    // Live-in is a backwards dataflow requirement for predecessor
    // publication, not a list of operands consumed in this block.
    // Load on the first actual SSA use; preserve dirty-state flushes
    // and helper invalidation. Unused incoming GPRs stay in backing
    // storage, even when a dispatcher exit makes all of them live.
    reset_tracking();

    // Analyzer layout for control-flow blocks:
    //   [ ... straight-line ..., control-flow insn, delay-slot insn ]
    size_t n = block.size();
    int ctrl_idx = -1;
    int delay_idx = -1;
    if (n >= 2 && block[n - 2].has_delay_slot) {
        ctrl_idx = static_cast<int>(n - 2);
        delay_idx = static_cast<int>(n - 1);
    } else if (n >= 1 && (block[n - 1].has_delay_slot ||
                          block[n - 1].flow != ee::e_ee_flow::FLOW_NONE)) {
        // ERET and exception instructions terminate without a delay slot.
        ctrl_idx = static_cast<int>(n - 1);
    }

    for (size_t i = 0; i < n;)
    {
        if (static_cast<int>(i) == ctrl_idx || static_cast<int>(i) == delay_idx)
        {
            ++i;
            continue;
        }
        size_t end = i;
        // Bound cloned regions for code size. Short runs keep the
        // original lowering to avoid paying for a new guard.
        const bool wider_accounting = (m_execution_pilots & 4u) != 0u;
        while (end < n && end - i < (wider_accounting ? 32u : 16u) &&
               static_cast<int>(end) != ctrl_idx &&
               static_cast<int>(end) != delay_idx &&
               can_count_alu_run(block[end]))
        {
            ++end;
        }
        if (end - i >= (wider_accounting ? 2u : 3u))
        {
            emit_counted_alu_run(block, i, end);
            i = end;
        }
        else
        {
            emit_insn(block[i++], false, 0u);
        }
    }

    auto make_cond = [&](const ee::s_ee_instruction& ctrl) -> std::string {
        using ee::e_ee_opcode;
        std::string cmp = newtemp();
        if (ctrl.opcode == e_ee_opcode::OP_BEQ ||
            ctrl.opcode == e_ee_opcode::OP_BEQL) {
            m_out += "  " + cmp + " = icmp eq i64 " + src_lo(ctrl.rs) + ", "
                   + src_lo(ctrl.rt) + "\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_BNE ||
                   ctrl.opcode == e_ee_opcode::OP_BNEL) {
            m_out += "  " + cmp + " = icmp ne i64 " + src_lo(ctrl.rs) + ", "
                   + src_lo(ctrl.rt) + "\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_BLEZ ||
                   ctrl.opcode == e_ee_opcode::OP_BLEZL) {
            m_out += "  " + cmp + " = icmp sle i64 " + src_lo(ctrl.rs) + ", 0\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_BGTZ ||
                   ctrl.opcode == e_ee_opcode::OP_BGTZL) {
            m_out += "  " + cmp + " = icmp sgt i64 " + src_lo(ctrl.rs) + ", 0\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_REGIMM) {
            auto rt = static_cast<e_ee_opcode>(ctrl.rt);
            const bool is_gez =
                (rt == e_ee_opcode::REGIMM_BGEZ ||
                 rt == e_ee_opcode::REGIMM_BGEZL ||
                 rt == e_ee_opcode::REGIMM_BGEZAL ||
                 rt == e_ee_opcode::REGIMM_BGEZALL);
            if (is_gez)
                m_out += "  " + cmp + " = icmp sge i64 " + src_lo(ctrl.rs) + ", 0\n";
            else
                m_out += "  " + cmp + " = icmp slt i64 " + src_lo(ctrl.rs) + ", 0\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_COP1 && ctrl.rs == 0x08) {
            // BC1F/T and BC1FL/TL read FCC0 from FCSR. Evaluate the condition
            // before the delay slot; the slot is allowed to overwrite FCSR.
            std::string fcsr_ptr_temp = newtemp();
            std::string fcsr = newtemp();
            std::string fcc = newtemp();
            m_out += "  " + fcsr_ptr_temp + " = " + fcsr_ptr() + "\n";
            m_out += "  " + fcsr + " = load i32, ptr " + fcsr_ptr_temp + "\n";
            m_out += "  " + fcc + " = and i32 " + fcsr + ", 8388608\n";
            m_out += "  " + cmp + " = icmp " + std::string((ctrl.rt & 1) ? "ne" : "eq") +
                     " i32 " + fcc + ", 0\n";
        } else if ((ctrl.opcode == e_ee_opcode::OP_COP2 &&
                    ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP2_BC2)) ||
                   (ctrl.opcode == e_ee_opcode::OP_COP0 &&
                    ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP0_BC0))) {
            // BC2 reads VPU_STAT bit 8; BC0 reads DMAC CIS/CPC. Sample the
            // live condition before the delay slot and fail closed if absent.
            const bool cop0 = ctrl.opcode == e_ee_opcode::OP_COP0;
            const std::string condition = newtemp();
            const std::string unavailable = newtemp();
            const std::string suffix = std::to_string(m_temp_counter++);
            const std::string fail_label = "cop_branch_fail_" + suffix;
            const std::string ready_label = "cop_branch_ready_" + suffix;
            m_out += "  " + condition + " = call i32 @" +
                     (cop0 ? "ee_cop0_get_branch_condition" : "ee_vu0_get_branch_condition") +
                     "(ptr %rt)\n";
            m_out += "  " + unavailable + " = icmp eq i32 " + condition + ", 2\n";
            m_out += "  br i1 " + unavailable + ", label %" + fail_label +
                     ", label %" + ready_label + "\n";
            m_out += fail_label + ":\n";
            const std::string pc_ptr = state_field(6);
            const std::string exit_ptr = state_field(7);
            m_out += "  store i32 " + std::to_string(ctrl.pc) + ", ptr " + pc_ptr + "\n";
            m_out += "  store i32 4, ptr " + exit_ptr + "\n";
            m_out += "  ret i32 4\n";
            m_out += ready_label + ":\n";
            m_out += "  " + cmp + " = icmp " +
                     std::string((ctrl.rt & 1) ? "ne" : "eq") +
                     " i32 " + condition + ", 0\n";
        } else {
            // Unconditional or unsupported — treat as always-taken.
            m_out += "  " + cmp + " = add i1 1, 0\n";
        }
        return cmp;
    };

    if (ctrl_idx >= 0) {
        const auto& ctrl = block[ctrl_idx];
        uint32_t ft = fallthrough_pc ? fallthrough_pc : (ctrl.pc + 8);
        uint32_t target = ctrl.branch_target ? ctrl.branch_target : ctrl.jump_target;

        // Integer and branch-likely pairs use the preceding selected PC
        // as the second branch's slot. Ordinary BC1F/T chains have a
        // distinct observed sequential-slot behavior (see below).
        // These R5900 cases are not portable MIPS.
        const auto pair_branch = [](const ee::s_ee_instruction& ins)
        {
            if (ins.valid != ee::e_ee_valid::VALID ||
                !ins.has_delay_slot)
            {
                return false;
            }
            switch (ins.opcode)
            {
            case e_ee_opcode::OP_BEQ: case e_ee_opcode::OP_BEQL:
            case e_ee_opcode::OP_BNE: case e_ee_opcode::OP_BNEL:
            case e_ee_opcode::OP_BLEZ: case e_ee_opcode::OP_BLEZL:
            case e_ee_opcode::OP_BGTZ: case e_ee_opcode::OP_BGTZL:
                return true;
            case e_ee_opcode::OP_REGIMM:
                return ins.rt <= 3u || (ins.rt >= 0x10u && ins.rt <= 0x13u);
            case e_ee_opcode::OP_COP1:
                return ins.rs == 8u && ins.rt <= 3u;
            default:
                return false;
            }
        };
        if (delay_idx >= 0 && insn_map != nullptr &&
            pair_branch(ctrl) && pair_branch(block[delay_idx]))
        {
            const auto& inner = block[delay_idx];
            std::set<uint8_t> all;
            for (uint8_t reg = 1u; reg < 32u; ++reg)
            {
                all.insert(reg);
            }
            const auto count = [&](const ee::s_ee_instruction& ins)
            {
                emit_guest_instruction_count(ins);
            };
            const auto annul = [&](const ee::s_ee_instruction& ins)
            {
                m_out += "  call void @ee_count_reference_annulled_slot(ptr %rt, i32 " +
                    std::to_string(ins.pc) + ", i32 " +
                    std::to_string(ins.opcode_word) + ")\n";
            };
            const auto write_link = [&](const ee::s_ee_instruction& ins)
            {
                if (ins.opcode == e_ee_opcode::OP_REGIMM &&
                    ins.rt >= 0x10u && ins.rt <= 0x13u)
                {
                    const std::string link = newtemp();
                    m_out += "  " + link + " = add i64 " +
                        std::to_string(ins.pc + 8u) + ", 0\n";
                    set_gpr_lo64(31, link);
                }
            };
            // A relocated delay instruction that can fault needs an
            // explicit BD/EPC representation. Until that is implemented,
            // lower only nontrapping scalar ALU instructions there.
            const auto safe_slot = [](const ee::s_ee_instruction& ins)
            {
                if (ins.valid != ee::e_ee_valid::VALID ||
                    ins.flow != ee::e_ee_flow::FLOW_NONE)
                {
                    return false;
                }
                switch (ins.opcode)
                {
                case e_ee_opcode::OP_ADDIU: case e_ee_opcode::OP_DADDIU:
                case e_ee_opcode::OP_ANDI: case e_ee_opcode::OP_ORI:
                case e_ee_opcode::OP_XORI: case e_ee_opcode::OP_LUI:
                case e_ee_opcode::OP_SLTI: case e_ee_opcode::OP_SLTIU:
                    return true;
                case e_ee_opcode::OP_SPECIAL:
                    switch (ins.funct)
                    {
                    case 0x00u: case 0x02u: case 0x03u:
                    case 0x04u: case 0x06u: case 0x07u:
                    case 0x21u: case 0x23u: case 0x24u:
                    case 0x25u: case 0x26u: case 0x27u:
                    case 0x2au: case 0x2bu: case 0x2du: case 0x2fu:
                        return true;
                    default:
                        return false;
                    }
                default:
                    return false;
                }
            };
            const auto dispatch = [&](uint32_t pc, uint32_t reason)
            {
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 " + std::to_string(reason) + ", ptr " + exit_ptr + "\n";
                m_out += "  ret i32 " + std::to_string(reason) + "\n";
            };
            const std::string prefix = "nested_branch_" + std::to_string(m_temp_counter++);
            const auto ordinary_cop1_branch = [&](const ee::s_ee_instruction& ins)
            {
                return pair_branch(ins) && ins.opcode == e_ee_opcode::OP_COP1 &&
                    !ins.branch_likely;
            };
            if (ordinary_cop1_branch(ctrl) && ordinary_cop1_branch(inner))
            {
                // The original hardware probe distinguishes BC1T (four
                // consecutive taken branches select the last target) from
                // BC1TL (the second target). PCSX2's ordinary interpreter
                // recursively executes sequential slots for taken BC1F/T.
                // No branch in a contiguous ordinary COP1 chain changes
                // FCC0, so emit two paths for the sampled condition. Each
                // path counts only the branches it actually executes.
                const std::string condition = make_cond(ctrl);
                store_dirty_regs(all);
                const std::string taken_label = prefix + "_cop1_taken";
                const std::string not_taken_label = prefix + "_cop1_not_taken";
                m_out += "  br i1 " + condition + ", label %" +
                    taken_label + ", label %" + not_taken_label + "\n";

                const auto emit_cop1_chain = [&](bool fcc, const std::string& label)
                {
                    reset_tracking();
                    m_out += label + ":\n";
                    uint32_t pc = ctrl.pc;
                    uint32_t pending_target = 0u;
                    bool pending = false;
                    constexpr uint32_t k_max_chain_branches = 64u;
                    for (uint32_t n = 0u; n < k_max_chain_branches; ++n)
                    {
                        const auto it = insn_map->find(pc);
                        if (it == insn_map->end())
                        {
                            dispatch(pc, pending ? 4u : 3u);
                            return;
                        }
                        const auto& ins = it->second;
                        if (!ordinary_cop1_branch(ins))
                        {
                            if (!pending)
                            {
                                // No pending transfer: dispatch normally
                                // at the first instruction outside the
                                // chain (including another branch type).
                                dispatch(pc, 3u);
                                return;
                            }
                            if (!safe_slot(ins))
                            {
                                dispatch(pc, 4u);
                                return;
                            }
                            emit_insn(ins, false, 0u, true);
                            store_dirty_regs(all);
                            dispatch(pending_target, 3u);
                            return;
                        }
                        count(ins);
                        const bool taken = fcc == ((ins.rt & 1u) != 0u);
                        if (taken)
                        {
                            pending_target = ins.branch_target;
                            pending = true;
                        }
                        else if (pending)
                        {
                            // A not-taken ordinary branch in a taken
                            // branch's slot ends that recursive transfer.
                            dispatch(pending_target, 3u);
                            return;
                        }
                        pc += 4u;
                    }
                    // Refuse an excessively deep pending transfer rather
                    // than losing its delay state at a dispatcher boundary.
                    dispatch(pc, pending ? 4u : 3u);
                };

                const bool taken_fcc = (ctrl.rt & 1u) != 0u;
                emit_cop1_chain(taken_fcc, taken_label);
                emit_cop1_chain(!taken_fcc, not_taken_label);
                return;
            }

            count(ctrl);
            const std::string outer_cond = make_cond(ctrl);
            write_link(ctrl);
            store_dirty_regs(all);
            m_out += "  br i1 " + outer_cond + ", label %" + prefix +
                "_outer_taken, label %" + prefix + "_outer_not_taken\n";
            const auto emit_inner = [&](uint32_t slot_pc, const std::string& label)
            {
                reset_tracking();
                m_out += label + ":\n";
                const auto slot = insn_map->find(slot_pc);
                // The next instruction is not necessarily inner.pc+4.
                // Do not recursively execute a third transfer or invent
                // the exception PC of an unsupported relocated slot.
                if (slot == insn_map->end() ||
                    !safe_slot(slot->second))
                {
                    dispatch(inner.pc, 4u);
                    return;
                }
                count(inner);
                const std::string inner_cond = make_cond(inner);
                write_link(inner);
                if (inner.branch_likely)
                {
                    store_dirty_regs(all);
                    m_out += "  br i1 " + inner_cond + ", label %" + label +
                        "_inner_taken, label %" + label + "_inner_annulled\n";
                    m_out += label + "_inner_taken:\n";
                    reset_tracking();
                    emit_insn(slot->second, false, 0u, true);
                    store_dirty_regs(all);
                    m_out += "  br label %" + block_label(inner.branch_target) + "\n";
                    m_out += label + "_inner_annulled:\n";
                    reset_tracking();
                    annul(slot->second);
                    dispatch(slot_pc + 4u, 3u);
                }
                else
                {
                    emit_insn(slot->second, false, 0u, true);
                    store_dirty_regs(all);
                    m_out += "  br i1 " + inner_cond + ", label %" +
                        block_label(inner.branch_target) + ", label %" + label +
                        "_inner_not_taken\n";
                    m_out += label + "_inner_not_taken:\n";
                    dispatch(slot_pc + 4u, 3u);
                }
            };
            emit_inner(target, prefix + "_outer_taken");
            if (ctrl.branch_likely)
            {
                reset_tracking();
                m_out += prefix + "_outer_not_taken:\n";
                annul(inner);
                m_out += "  br label %" + block_label(ctrl.pc + 8u) + "\n";
            }
            else
            {
                emit_inner(ctrl.pc + 8u, prefix + "_outer_not_taken");
            }
            return;
        }

        // Do not let an unsupported branch reach make_cond()'s fallback
        // predicate (which is intentionally always true for unconditional
        // control transfers). In particular, BC2FL/BC2TL have an annulled
        // delay slot whose execution depends on a VU0 condition we do not
        // model. Exit at the branch itself instead of guessing an edge.
        if (ctrl.valid != ee::e_ee_valid::VALID) {
            // Unsupported ordinary transfers still execute their architectural
            // delay slot before exiting to the dispatcher. Branch-likely
            // transfers are different: their slot is annulled when not taken,
            // and without a supported predicate we cannot safely decide whether
            // to execute it. In that case, fail closed at the branch itself.
            if (!ctrl.branch_likely && delay_idx >= 0) {
                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);
            }
            emit_insn(ctrl, true, ft);
            // emit_insn() leaves a uniquely named continuation block for
            // callers that may still emit later instructions. A control
            // transfer is the end of this block, so terminate that unreachable
            // continuation explicitly before the next CFG label is emitted.
            m_out += "  unreachable\n";
        } else if (ctrl.branch_likely && delay_idx >= 0) {
            // ---------------------------------------------------------------
            // Branch-likely: delay slot executes ONLY when the branch is taken.
            // Split into taken (delay + target) and not-taken (skip delay, ft).
            // ---------------------------------------------------------------
            // The branch condition reads the PRE-delay-slot register values.
            emit_guest_instruction_count(ctrl);
            std::string cmp = make_cond(ctrl);

            // BLTZALL/BGEZALL write the link unconditionally, including when
            // the branch is not taken and the delay slot is annulled.
            const auto likely_rt = static_cast<e_ee_opcode>(ctrl.rt);
            const bool likely_has_link =
                ctrl.opcode == e_ee_opcode::OP_REGIMM &&
                (likely_rt == e_ee_opcode::REGIMM_BLTZALL ||
                 likely_rt == e_ee_opcode::REGIMM_BGEZALL);
            if (likely_has_link)
            {
                std::string link = newtemp();
                char link_pc[32];
                std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                set_gpr_lo64(31, link);
            }

            // Flush all pre-delay architectural state in the common block, so
            // both successors start from it. (Previously the not-taken path
            // "invalidated" the delay slot's destinations, which also dropped
            // earlier writes to those registers made in this same block.)
            store_dirty_regs(live_out);

            // On an audited nontrapping scalar slot, already-published
            // values remain clean until a new architectural write. Keep
            // the SSA cache (the slot can read these values); only remove
            // low halves actually stored by the common path. All dirty
            // upper halves were published regardless of low-half liveness.
            // Other slots retain the conservative synchronization path.
            if (can_count_alu_run(block[delay_idx]))
            {
                for (uint8_t reg : live_out)
                {
                    m_dirty_lo.erase(reg);
                }
                m_dirty_hi.clear();
            }

            // Labels must be unique per emitted block: the analyzer can emit
            // overlapping blocks that contain the same branch-likely pc.
            char taken_buf[64], nottaken_buf[64];
            std::snprintf(taken_buf, sizeof(taken_buf), "bl_taken_0x%x_0x%x", block[0].pc, ctrl.pc);
            std::snprintf(nottaken_buf, sizeof(nottaken_buf), "bl_nottaken_0x%x_0x%x", block[0].pc, ctrl.pc);

            m_out += "  br i1 " + cmp + ", label %" + taken_buf
                   + ", label %" + nottaken_buf + "\n";

            // --- taken path: execute delay slot, then go to the branch target ---
            m_out += taken_buf;
            m_out += ":\n";
            emit_insn(block[delay_idx], false, 0, true);
            store_dirty_regs(live_out);
            m_out += "  br label %" + block_label(target ? target : 0) + "\n";

            // --- not-taken path: delay slot annulled, state already flushed ---
            m_out += nottaken_buf;
            m_out += ":\n";
            m_out += "  call void @ee_count_reference_annulled_slot(ptr %rt, i32 " +
                         std::to_string(block[delay_idx].pc) + ", i32 " +
                         std::to_string(block[delay_idx].opcode_word) + ")\n";
            m_out += "  br label %" + block_label(ft) + "\n";
        } else if (delay_idx >= 0) {
            // Ordinary conditional branches sample their condition before the
            // delay slot, although the slot itself always executes. Keep the
            // predicate in SSA, execute the slot, then select the successor.
            const auto regimm_rt = static_cast<e_ee_opcode>(ctrl.rt);
            const bool has_link =
                ctrl.opcode == e_ee_opcode::OP_REGIMM &&
                (regimm_rt == e_ee_opcode::REGIMM_BLTZAL ||
                 regimm_rt == e_ee_opcode::REGIMM_BGEZAL);
            const bool supported_conditional =
                ctrl.flow == ee::e_ee_flow::FLOW_BRANCH &&
                (ctrl.opcode == e_ee_opcode::OP_BEQ ||
                 ctrl.opcode == e_ee_opcode::OP_BNE ||
                 ctrl.opcode == e_ee_opcode::OP_BLEZ ||
                 ctrl.opcode == e_ee_opcode::OP_BGTZ ||
                 ctrl.opcode == e_ee_opcode::OP_REGIMM ||
                 (ctrl.opcode == e_ee_opcode::OP_COP1 && ctrl.rs == 0x08) ||
                 (ctrl.opcode == e_ee_opcode::OP_COP0 &&
                  ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP0_BC0)) ||
                 (ctrl.opcode == e_ee_opcode::OP_COP2 &&
                  ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP2_BC2)));
            if (supported_conditional)
            {
                emit_guest_instruction_count(ctrl);
                const std::string cmp = make_cond(ctrl);

                // BLTZAL/BGEZAL always set $ra to PC+8 before the ordinary
                // delay slot executes, independent of the branch outcome.
                if (has_link)
                {
                    std::string link = newtemp();
                    char link_pc[32];
                    std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                    m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                    set_gpr_lo64(31, link);
                }

                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);
                m_out += "  br i1 " + cmp + ", label %" + block_label(target) +
                         ", label %" + block_label(ft) + "\n";
            }
            else if (ctrl.opcode == e_ee_opcode::OP_JAL)
            {
                emit_guest_instruction_count(ctrl);
                // JAL writes $ra before the delay slot executes.
                std::string link = newtemp();
                char link_pc[32];
                std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                set_gpr_lo64(31, link);

                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);

                // A callee is emitted as a separate translated function. Return
                // to the host dispatcher with its exact guest entry address.
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                m_out += "  store i32 " + std::to_string(ctrl.jump_target) + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 3, ptr " + exit_ptr + "\n";
                m_out += "  ret i32 3\n";
            }
            else if (ctrl.opcode == e_ee_opcode::OP_SPECIAL &&
                     (ctrl.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_JR) ||
                      ctrl.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_JALR)))
            {
                emit_guest_instruction_count(ctrl);
                // Register-indirect targets are sampled before the delay slot:
                // the slot may overwrite rs, or rd may alias rs in JALR.
                const std::string jump_target = src_lo(ctrl.rs);
                const bool is_jalr =
                    ctrl.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_JALR);
                if (is_jalr)
                {
                    std::string link = newtemp();
                    char link_pc[32];
                    std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                    m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                    set_gpr_lo64(ctrl.rd, link);
                }

                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);

                const std::string target32 = newtemp();
                m_out += "  " + target32 + " = trunc i64 " + jump_target + " to i32\n";
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                const uint32_t exit_reason =
                    ctrl.flow == ee::e_ee_flow::FLOW_RETURN ? 0u : 3u;
                m_out += "  store i32 " + target32 + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 " + std::to_string(exit_reason) + ", ptr " + exit_ptr + "\n";
                m_out += "  ret i32 " + std::to_string(exit_reason) + "\n";
            }
            else
            {
                // Other transfers retain their existing emitter path.
                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);
                emit_insn(ctrl, true, ft);
            }
        } else {
            store_dirty_regs(live_out);
            emit_insn(ctrl, true, ft);
        }
    } else {
        // Straight-line instructions were emitted by the loop above. Do not
        // emit the last one a second time when closing the block.
        store_dirty_regs(live_out);
        if (is_terminator || fallthrough_pc == 0)
            m_out += "  br label %" + block_label(0) + "\n";
        else
            m_out += "  br label %" + block_label(fallthrough_pc) + "\n";
    }
}

} // namespace llvm
