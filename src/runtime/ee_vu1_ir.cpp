#include "ee_vu1_ir.h"
#include "ee_vu1_helper_ir.h"
#include "ee_vu1_dependency.h"
#include "ee_vu1_ready_plan.h"
#include "ee_vu1_aot.h"
#include "../llvm/ee_native_root_ir.h"
#include "../llvm/ee_native_conversion_ir.h"
#include "../llvm/ee_native_add_ir.h"
#include "../llvm/ee_cop1_mul_ir.h"
#include "../llvm/ee_fmac_approx_ir.h"
#include "../llvm/ee_vu_fmac_ir.h"
#include "../llvm/ee_vu_simd_compare_ir.h"
#include "../llvm/ee_vu_flag_reduce_ir.h"
#include "../llvm/ee_efu_select_ir.h"
#include "ee_vu_fmac4_ir.h"

#include <algorithm>
#include <utility>
#include <bitset>
#include <set>
#include <tuple>

namespace ee
{
namespace
{
uint32_t read_word(const uint8_t* bytes)
{
    return static_cast<uint32_t>(bytes[0]) |
        (static_cast<uint32_t>(bytes[1]) << 8u) |
        (static_cast<uint32_t>(bytes[2]) << 16u) |
        (static_cast<uint32_t>(bytes[3]) << 24u);
}

constexpr uint32_t k_unknown_pc = 0xffffffffu;
constexpr uint32_t k_mac_history = 1u;
constexpr uint32_t k_status_history = 2u;
constexpr uint32_t k_clip_history = 4u;

// Only lower flag readers observe historical values. Flag producers
// always update the live architectural registers, even without readers.
uint32_t flag_history_reads(uint32_t lo, uint32_t hi)
{
    if ((hi & 0x80000000u) != 0u)
    {
        return 0u;
    }
    switch (lo >> 25u)
    {
    case 0x10u: case 0x12u: case 0x13u: case 0x1cu:
        return k_clip_history;
    case 0x14u: case 0x16u: case 0x17u:
        return k_status_history;
    case 0x18u: case 0x1au: case 0x1bu:
        return k_mac_history;
    default:
        return 0u;
    }
}

bool is_branch(uint32_t lo, uint32_t hi)
{
    if ((hi & 0x80000000u) != 0u)
    {
        return false;
    }
    switch (lo >> 25u)
    {
    case 0x20u: case 0x21u: case 0x24u: case 0x25u:
    case 0x28u: case 0x29u: case 0x2cu: case 0x2du:
    case 0x2eu: case 0x2fu:
        return true;
    default:
        return false;
    }
}

// Only known supported FMAC opcodes replace all MAC bits, even
// when their destination mask is zero. Match emit_upper's classification.
bool upper_writes_mac(uint32_t hi)
{
    const uint32_t funct = hi & 63u;
    const uint32_t op = funct >= 0x3cu ?
        (((hi >> 6u) & 31u) << 2u) | (funct & 3u) : funct;
    return op <= 0x0fu || (op >= 0x18u && op <= 0x1cu) || op == 0x1eu ||
        (op >= 0x20u && op <= 0x2au) || (op >= 0x2cu && op <= 0x2eu);
}

bool is_flag_pair(uint32_t lo, uint32_t hi)
{
    const uint32_t funct = hi & 63u;
    const uint32_t index = (((hi >> 6u) & 31u) << 2u) | (funct & 3u);
    if (funct >= 0x3cu && index == 0x1fu)
    {
        return true;
    }
    if ((hi & 0x80000000u) != 0u)
    {
        return false;
    }
    const uint32_t major = lo >> 25u;
    return major >= 0x10u && major <= 0x1cu && major != 0x19u;
}

bool is_q_pair(uint32_t lo, uint32_t hi)
{
    if ((hi & 0x80000000u) != 0u || lo >> 25u != 0x40u ||
        (lo & 0x3cu) != 0x3cu)
    {
        return false;
    }
    const uint32_t index = (((lo >> 6u) & 31u) << 2u) | (lo & 3u);
    return index >= 0x38u && index <= 0x3bu;
}

bool is_efu_index(uint32_t index)
{
    return (index >= 0x70u && index <= 0x76u) ||
        (index >= 0x78u && index <= 0x7au) ||
        (index >= 0x7cu && index <= 0x7eu);
}

bool is_p_pair(uint32_t lo, uint32_t hi)
{
    if ((hi & 0x80000000u) != 0u || lo >> 25u != 0x40u ||
        (lo & 0x3cu) != 0x3cu)
    {
        return false;
    }
    const uint32_t index = (((lo >> 6u) & 31u) << 2u) | (lo & 3u);
    return is_efu_index(index) || index == 0x7bu || index == 0x64u;
}

// The candidate guards EFU latency before scheduling. Together with
// the bounded pair budget, 4-cycle scoreboard and 13-cycle Q latency,
// this keeps all cycle additions far below uint32_t wrap.
constexpr uint32_t k_scalar_efu_max_latency = 54u;
static_assert(uint64_t(c_ee_vu1::k_max_steps) * (54u + 13u + 4u + 1u) + 128u < 0xffffffffu);

struct s_scalar_readiness
{
    uint32_t m_q = 0u;
    uint32_t m_p = 0u;
};

s_scalar_readiness scalar_successor(s_scalar_readiness state, uint32_t lo, uint32_t hi)
{
    // One issue cycle always elapses before the prelude sync. Other
    // stalls can only retire earlier, so these are upper bounds.
    if (state.m_q != 0u) { --state.m_q; }
    if (state.m_p != 0u) { --state.m_p; }
    if ((hi & 0x80000000u) == 0u && lo >> 25u == 0x40u &&
        (lo & 0x3cu) == 0x3cu)
    {
        const uint32_t index = (((lo >> 6u) & 31u) << 2u) | (lo & 3u);
        if (index >= 0x38u && index <= 0x3bu)
        {
            state.m_q = index == 0x3bu ? 0u : index == 0x3au ? 13u : 7u;
        }
        if (index == 0x7bu)
        {
            state.m_p = 0u;
        }
        else if (is_efu_index(index))
        {
            state.m_p = k_scalar_efu_max_latency;
        }
    }
    return state;
}

bool is_kick_pair(uint32_t lo, uint32_t hi)
{
    return (hi & 0x80000000u) == 0u && lo >> 25u == 0x40u &&
        (lo & 0x3cu) == 0x3cu &&
        ((((lo >> 6u) & 31u) << 2u) | (lo & 3u)) == 0x6cu;
}

bool branch_delay_exempt(uint32_t lo)
{
    switch (lo >> 25u)
    {
    case 0x10u: case 0x12u: case 0x13u: case 0x14u:
    case 0x16u: case 0x17u: case 0x18u: case 0x1au:
    case 0x1bu: case 0x1cu: case 0x21u: case 0x25u:
        return true;
    default: return false;
    }
}

// Deliberately narrow initial region vocabulary. This is an additional
// conservative admission filter, not a substitute for emit() validation.
// Only vector FMAC (including ACC variants) and NOP with inert lower
// operations are admitted. Q/I arithmetic variants are not yet selected.
bool region_pair_barrier(uint32_t lo, uint32_t hi)
{
    if ((hi & 0x78000000u) != 0u ||
        ((hi & 0x80000000u) == 0u && lo != 0x8000033cu))
    {
        return true;
    }
    const uint32_t funct = hi & 63u;
    const bool special = funct >= 0x3cu;
    const uint32_t op = special ?
        (((hi >> 6u) & 31u) << 2u) | (funct & 3u) : funct;
    if (special && op == 0x2fu)
    {
        return false;
    }
    return op != 0x28u && op != 0x29u && op != 0x2au &&
        op != 0x2cu && op != 0x2du;
}

uint32_t relative_target(uint32_t pc, uint32_t lo)
{
    const uint32_t raw = lo & 0x7ffu;
    const int32_t offset = raw >= 1024u ?
        static_cast<int32_t>(raw) - 2048 : static_cast<int32_t>(raw);
    return (pc + 8u + static_cast<uint32_t>(offset) * 8u) & 0x3fffu;
}

class c_straight_line_emitter
{
public:
    explicit c_straight_line_emitter(uint32_t register_pilots)
        : m_register_pilots(register_pilots)
    {
        m_ir.clear();
        llvm::append_selected_cop1_root_ir(m_ir);
        llvm::append_selected_cop1_add_ir(m_ir);
        llvm::append_selected_cop1_mul_ir(m_ir);
        llvm::append_selected_vu_fmac_ir(m_ir);
        llvm::append_selected_vu_fmac4_with_add_ir(m_ir);
        m_ir += llvm::k_vu_q_status_ir;
        m_ir += llvm::k_vu_fixed_ir;
        llvm::append_selected_native_conversion_ir(m_ir);
        m_ir += vu1_ir_detail::k_fp_ir;
        m_ir += "define dso_local i32 @ee_vu1_program(ptr %vi, ptr %i, "
            "ptr %tpc, i32 %top, i32 %itop, ptr %vf, ptr %q, "
            "ptr %mac, ptr %status, ptr %data, ptr %cycles_out, "
            "ptr %last_pc_out, ptr %acc, ptr %clip, ptr %kick, "
            "ptr %kick_context, ptr %p, ptr %r, ptr %efu, ptr %acc_overflow) {\nentry:\n";
        m_dynamic_local_offset = m_ir.size();
    }

    void set_ready_plan(const std::bitset<144>& used)
    {
        m_ready_plan_enabled = true;
        m_runtime_ready = used;
    }

    // The dynamic path uses the same per-pair arithmetic emitter as the
    // straight-line path. PC and delayed NPC are independent values, so
    // branches in delay slots and E termination obey interpreter order.
    void begin_dynamic(uint32_t start, const std::bitset<2048>& reached,
        bool flags, bool q, bool p, uint32_t branch_vi_mask, uint32_t flag_history_mask,
        bool scalar_readiness, const t_vu1_region_bits& region_interiors)
    {
        m_dynamic = true;
        m_dynamic_local_offset = m_ir.size();
        m_branch_vi_mask = branch_vi_mask;
        m_flag_history_mask = flag_history_mask;
        m_flag_pipeline = flags;
        m_q_pipeline = q;
        m_p_pipeline = p;
        m_scalar_readiness = scalar_readiness;
        if (p)
        {
            init_scalar("p");
        }
        if (q)
        {
            init_scalar("q");
            line("%q_pending_flags = alloca i32, align 4");
            line("store i32 0, ptr %q_pending_flags, align 4");
        }
        if ((m_flag_history_mask & k_mac_history) != 0u)
        {
            init_ring("mac");
        }
        if ((m_flag_history_mask & k_status_history) != 0u)
        {
            init_ring("status");
        }
        if ((m_flag_history_mask & k_clip_history) != 0u)
        {
            init_ring("clip");
        }
        line("%pc = alloca i32, align 4");
        line("%npc = alloca i32, align 4");
        line("%step_count = alloca i32, align 4");
        line("%cycle = alloca i32, align 4");
        line("%ending = alloca i1, align 1");
        if (m_branch_vi_mask != 0u)
        {
            line("%previous_vi_mask = alloca i32, align 4");
            line("%previous_vi = alloca [16 x i16], align 2");
            line("store [16 x i16] zeroinitializer, ptr %previous_vi, align 2");
            line("store i32 0, ptr %previous_vi_mask, align 4");
        }
        if (!m_ready_plan_enabled || m_runtime_ready.any())
        {
            line("%ready = alloca [144 x i32], align 4");
            line("store [144 x i32] zeroinitializer, ptr %ready, align 4");
        }
        m_defer_mac = (m_register_pilots & 16u) != 0u &&
            (flag_history_mask & k_mac_history) == 0u;
        if (m_defer_mac)
        {
            init_deferred_mac();
        }
        line("store i32 " + std::to_string(start) + ", ptr %pc, align 4");
        line("store i32 " + std::to_string((start + 8u) & 0x3fffu) + ", ptr %npc, align 4");
        line("store i32 0, ptr %step_count, align 4");
        line("store i32 16, ptr %cycle, align 4");
        line("store i1 false, ptr %ending, align 1");
        // The invocation entry is known independently of any indirect
        // branches later in the program.
        line("br label %pair_" + std::to_string(start));
        m_ir += "dispatch:\n";
        // The fallback retains the exact emitted-PC guard. Each pair owns
        // its budget check and prelude so a direct edge cannot bypass them.
        line("%current_pc = load i32, ptr %pc, align 4");
        line("switch i32 %current_pc, label %fail [");
        for (uint32_t index = 0u; index < reached.size(); ++index)
        {
            if (reached.test(index) && !region_interiors.test(index))
            {
                line("  i32 " + std::to_string(index * 8u) +
                    ", label %pair_" + std::to_string(index * 8u));
            }
        }
        line("]");
    }

    bool emit_dynamic_pair(uint32_t pc, uint32_t lo, uint32_t hi,
        uint32_t direct_pc, uint32_t alternate_pc, bool direct_proven,
        uint32_t incoming_npc, bool ending_known, bool incoming_ending,
        bool q_may_be_pending, bool p_may_be_pending,
        const s_vu1_ready_plan& ready_plan, bool dead_mac, bool region_forward)
    {
        m_dead_mac = dead_mac;
        const auto suffix = std::to_string(pc);
        m_ir += "pair_" + suffix + ":\n";
        const auto old_steps = operation("load i32, ptr %step_count, align 4");
        const auto within_budget = operation("icmp ult i32 " + old_steps + ", " +
            std::to_string(c_ee_vu1::k_max_steps));
        line("br i1 " + within_budget + ", label %body_" + suffix + ", label %fail");
        m_ir += "body_" + suffix + ":\n";
        m_pair_steps = operation("add i32 " + old_steps + ", 1");
        line("store i32 " + m_pair_steps + ", ptr %step_count, align 4");
        // Only complete direct-flow discovery may specialize incoming
        // state, including states that execute the final E-delay pair.
        m_pair_npc = incoming_npc == k_unknown_pc ?
            operation("load i32, ptr %npc, align 4") : std::to_string(incoming_npc);
        const auto ending = ending_known ? std::string(incoming_ending ? "true" : "false") :
            operation("load i1, ptr %ending, align 1");
        if (m_branch_vi_mask != 0u)
        {
            m_pair_vi_mask = operation("load i32, ptr %previous_vi_mask, align 4");
        }
        if (incoming_npc == k_unknown_pc)
        {
            const auto sequential_raw = operation("add i32 " + m_pair_npc + ", 8");
            m_pair_sequential = operation("and i32 " + sequential_raw + ", 16383");
        }
        else
        {
            m_pair_sequential = std::to_string((incoming_npc + 8u) & 0x3fffu);
        }
        m_current_pc = pc;
        // Only a proved region interior has a single emitted incoming
        // edge and no switch entry. Its predecessor was emitted directly
        // before it; all other pairs start with an empty SSA cache.
        if (region_forward)
        {
            line("; region SSA predecessor");
        }
        else
        {
            m_vf_lanes = {};
            m_vf_vectors = {};
            m_acc_lanes = {};
            m_acc_vector.clear();
        }
        m_next_target = m_pair_sequential;
        m_delay_vi_writes = (hi & 0x80000000u) == 0u && !branch_delay_exempt(lo);
        m_delay_vi_mask = 0u;

        // Identical dependency lists and four-cycle retire semantics to
        // s_ee_vu1_dependency. Readiness is local to this invocation.
        const auto use = s_ee_vu1_dependency::decode(lo, hi);
        const auto old = operation("load i32, ptr %cycle, align 4");
        auto cycle = operation("add i32 " + old + ", " +
            std::to_string(ready_plan.m_fixed_issue != 0u ? ready_plan.m_fixed_issue : 1u));
        if (ready_plan.m_fixed_issue == 0u)
        {
            for (uint32_t index = 0u; index < use.m_read_lane_count; ++index)
            {
                const auto lane = use.m_read_lanes[index];
                if (!m_ready_plan_enabled || ready_plan.m_checks.test(lane))
                {
                    cycle = max_ready(cycle, lane);
                }
            }
            for (uint32_t index = 0u; index < use.m_vi_index_count; ++index)
            {
                const uint32_t lane = 128u + use.m_vi_indices[index];
                if (!m_ready_plan_enabled || ready_plan.m_checks.test(lane))
                {
                    cycle = max_ready(cycle, lane);
                }
            }
        }
        line("store i32 " + cycle + ", ptr %cycle, align 4");
        if (m_q_pipeline && q_may_be_pending)
        {
            sync_scalar("q", cycle);
        }
        if (m_p_pipeline && p_may_be_pending)
        {
            sync_scalar("p", cycle);
        }
        if (m_flag_pipeline)
        {
            m_issue_cycle = cycle;
            m_flag_time = operation("add i32 " + m_pair_steps + ", 16");
        }
        if (!emit(lo, hi))
        {
            return false;
        }
        if (use.m_write_lane_count != 0u || use.m_vi_load != 0u)
        {
            const auto ready = operation("add i32 " + cycle + ", 4");
            for (uint32_t index = 0u; index < use.m_write_lane_count; ++index)
            {
                if (!m_ready_plan_enabled || m_runtime_ready.test(use.m_write_lanes[index]))
                {
                    line("store i32 " + ready + ", ptr " +
                        ready_pointer(use.m_write_lanes[index]) + ", align 4");
                }
            }
            if (use.m_vi_load != 0u &&
                (!m_ready_plan_enabled || m_runtime_ready.test(128u + use.m_vi_load)))
            {
                line("store i32 " + ready + ", ptr " +
                    ready_pointer(128u + use.m_vi_load) + ", align 4");
            }
        }
        if (m_branch_vi_mask != 0u)
        {
            line("store i32 " + std::to_string(m_delay_vi_mask) +
                ", ptr %previous_vi_mask, align 4");
        }
        line("store i32 " + m_pair_npc + ", ptr %pc, align 4");
        line("store i32 " + m_next_target + ", ptr %npc, align 4");
        line(std::string("store i1 ") + ((hi & 0x40000000u) ? "true" : "false") +
            ", ptr %ending, align 1");
        const auto retire = "retire_" + suffix;
        const auto next = "next_" + suffix;
        if (ending_known)
        {
            line("br label %" + (incoming_ending ? retire : next));
        }
        else
        {
            line("br i1 " + ending + ", label %" + retire + ", label %" + next);
        }
        m_ir += next + ":\n";
        if (direct_pc == k_unknown_pc)
        {
            line("br label %dispatch");
        }
        else if (direct_proven && alternate_pc == k_unknown_pc)
        {
            line("br label %pair_" + std::to_string(direct_pc));
        }
        else
        {
            // Select using the incoming delayed NPC, never recompute the
            // predecessor's condition from potentially overwritten VI.
            const auto matches = operation("icmp eq i32 " + m_pair_npc + ", " +
                std::to_string(direct_pc));
            std::string other = "dispatch";
            if (alternate_pc != k_unknown_pc)
            {
                other = direct_proven ? "pair_" + std::to_string(alternate_pc) :
                    "alternate_" + suffix;
            }
            line("br i1 " + matches + ", label %pair_" +
                std::to_string(direct_pc) + ", label %" + other);
            if (alternate_pc != k_unknown_pc && !direct_proven)
            {
                // Unknown indirect or third successors still use the
                // original emitted-PC guard; both fast edges are exact.
                m_ir += other + ":\n";
                const auto alternate_matches = operation("icmp eq i32 " + m_pair_npc + ", " +
                    std::to_string(alternate_pc));
                line("br i1 " + alternate_matches + ", label %pair_" +
                    std::to_string(alternate_pc) + ", label %dispatch");
            }
        }
        m_ir += retire + ":\n";
        line("store i32 " + suffix + ", ptr %last_pc_out, align 4");
        line("br label %done");
        return true;
    }

    std::string finish_dynamic()
    {
        m_ir += "done:\n";
        if (m_q_pipeline)
        {
            wait_scalar("q");
        }
        if (m_p_pipeline)
        {
            wait_scalar("p");
        }
        const auto cycle = operation("load i32, ptr %cycle, align 4");
        const auto elapsed = operation("sub i32 " + cycle + ", 16");
        line("store i32 " + elapsed + ", ptr %cycles_out, align 4");
        const auto next_pc = operation("load i32, ptr %pc, align 4");
        line("store i32 " + next_pc + ", ptr %tpc, align 4");
        const auto steps = operation("load i32, ptr %step_count, align 4");
        flush_dynamic_vectors();
        flush_deferred_mac();
        line("ret i32 " + steps);
        m_ir += "fail:\n";
        // Preserve even failed invocation's staged register writes. The
        // runtime discards the staged state on failure.
        flush_dynamic_vectors();
        flush_deferred_mac();
        line("ret i32 0");
        m_ir += "}\n";
        initialize_dynamic_vectors();
        append_selected_vector_helpers();
        return m_ir;
    }

    void set_dead_mac(bool dead)
    {
        m_dead_mac = dead;
    }

    void set_dead_upper_lanes(uint32_t mask)
    {
        m_dead_upper_lanes = mask;
    }

    bool emit(uint32_t lo, uint32_t hi)
    {
        // Compute upper operands before the lower executes, then
        // retire upper writes after lower writeback, as in the interpreter.
        m_upper_mask = 0u;
        m_upper_flags = false;
        m_upper_acc = false;
        m_upper_vector.clear();
        m_upper_over_vector.clear();
        m_upper_under_vector.clear();
        m_upper_sticky_vector.clear();
        m_pending_clip.clear();
        m_fsset = -1;
        if ((hi & 0x38000000u) != 0u || !emit_upper(hi) ||
            !emit_lower(lo, hi))
        {
            return false;
        }
        commit_upper();
        if (m_fsset >= 0)
        {
            const auto old = operation("load i32, ptr %status, align 4");
            const auto current = operation("and i32 " + old + ", 63");
            const auto status = operation("or i32 " + current + ", " +
                std::to_string(m_fsset));
            line("store i32 " + status + ", ptr %status, align 4");
            if ((m_flag_history_mask & (k_status_history | k_mac_history)) != 0u)
            {
                const auto time = operation("sub i32 " + m_flag_time + ", 4");
                if ((m_flag_history_mask & k_status_history) != 0u)
                {
                    push_ring("status", time, status);
                }
                if ((m_flag_history_mask & k_mac_history) != 0u)
                {
                    push_ring("mac", time, operation("load i32, ptr %mac, align 4"));
                }
            }
        }
        if (!m_pending_clip.empty())
        {
            line("store i32 " + m_pending_clip + ", ptr %clip, align 4");
            if ((m_flag_history_mask & k_clip_history) != 0u)
            {
                const auto now = (m_q_pipeline || m_p_pipeline) ?
                    operation("load i32, ptr %cycle, align 4") : m_issue_cycle;
                push_ring("clip", now, m_pending_clip);
            }
        }
        return true;
    }

    bool emit_lower(uint32_t lo, uint32_t hi)
    {
        if ((hi & 0x80000000u) != 0u)
        {
            line("store i32 " + std::to_string(lo) + ", ptr %i, align 4");
            return true;
        }
        if (lo == 0x8000033cu)
        {
            return true;
        }

        const uint32_t major = lo >> 25u;
        const uint32_t it = (lo >> 16u) & 15u;
        const uint32_t is = (lo >> 11u) & 15u;
        const uint32_t id = (lo >> 6u) & 15u;
        const uint32_t funct = lo & 63u;
        const uint32_t ft = (lo >> 16u) & 31u;
        const uint32_t fs = (lo >> 11u) & 31u;
        const uint32_t mask = (lo >> 21u) & 15u;
        const int32_t raw = static_cast<int32_t>(lo & 0x7ffu);
        const int32_t offset = raw >= 1024 ? raw - 2048 : raw;
        if (major == 0x00u || major == 0x01u ||
            major == 0x04u || major == 0x05u)
        {
            const auto address = data_address(major == 0x01u ? it : is, offset);
            switch (major)
            {
            case 0x00u: load_vector(ft, mask, address); break;
            case 0x01u: store_vector(fs, mask, address); break;
            case 0x04u: load_integer(it, mask, address, false); break;
            case 0x05u: store_integer(it, mask, address); break;
            }
            return true;
        }
        if (m_flag_pipeline && major >= 0x10u && major <= 0x1cu)
        {
            return emit_flag_lower(lo, major, is, it);
        }
        if (m_dynamic && is_branch(lo, hi))
        {
            return emit_branch(lo, major, is, it);
        }
        if (major == 0x08u || major == 0x09u)
        {
            const uint32_t imm = ((lo >> 10u) & 0x7800u) | (lo & 0x7ffu);
            binary(major == 0x08u ? "add" : "sub", it, is,
                std::to_string(imm));
            return true;
        }
        if (major != 0x40u)
        {
            return false;
        }
        switch (funct)
        {
        case 0x30u: binary("add", id, is, reg(it)); return true;
        case 0x31u: binary("sub", id, is, reg(it)); return true;
        case 0x34u: binary("and", id, is, reg(it)); return true;
        case 0x35u: binary("or", id, is, reg(it)); return true;
        case 0x32u:
        {
            const int32_t raw = static_cast<int32_t>((lo >> 6u) & 31u);
            binary("add", it, is, std::to_string(raw >= 16 ? raw - 32 : raw));
            return true;
        }
        default:
            break;
        }
        if (funct >= 0x3cu)
        {
            const uint32_t index = (((lo >> 6u) & 31u) << 2u) | (funct & 3u);
            if (index == 0x34u || index == 0x36u)
            {
                // LQD pre-decrements; LQI post-increments, including
                // suppressed VI0 updates and 16-bit integer wrapping.
                if (index == 0x36u)
                {
                    binary("sub", is, is, "1");
                }
                load_vector(ft, mask, data_address(is, 0));
                if (index == 0x34u)
                {
                    binary("add", is, is, "1");
                }
                return true;
            }
            if (index == 0x35u || index == 0x37u)
            {
                if (index == 0x37u)
                {
                    binary("sub", it, it, "1");
                }
                store_vector(fs, mask, data_address(it, 0));
                if (index == 0x35u)
                {
                    binary("add", it, it, "1");
                }
                return true;
            }
            if (m_q_pipeline && index >= 0x38u && index <= 0x3bu)
            {
                return emit_q_lower(lo, index, fs, ft);
            }
            if (index == 0x3eu)
            {
                load_integer(it, mask, data_address(is, 0), true);
                return true;
            }
            if (index == 0x3fu)
            {
                store_integer(it, mask, data_address(is, 0));
                return true;
            }
            if (index == 0x30u || index == 0x31u)
            {
                std::array<std::string, 4> values{};
                for (uint32_t lane = 0u; lane < 4u; ++lane)
                {
                    if ((mask & (8u >> lane)) != 0u)
                    {
                        values[lane] = vf(fs, index == 0x30u ? lane : (lane + 1u) & 3u);
                    }
                }
                write_vector(ft, mask, values);
                return true;
            }
            if (index == 0x3cu) // MTIR
            {
                store(it, operation("trunc i32 " + vf(fs, (lo >> 21u) & 3u) + " to i16"));
                return true;
            }
            if (index == 0x3du) // MFIR
            {
                const auto value = operation("sext i16 " + reg(is) + " to i32");
                const std::array<std::string, 4> values{value, value, value, value};
                write_vector(ft, mask, values);
                return true;
            }
            if (index >= 0x40u && index <= 0x43u)
            {
                return emit_random_lower(lo, index, fs, ft, mask);
            }
            if (m_p_pipeline && (is_efu_index(index) || index == 0x64u || index == 0x7bu))
            {
                return emit_p_lower(lo, index, fs, ft, mask);
            }
            if (m_dynamic && index == 0x6cu)
            {
                const auto address = operation("zext i16 " + reg(is) + " to i32");
                const auto result = operation("call i32 %kick(ptr %kick_context, i32 " +
                    address + ")");
                const auto ok = operation("icmp ne i32 " + result + ", 0");
                const auto label = "kick_ok_" + std::to_string(m_counter++);
                line("br i1 " + ok + ", label %" + label + ", label %fail");
                m_ir += label + ":\n";
                return true;
            }
            if (index == 0x68u || index == 0x69u)
            {
                const auto value = tmp();
                line(value + " = trunc i32 " +
                    (index == 0x68u ? "%top" : "%itop") + " to i16");
                store(it, value);
                return true;
            }
        }
        return false;
    }

    bool writes_data() const { return m_writes_data; }

    std::string finish(uint32_t steps, uint32_t cycles, uint32_t next_pc)
    {
        line("store i32 " + std::to_string(cycles) + ", ptr %cycles_out, align 4");
        line("store i32 " + std::to_string((next_pc - 8u) & 0x3fffu) +
            ", ptr %last_pc_out, align 4");
        line("store i32 " + std::to_string(next_pc) + ", ptr %tpc, align 4");
        if ((m_register_pilots & 1u) != 0u)
        {
            flush_dynamic_vectors();
        }
        if (!m_straight_status.empty())
        {
            line("store i32 " + m_straight_status + ", ptr %status, align 4");
        }
        line("ret i32 " + std::to_string(steps));
        m_ir += "}\n";
        if ((m_register_pilots & 1u) != 0u)
        {
            initialize_dynamic_vectors();
        }
        append_selected_vector_helpers();
        return m_ir;
    }

private:
    void append_selected_vector_helpers()
    {
        if (m_ir.find("call <4 x i32> @vu_extreme4(") != std::string::npos ||
            m_ir.find("call i32 @vu_clip6_simd(") != std::string::npos)
        {
            m_ir += llvm::k_vu_simd_compare_ir;
        }
        if (m_ir.find("call { i32, i32 } @vu_flags_reduce(") != std::string::npos)
        {
            m_ir += llvm::k_vu_flag_reduce_ir;
        }
        if (m_ir.find("call i32 @vu_status_sticky(") != std::string::npos)
        {
            m_ir += llvm::k_vu_status_sticky_ir;
        }
#ifdef EE_NATIVE_EFU
        if (m_ir.find("call i64 @efu_selected(") != std::string::npos)
        {
            llvm::append_native_efu_ir(m_ir);
        }
#endif
    }

    void init_scalar(const std::string& name)
    {
        line("%" + name + "_ready = alloca i32, align 4");
        line("%" + name + "_pending = alloca i32, align 4");
        line("store i32 0, ptr %" + name + "_ready, align 4");
        line("store i32 0, ptr %" + name + "_pending, align 4");
    }

    std::string scalar_args(const std::string& name)
    {
        return "ptr %" + name + ", ptr %" + name + "_ready, ptr %" + name + "_pending";
    }

    void sync_scalar(const std::string& name, const std::string& cycle)
    {
        if (name == "q")
        {
            line("call void @vu_q_sync(" + scalar_args(name) +
                ", ptr %status, ptr %q_pending_flags, i32 " + cycle + ")");
        }
        else
        {
            line("call void @vu_scalar_sync(" + scalar_args(name) + ", i32 " + cycle + ")");
        }
    }

    void wait_scalar(const std::string& name)
    {
        if (name == "q")
        {
            line("call void @vu_q_wait(" + scalar_args(name) +
                ", ptr %status, ptr %q_pending_flags, ptr %cycle)");
        }
        else
        {
            line("call i32 @vu_scalar_wait(" + scalar_args(name) + ", ptr %cycle)");
        }
    }

    void schedule_scalar(const std::string& name, const std::string& value, uint32_t latency)
    {
        line("call void @vu_scalar_schedule(" + scalar_args(name) + ", ptr %cycle, i32 " +
            value + ", i32 " + std::to_string(latency) + ")");
    }

    bool emit_random_lower(uint32_t lo, uint32_t index, uint32_t fs,
        uint32_t ft, uint32_t mask)
    {
        auto current = operation("load i32, ptr %r, align 4");
        if (index == 0x42u || index == 0x43u)
        {
            const auto source = vf(fs, (lo >> 21u) & 3u);
            const auto value = index == 0x42u ? source :
                operation("xor i32 " + current + ", " + source);
            const auto bits = operation("and i32 " + value + ", 8388607");
            line("store i32 " + bits + ", ptr %r, align 4");
            return true;
        }
        if (index == 0x40u)
        {
            const auto a = operation("lshr i32 " + current + ", 4");
            const auto b = operation("lshr i32 " + current + ", 22");
            const auto mix = operation("xor i32 " + a + ", " + b);
            const auto bit = operation("and i32 " + mix + ", 1");
            const auto shifted = operation("shl i32 " + current + ", 1");
            const auto combined = operation("or i32 " + shifted + ", " + bit);
            current = operation("and i32 " + combined + ", 8388607");
            line("store i32 " + current + ", ptr %r, align 4");
        }
        const auto bits = operation("and i32 " + current + ", 8388607");
        const auto value = operation("or i32 " + bits + ", 1065353216");
        const std::array<std::string, 4> values{value, value, value, value};
        write_vector(ft, mask, values);
        return true;
    }

    bool emit_p_lower(uint32_t lo, uint32_t index, uint32_t fs,
        uint32_t ft, uint32_t mask)
    {
        if (index == 0x64u)
        {
            const auto value = operation("load i32, ptr %p, align 4");
            const std::array<std::string, 4> values{value, value, value, value};
            write_vector(ft, mask, values);
            return true;
        }
        if (index == 0x7bu)
        {
            wait_scalar("p");
            return true;
        }
        // EFU math is a shared host callback, preserving the interpreter's
        // float normalization and platform math implementation. The P
        // dependency pipeline and destination writeback remain native IR.
#ifdef EE_NATIVE_EFU
        // Keep the original six operands and callback ABI. The helper
        // returns the identical packed latency/result contract on either path.
        std::string call = "call i64 @efu_selected(ptr %efu, i32 " + std::to_string(index) +
#else
        std::string call = "call i64 %efu(i32 " + std::to_string(index) +
#endif
            ", i32 " + std::to_string((lo >> 21u) & 3u);
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            call += ", i32 " + vf(fs, lane);
        }
        const auto result = operation(call + ")");
        const auto value = operation("trunc i64 " + result + " to i32");
        const auto latency64 = operation("lshr i64 " + result + ", 32");
        const auto latency = operation("trunc i64 " + latency64 + " to i32");
        auto valid = operation("icmp ne i32 " + latency + ", 0");
        if (m_scalar_readiness)
        {
            const auto bounded = operation("icmp ule i32 " + latency + ", " +
                std::to_string(k_scalar_efu_max_latency));
            valid = operation("and i1 " + valid + ", " + bounded);
        }
        const auto label = "efu_ok_" + std::to_string(m_counter++);
        line("br i1 " + valid + ", label %" + label + ", label %fail");
        m_ir += label + ":\n";
        line("call void @vu_scalar_schedule(" + scalar_args("p") +
            ", ptr %cycle, i32 " + value + ", i32 " + latency + ")");
        return true;
    }

    bool emit_q_lower(uint32_t lo, uint32_t index, uint32_t fs, uint32_t ft)
    {
        if (index == 0x3bu)
        {
            wait_scalar("q");
            return true;
        }
        const auto rhs = vf(ft, (lo >> 23u) & 3u);
        const bool is_sqrt = index == 0x39u;
        const bool is_rsqrt = index == 0x3au;
        const auto lhs = is_sqrt ? std::string("0") : vf(fs, (lo >> 21u) & 3u);
        const auto value = is_sqrt
            ? operation("call i32 @vu_sqrt(i32 " + rhs + ")")
            : fp_binary(is_rsqrt ? "vu_rsqrt" : "vu_div", lhs, rhs);
        // Drain the previous producer before replacing the pending tuple.
        wait_scalar("q");
        const auto now = operation("load i32, ptr %cycle, align 4");
        const auto ready = operation("add i32 " + now + ", " +
            std::to_string(is_rsqrt ? 13u : 7u));
        const auto flags = operation("call i32 @vu_q_status(i32 0, i32 " +
            lhs + ", i32 " + rhs + ", i1 " +
            (is_sqrt ? "true" : "false") + ", i1 " +
            (is_rsqrt ? "true" : "false") + ")");
        line("store i32 " + value + ", ptr %q_pending, align 4");
        line("store i32 " + ready + ", ptr %q_ready, align 4");
        line("store i32 " + flags + ", ptr %q_pending_flags, align 4");
        return true;
    }

    void init_ring(const std::string& name)
    {
        const auto prefix = "%" + name + "_ring_";
        line(prefix + "head = alloca i32, align 4");
        line(prefix + "times = alloca [8 x i32], align 4");
        line(prefix + "values = alloca [8 x i32], align 4");
        line("store i32 0, ptr " + prefix + "head, align 4");
        line("store [8 x i32] zeroinitializer, ptr " + prefix + "times, align 4");
        const auto initial = operation("load i32, ptr %" + name + ", align 4");
        const auto lane = operation("insertelement <8 x i32> poison, i32 " + initial + ", i32 0");
        const auto all = operation("shufflevector <8 x i32> " + lane +
            ", <8 x i32> poison, <8 x i32> zeroinitializer");
        line("store <8 x i32> " + all + ", ptr " + prefix + "values, align 4");
    }

    void push_ring(const std::string& name, const std::string& time,
        const std::string& value)
    {
        const auto prefix = "%" + name + "_ring_";
        line("call void @vu_flag_push(ptr " + prefix + "head, ptr " +
            prefix + "times, ptr " + prefix + "values, i32 " + time +
            ", i32 " + value + ")");
    }

    std::string read_ring(const std::string& name)
    {
        const auto prefix = "%" + name + "_ring_";
        return operation("call i32 @vu_flag_read(ptr " + prefix +
            "head, ptr " + prefix + "times, ptr " + prefix +
            "values, i32 " + (name == "clip" ? m_issue_cycle : m_flag_time) + ")");
    }

    void store_flag_result(uint32_t target, const std::string& value)
    {
        store(target, operation("trunc i32 " + value + " to i16"));
    }

    void store_flag_predicate(uint32_t target, const std::string& predicate)
    {
        store(target, operation("zext i1 " + predicate + " to i16"));
    }

    bool emit_flag_lower(uint32_t lo, uint32_t major, uint32_t is, uint32_t it)
    {
        const auto imm24 = std::to_string(lo & 0xffffffu);
        const uint32_t imm12 = ((lo >> 10u) & 0x800u) | (lo & 0x7ffu);
        const auto immediate = std::to_string(imm12);
        if (major == 0x11u)
        {
            line("store i32 " + imm24 + ", ptr %clip, align 4");
            if ((m_flag_history_mask & k_clip_history) != 0u)
            {
                push_ring("clip", operation("sub i32 " + m_flag_time + ", 4"), imm24);
            }
            return true;
        }
        if (major == 0x15u)
        {
            m_fsset = static_cast<int32_t>(imm12 & 0xfc0u);
            return true;
        }
        if (major == 0x10u || major == 0x12u || major == 0x13u || major == 0x1cu)
        {
            const auto clip = operation("and i32 " + read_ring("clip") + ", 16777215");
            if (major == 0x10u)
            {
                store_flag_predicate(1u, operation("icmp eq i32 " + clip + ", " + imm24));
            }
            else if (major == 0x12u)
            {
                const auto bits = operation("and i32 " + clip + ", " + imm24);
                store_flag_predicate(1u, operation("icmp ne i32 " + bits + ", 0"));
            }
            else if (major == 0x13u)
            {
                const auto bits = operation("or i32 " + clip + ", " + imm24);
                store_flag_predicate(1u, operation("icmp eq i32 " + bits + ", 16777215"));
            }
            else
            {
                store_flag_result(it, operation("and i32 " + clip + ", 4095"));
            }
            return true;
        }
        if (major == 0x14u || major == 0x16u || major == 0x17u)
        {
            // FDIV current/sticky flags are visible on Q retirement,
            // independently of the four-pair FMAC flag history.
            const auto fmac = operation("and i32 " + read_ring("status") + ", 975");
            const auto live = operation("load i32, ptr %status, align 4");
            const auto fdiv = operation("and i32 " + live + ", 3120");
            const auto status = operation("or i32 " + fmac + ", " + fdiv);
            if (major == 0x14u)
            {
                store_flag_predicate(it, operation("icmp eq i32 " + status + ", " + immediate));
            }
            else
            {
                store_flag_result(it, operation(std::string(major == 0x16u ? "and" : "or") +
                    " i32 " + status + ", " + immediate));
            }
            return true;
        }
        if (major == 0x18u || major == 0x1au || major == 0x1bu)
        {
            const auto mac = operation("and i32 " + read_ring("mac") + ", 65535");
            const auto vi = operation("zext i16 " + reg(is) + " to i32");
            if (major == 0x18u)
            {
                store_flag_predicate(it, operation("icmp eq i32 " + mac + ", " + vi));
            }
            else
            {
                store_flag_result(it, operation(std::string(major == 0x1au ? "and" : "or") +
                    " i32 " + mac + ", " + vi));
            }
            return true;
        }
        return false;
    }

    std::string ready_pointer(uint32_t index)
    {
        return operation("getelementptr i32, ptr %ready, i32 " +
            std::to_string(index));
    }

    std::string max_ready(const std::string& cycle, uint32_t index)
    {
        const auto ready = operation("load i32, ptr " + ready_pointer(index) +
            ", align 4");
        const auto wait = operation("icmp ugt i32 " + ready + ", " + cycle);
        return operation("select i1 " + wait + ", i32 " + ready +
            ", i32 " + cycle);
    }

    std::string branch_vi(uint32_t index)
    {
        if (index == 0u)
        {
            return "0";
        }
        // Only a VI actually written by the preceding nonexempt lower
        // can differ from the current value. All upper writes target VF,
        // ACC or flags, never VI. Conditional branches do not write VI.
        const auto saved = operation("getelementptr i16, ptr %previous_vi, i32 " +
            std::to_string(index));
        const auto previous = operation("load i16, ptr " + saved + ", align 2");
        const auto current = reg(index);
        const auto bit = operation("and i32 " + m_pair_vi_mask + ", " +
            std::to_string(1u << index));
        const auto delayed = operation("icmp ne i32 " + bit + ", 0");
        return operation("select i1 " + delayed + ", i16 " + previous +
            ", i16 " + current);
    }

    bool emit_branch(uint32_t lo, uint32_t major, uint32_t is, uint32_t it)
    {
        if (major == 0x24u || major == 0x25u)
        {
            // JR/JALR read the current VI, not the delayed conditional
            // branch value. The switch guards unknown indirect targets.
            const auto target = operation("zext i16 " + reg(is) + " to i32");
            const auto bytes = operation("shl i32 " + target + ", 3");
            m_next_target = operation("and i32 " + bytes + ", 16383");
        }
        else
        {
            const auto target = std::to_string(relative_target(m_current_pc, lo));
            if (major == 0x20u || major == 0x21u)
            {
                m_next_target = target;
            }
            else
            {
                const char* predicate = nullptr;
                switch (major)
                {
                case 0x28u: predicate = "eq"; break;
                case 0x29u: predicate = "ne"; break;
                case 0x2cu: predicate = "slt"; break;
                case 0x2du: predicate = "sgt"; break;
                case 0x2eu: predicate = "sle"; break;
                case 0x2fu: predicate = "sge"; break;
                default: return false;
                }
                const auto lhs = branch_vi(is);
                const auto rhs = major == 0x28u || major == 0x29u ?
                    branch_vi(it) : "0";
                const auto taken = operation(std::string("icmp ") + predicate +
                    " i16 " + lhs + ", " + rhs);
                m_next_target = operation("select i1 " + taken + ", i32 " +
                    target + ", i32 " + m_pair_sequential);
            }
        }
        if (major == 0x21u || major == 0x25u)
        {
            store(it, std::to_string((m_current_pc + 16u) / 8u));
        }
        return true;
    }

    std::string operation(const std::string& instruction)
    {
        const auto value = tmp();
        line(value + " = " + instruction);
        return value;
    }

    // Only the VF/ACC bank used by the emitted microprogram is staged
    // here. AOT passes separate VF/ACC storage; its kick callback reads
    // VU data and its EFU callback receives raw scalar operands, never VF.
    // Non-escaping fixed-size allocas allow SROA/mem2reg across switch
    // targets and loops without changing the dispatcher or pair timing.
    std::string local_vf(uint32_t reg_index)
    {
        m_dynamic_vf_accessed.set(reg_index);
        return "%vf_local_" + std::to_string(reg_index);
    }

    bool local_vectors() const { return m_dynamic || (m_register_pilots & 1u) != 0u; }

    std::string acc_base()
    {
        if (!local_vectors())
        {
            return "%acc";
        }
        m_dynamic_acc_accessed = true;
        return "%acc_local";
    }

    void initialize_dynamic_vectors()
    {
        std::string prologue;
        for (uint32_t reg_index = 1u; reg_index < 32u; ++reg_index)
        {
            if (!m_dynamic_vf_accessed.test(reg_index))
            {
                continue;
            }
            const auto suffix = std::to_string(reg_index);
            const auto backing = "%vf_backing_" + suffix;
            const auto initial = "%vf_initial_" + suffix;
            const auto local = "%vf_local_" + suffix;
            prologue += "  " + backing + " = getelementptr i32, ptr %vf, i32 " +
                std::to_string(reg_index * 4u) + "\n";
            prologue += "  " + initial + " = load <4 x i32>, ptr " + backing + ", align 4\n";
            prologue += "  " + local + " = alloca <4 x i32>, align 16\n";
            prologue += "  store <4 x i32> " + initial + ", ptr " + local + ", align 16\n";
        }
        if (m_dynamic_acc_accessed)
        {
            prologue += "  %acc_initial = load <4 x i32>, ptr %acc, align 4\n"
                "  %acc_local = alloca <4 x i32>, align 16\n"
                "  store <4 x i32> %acc_initial, ptr %acc_local, align 16\n";
        }
        // The native ABI gives VI its own storage, inaccessible to kick
        // and EFU callbacks. Preserve every initial value, including paths
        // that do not execute a statically discovered write.
        for (uint32_t index = 1u; index < 16u; ++index)
        {
            if (!m_local_vi_accessed.test(index))
            {
                continue;
            }
            const auto suffix = std::to_string(index);
            prologue += "  %vi_backing_" + suffix + " = getelementptr i16, ptr %vi, i32 " +
                suffix + "\n  %vi_initial_" + suffix + " = load i16, ptr %vi_backing_" +
                suffix + ", align 2\n  %vi_local_" + suffix + " = alloca i16, align 2\n" +
                "  store i16 %vi_initial_" + suffix + ", ptr %vi_local_" + suffix + ", align 2\n";
        }
        m_ir.insert(m_dynamic_local_offset, prologue);
    }

    void flush_dynamic_vectors()
    {
        for (uint32_t reg_index = 1u; reg_index < 32u; ++reg_index)
        {
            if (m_dynamic_vf_written.test(reg_index))
            {
                const auto value = operation("load <4 x i32>, ptr " +
                    local_vf(reg_index) + ", align 16");
                line("store <4 x i32> " + value + ", ptr %vf_backing_" +
                    std::to_string(reg_index) + ", align 4");
            }
        }
        if (m_dynamic_acc_written)
        {
            const auto value = operation("load <4 x i32>, ptr " + acc_base() + ", align 16");
            line("store <4 x i32> " + value + ", ptr %acc, align 4");
        }
        for (uint32_t index = 1u; index < 16u; ++index)
        {
            if (m_local_vi_written.test(index))
            {
                const auto suffix = std::to_string(index);
                const auto value = operation("load i16, ptr %vi_local_" + suffix + ", align 2");
                line("store i16 " + value + ", ptr %vi_backing_" + suffix + ", align 2");
            }
        }
    }

    std::string vf_pointer(uint32_t reg_index, uint32_t lane)
    {
        if (local_vectors())
        {
            const auto base = local_vf(reg_index);
            return lane == 0u ? base : operation("getelementptr i32, ptr " +
                base + ", i32 " + std::to_string(lane));
        }
        return operation("getelementptr i32, ptr %vf, i32 " +
            std::to_string(reg_index * 4u + lane));
    }

    std::string vf(uint32_t reg_index, uint32_t lane)
    {
        if (reg_index == 0u)
        {
            return lane == 3u ? "1065353216" : "0";
        }
        auto& cached = m_vf_lanes[reg_index][lane];
        if (cached.empty())
        {
            const auto& vector = m_vf_vectors[reg_index];
            cached = vector.empty()
                ? operation("load i32, ptr " + vf_pointer(reg_index, lane) + ", align 4")
                : operation("extractelement <4 x i32> " + vector + ", i32 " + std::to_string(lane));
        }
        return cached;
    }

    std::string vf_vector(uint32_t reg_index)
    {
        if (reg_index == 0u)
        {
            return "<i32 0, i32 0, i32 0, i32 1065353216>";
        }
        auto& cached = m_vf_vectors[reg_index];
        if (cached.empty())
        {
            // Writes remain published at the original architectural point.
            // A full load therefore also sees any earlier partial writes.
            const auto& lanes = m_vf_lanes[reg_index];
            if (reuse_partial_vectors() && all_lanes_known(lanes))
            {
                cached = assemble_vector(lanes);
            }
            else
            {
                cached = operation("load <4 x i32>, ptr " + vf_pointer(reg_index, 0u) +
                    ", align 4");
            }
        }
        return cached;
    }

    std::string splat(const std::string& value)
    {
        const auto first = operation("insertelement <4 x i32> poison, i32 " +
            value + ", i32 0");
        return operation("shufflevector <4 x i32> " + first +
            ", <4 x i32> poison, <4 x i32> zeroinitializer");
    }

    std::string data_address(uint32_t reg_index, int32_t offset)
    {
        const auto base = operation("zext i16 " + reg(reg_index) + " to i32");
        const auto sum = operation("add i32 " + base + ", " + std::to_string(offset));
        const auto wrapped = operation("and i32 " + sum + ", 1023");
        return operation("shl i32 " + wrapped + ", 4");
    }

    std::string data_pointer(const std::string& address, uint32_t lane)
    {
        const auto offset = operation("add i32 " + address + ", " +
            std::to_string(lane * 4u));
        return operation("getelementptr i8, ptr %data, i32 " + offset);
    }

    std::string data_lane(const std::string& address, uint32_t lane)
    {
        return operation("load i32, ptr " + data_pointer(address, lane) + ", align 1");
    }

    void store_data_lane(const std::string& address, uint32_t lane,
        const std::string& value)
    {
        line("store i32 " + value + ", ptr " + data_pointer(address, lane) +
            ", align 1");
        m_writes_data = true;
    }

    void store_vector(uint32_t source, uint32_t mask, const std::string& address)
    {
        if (mask == 15u)
        {
            // VU data addresses wrap in quadwords, not individual lanes.
            // VF and VU data are disjoint buffers in the native ABI.
            const auto value = vf_vector(source);
            line("store <4 x i32> " + value + ", ptr " +
                data_pointer(address, 0u) + ", align 1");
            m_writes_data = true;
            return;
        }
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            if ((mask & (8u >> lane)) != 0u)
            {
                store_data_lane(address, lane, vf(source, lane));
            }
        }
    }

    void store_integer(uint32_t source, uint32_t mask, const std::string& address)
    {
        const auto value = operation("zext i16 " + reg(source) + " to i32");
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            if ((mask & (8u >> lane)) != 0u)
            {
                store_data_lane(address, lane, value);
            }
        }
    }

    std::string assemble_vector(const std::array<std::string, 4>& values)
    {
        std::string result = "poison";
        for (uint32_t lane = 0; lane < 4u; ++lane)
        {
            result = operation("insertelement <4 x i32> " + result + ", i32 " +
                values[lane] + ", i32 " + std::to_string(lane));
        }
        return result;
    }

    bool reuse_partial_vectors() const
    {
        // Extend only the existing opt-in local register residency pilot.
        return (m_register_pilots & 1u) != 0u;
    }

    static bool all_lanes_known(const std::array<std::string, 4>& values)
    {
        return std::all_of(values.begin(), values.end(),
            [](const std::string& value)
            {
                return !value.empty();
            });
    }

    std::string merge_cached_vector(std::string prior, uint32_t mask,
        const std::array<std::string, 4>& values, const std::string& vector)
    {
        if (!reuse_partial_vectors() || prior.empty())
        {
            return {};
        }

        // Do not read the backing buffer or materialize an unknown lane.
        // This is only an SSA cache update; original stores stay in order.
        line("; partial vector SSA reuse");
        if (!vector.empty())
        {
            std::string selected = "<";
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if (lane != 0u)
                {
                    selected += ", ";
                }
                selected += (mask & (8u >> lane)) != 0u ? "i1 true" : "i1 false";
            }
            selected += ">";
            return operation("select <4 x i1> " + selected + ", <4 x i32> " +
                vector + ", <4 x i32> " + prior);
        }

        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            if ((mask & (8u >> lane)) != 0u)
            {
                prior = operation("insertelement <4 x i32> " + prior + ", i32 " +
                    values[lane] + ", i32 " + std::to_string(lane));
            }
        }
        return prior;
    }

    void write_full_vf(uint32_t target, const std::string& value)
    {
        if (target != 0u)
        {
            if (local_vectors())
            {
                m_dynamic_vf_written.set(target);
            }
            line("store <4 x i32> " + value + ", ptr " +
                vf_pointer(target, 0u) + ", align 4");
            m_vf_vectors[target] = value;
            m_vf_lanes[target] = {};
        }
    }

    void write_vector(uint32_t target, uint32_t mask,
        const std::array<std::string, 4>& values,
        const std::string& vector = {})
    {
        if (target == 0u || mask == 0u)
        {
            return;
        }
        if (mask == 15u)
        {
            write_full_vf(target, vector.empty() ? assemble_vector(values) : vector);
            return;
        }
        if (local_vectors())
        {
            m_dynamic_vf_written.set(target);
        }
        m_vf_vectors[target] = merge_cached_vector(m_vf_vectors[target],
            mask, values, vector);
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            if ((mask & (8u >> lane)) != 0u)
            {
                line("store i32 " + values[lane] + ", ptr " +
                    vf_pointer(target, lane) + ", align 4");
                m_vf_lanes[target][lane] = values[lane];
            }
        }
    }

    void load_vector(uint32_t target, uint32_t mask, const std::string& address)
    {
        if (target != 0u && mask == 15u)
        {
            // A full quadword is contiguous even at the last wrapped
            // address (0x3ff0). Do not assume host data alignment.
            const auto value = operation("load <4 x i32>, ptr " +
                data_pointer(address, 0u) + ", align 1");
            write_full_vf(target, value);
            return;
        }
        std::array<std::string, 4> values{};
        if (target != 0u)
        {
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if ((mask & (8u >> lane)) != 0u)
                {
                    values[lane] = data_lane(address, lane);
                }
            }
            write_vector(target, mask, values);
        }
    }

    void load_integer(uint32_t target, uint32_t mask, const std::string& address,
        bool first_lane)
    {
        // ILW uses the last selected lane, ILWR the first selected lane.
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            if ((mask & (8u >> lane)) != 0u)
            {
                store(target, operation("trunc i32 " + data_lane(address, lane) + " to i16"));
                if (first_lane)
                {
                    break;
                }
            }
        }
    }

    void commit_upper()
    {
        // The original mask remains authoritative for arithmetic and flags.
        // Only architectural destination/latch publication is suppressed.
        const uint32_t live_mask = m_upper_mask & ~m_dead_upper_lanes;
        if (live_mask != m_upper_mask)
        {
            line("; dead upper lanes " + std::to_string(m_upper_mask & m_dead_upper_lanes));
            if (m_upper_acc)
            {
                line("; dead ACC latch lanes " + std::to_string(m_upper_mask & m_dead_upper_lanes));
            }
        }
        if (m_upper_acc)
        {
            if (local_vectors() && live_mask != 0u)
            {
                m_dynamic_acc_written = true;
            }
            if (live_mask == 15u)
            {
                const auto value = m_upper_vector.empty()
                    ? assemble_vector(m_upper_values) : m_upper_vector;
                line("store <4 x i32> " + value + ", ptr " + acc_base() + ", align 4");
                m_acc_vector = value;
                m_acc_lanes = {};
            }
            else if (live_mask != 0u)
            {
                m_acc_vector = merge_cached_vector(m_acc_vector,
                    live_mask, m_upper_values, m_upper_vector);
                for (uint32_t lane = 0u; lane < 4u; ++lane)
                {
                    if ((live_mask & (8u >> lane)) != 0u)
                    {
                        line("store i32 " + m_upper_values[lane] + ", ptr " +
                            acc_pointer(lane) + ", align 4");
                        m_acc_lanes[lane] = m_upper_values[lane];
                    }
                }
            }
            if (m_upper_flags && live_mask != 0u)
            {
                const auto latch = operation("load i32, ptr %acc_overflow, align 4");
                auto next = operation("and i32 " + latch + ", " + std::to_string(~live_mask));
                if (!m_upper_over_vector.empty())
                {
                    next = operation("or i32 " + next + ", " +
                        pack_flags(m_upper_over_vector, live_mask));
                }
                else
                {
                    for (uint32_t lane = 0u; lane < 4u; ++lane)
                    {
                        const uint32_t bit = 8u >> lane;
                        if ((live_mask & bit) != 0u)
                        {
                            const auto flag = operation("select i1 " + m_upper_overflow[lane] +
                                ", i32 " + std::to_string(bit) + ", i32 0");
                            next = operation("or i32 " + next + ", " + flag);
                        }
                    }
                }
                line("store i32 " + next + ", ptr %acc_overflow, align 4");
            }
        }
        else
        {
            write_vector(m_upper_target, live_mask, m_upper_values, m_upper_vector);
        }
        if (m_upper_flags)
        {
            emit_flags(m_upper_values, m_upper_mask);
        }
    }

    void init_deferred_mac()
    {
        line("%mac_pending = alloca i1, align 1");
        line("store i1 false, ptr %mac_pending, align 1");
        line("%mac_lanes = alloca <4 x i32>, align 16");
        line("store <4 x i32> zeroinitializer, ptr %mac_lanes, align 16");
    }

    void flush_deferred_mac()
    {
        if (!m_defer_mac)
        {
            return;
        }
        const auto lanes = operation("load <4 x i32>, ptr %mac_lanes, align 16");
        // Each lane holds Z/S/U/O in bits 0..3. Spread those bits into
        // architectural MAC positions, then combine the four lanes.
        std::string mac = "0";
        for (uint32_t group = 0u; group < 4u; ++group)
        {
            const auto bit = std::to_string(1u << group);
            const auto bits = operation("and <4 x i32> " + lanes +
                ", <i32 " + bit + ", i32 " + bit + ", i32 " + bit + ", i32 " + bit + ">");
            const auto set = operation("icmp ne <4 x i32> " + bits + ", zeroinitializer");
            const auto packed = pack_flags(set, 15u);
            const auto shifted = operation("shl i32 " + packed + ", " + std::to_string(group * 4u));
            mac = operation("or i32 " + mac + ", " + shifted);
        }
        const auto pending = operation("load i1, ptr %mac_pending, align 1");
        const auto old = operation("load i32, ptr %mac, align 4");
        const auto result = operation("select i1 " + pending + ", i32 " + mac + ", i32 " + old);
        line("store i32 " + result + ", ptr %mac, align 4");
    }

    std::string folded_mac_status(const std::string& mac)
    {
        const auto shift1 = operation("lshr i32 " + mac + ", 1");
        const auto fold1 = operation("or i32 " + mac + ", " + shift1);
        const auto shift2 = operation("lshr i32 " + fold1 + ", 2");
        const auto fold2 = operation("or i32 " + fold1 + ", " + shift2);
        const auto nibble = operation("and i32 " + fold2 + ", 4369");
        auto packed = nibble;
        for (uint32_t shift : {3u, 6u, 9u})
        {
            const auto moved = operation("lshr i32 " + nibble + ", " + std::to_string(shift));
            packed = operation("or i32 " + packed + ", " + moved);
        }
        return operation("and i32 " + packed + ", 15");
    }

    std::string pack_flags(const std::string& lanes, uint32_t mask)
    {
        // x,y,z,w map to guest MAC bits 8,4,2,1 respectively.
        const auto reversed = operation("shufflevector <4 x i1> " + lanes +
            ", <4 x i1> poison, <4 x i32> <i32 3, i32 2, i32 1, i32 0>");
        const auto packed = operation("bitcast <4 x i1> " + reversed + " to i4");
        const auto bits = operation("zext i4 " + packed + " to i32");
        return mask == 15u ? bits :
            operation("and i32 " + bits + ", " + std::to_string(mask));
    }

    // Only admitted straight-line programs have no flag observers,
    // scalar retirement, external callbacks or internal control-flow joins.
    // The native ABI supplies independent architectural storage.
    bool straight_status_chain() const
    {
        return !m_dynamic && (m_register_pilots & 512u) != 0u;
    }

    std::string read_fmac_status()
    {
        if (straight_status_chain() && !m_straight_status.empty())
        {
            return m_straight_status;
        }
        return operation("load i32, ptr %status, align 4");
    }

    void write_fmac_status(const std::string& value)
    {
        if (straight_status_chain())
        {
            m_straight_status = value;
        }
        else
        {
            line("store i32 " + value + ", ptr %status, align 4");
        }
    }

    void emit_flags(const std::array<std::string, 4>& values, uint32_t mask)
    {
        std::string mac = "0";
        std::string deferred_current;
        const bool dead_mac = m_dead_mac && !m_upper_vector.empty() && !m_defer_mac;
        // In an admitted straight-line invocation the same later FMAC
        // overwrites both MAC and current Z/S/U/O. No flag history,
        // FSSET, Q/P retirement or callback may observe the projection.
        // Keep the rejected SSA chain separate from this experiment.
        if (dead_mac && !m_dynamic && (m_register_pilots & 1024u) != 0u &&
            (m_register_pilots & 512u) == 0u)
        {
            const auto old = read_fmac_status();
            const auto status = operation("call i32 @vu_status_sticky(<4 x i32> " +
                m_upper_vector + ", <4 x i1> " + m_upper_under_vector +
                ", <4 x i1> " + m_upper_over_vector +
                ", <4 x i32> " + m_upper_sticky_vector +
                ", i32 " + std::to_string(mask) + ", i32 " + old + ")");
            line("; p5q dead MAC packing");
            line("; projected FMAC current STATUS");
            write_fmac_status(status);
            return;
        }
        // Keep the deferred publication pilot and scalar path unchanged.
        if (!m_upper_vector.empty() && !m_defer_mac)
        {
            const auto old = read_fmac_status();
            const auto result = operation("call { i32, i32 } @vu_flags_reduce(<4 x i32> " +
                m_upper_vector + ", <4 x i1> " + m_upper_under_vector +
                ", <4 x i1> " + m_upper_over_vector +
                ", <4 x i32> " + m_upper_sticky_vector +
                ", i32 " + std::to_string(mask) + ", i32 " + old +
                ", i1 " + (dead_mac ? "false" : "true") + ")");
            if (!dead_mac)
            {
                mac = operation("extractvalue { i32, i32 } " + result + ", 0");
                line("store i32 " + mac + ", ptr %mac, align 4");
            }
            else
            {
                // The existing liveness proof permits an unobservable
                // history placeholder, never an architectural MAC write.
                line("; p5q dead MAC packing");
            }
            const auto status = operation("extractvalue { i32, i32 } " + result + ", 1");
            write_fmac_status(status);
            if ((m_flag_history_mask & k_mac_history) != 0u)
            {
                push_ring("mac", m_flag_time, mac);
            }
            if ((m_flag_history_mask & k_status_history) != 0u)
            {
                push_ring("status", m_flag_time, status);
            }
            return;
        }
        if (!m_upper_vector.empty())
        {
            const auto exp = operation("and <4 x i32> " + m_upper_vector +
                ", <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>");
            const auto zero = operation("icmp eq <4 x i32> " + exp + ", zeroinitializer");
            const auto sign = operation("icmp slt <4 x i32> " + m_upper_vector + ", zeroinitializer");
            std::string lanes = "zeroinitializer";
            for (const auto& group : {std::make_pair(zero, 1u), std::make_pair(sign, 2u),
                std::make_pair(m_upper_under_vector, 4u), std::make_pair(m_upper_over_vector, 8u)})
            {
                const auto bit = std::to_string(group.second);
                const auto value = operation("select <4 x i1> " + group.first +
                    ", <4 x i32> <i32 " + bit + ", i32 " + bit + ", i32 " + bit +
                    ", i32 " + bit + ">, <4 x i32> zeroinitializer");
                lanes = operation("or <4 x i32> " + lanes + ", " + value);
            }
            if (mask != 15u)
            {
                std::string active = "<";
                for (uint32_t lane = 0u; lane < 4u; ++lane)
                {
                    if (lane != 0u)
                    {
                        active += ", ";
                    }
                    active += (mask & (8u >> lane)) != 0u ? "i32 -1" : "i32 0";
                }
                lanes = operation("and <4 x i32> " + lanes + ", " + active + ">");
            }
            line("store <4 x i32> " + lanes + ", ptr %mac_lanes, align 16");
            line("store i1 true, ptr %mac_pending, align 1");
            deferred_current = operation("call i32 @llvm.vector.reduce.or.v4i32(<4 x i32> " + lanes + ")");
        }
        else for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            const uint32_t bit = 8u >> lane;
            if ((mask & bit) == 0u)
            {
                continue;
            }
            const auto exp = operation("and i32 " + values[lane] + ", 2139095040");
            const auto zero = operation("icmp eq i32 " + exp + ", 0");
            const auto sign = operation("icmp slt i32 " + values[lane] + ", 0");
            const auto& overflow = m_upper_overflow[lane];
            const auto& underflow = m_upper_underflow[lane];
            for (const auto& test : {std::make_pair(zero, bit),
                                     std::make_pair(sign, bit << 4u),
                                     std::make_pair(underflow, bit << 8u),
                                     std::make_pair(overflow, bit << 12u)})
            {
                const auto flag = operation("select i1 " + test.first +
                    ", i32 " + std::to_string(test.second) + ", i32 0");
                mac = operation("or i32 " + mac + ", " + flag);
            }
        }
        if (deferred_current.empty())
        {
            line("store i32 " + mac + ", ptr %mac, align 4");
            if (m_defer_mac)
            {
                line("store i1 false, ptr %mac_pending, align 1");
            }
        }
        const auto old = read_fmac_status();
        auto status = operation("and i32 " + old + ", 4080");
        if (!m_upper_sticky_vector.empty() && mask == 15u)
        {
            const auto sticky = operation("call i32 @llvm.vector.reduce.or.v4i32(<4 x i32> " +
                m_upper_sticky_vector + ")");
            status = operation("or i32 " + status + ", " + sticky);
        }
        else
        {
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if ((mask & (8u >> lane)) != 0u)
                {
                    status = operation("or i32 " + status + ", " + m_upper_sticky[lane]);
                }
            }
        }
        if (!deferred_current.empty() || (m_register_pilots & 32u) != 0u)
        {
            const auto current = deferred_current.empty() ? folded_mac_status(mac) : deferred_current;
            const auto sticky = operation("shl i32 " + current + ", 6");
            const auto flags = operation("or i32 " + current + ", " + sticky);
            status = operation("or i32 " + status + ", " + flags);
        }
        else for (uint32_t group = 0u; group < 4u; ++group)
        {
            const auto bits = operation("and i32 " + mac + ", " +
                std::to_string(15u << (group * 4u)));
            const auto any = operation("icmp ne i32 " + bits + ", 0");
            const auto flag = operation("select i1 " + any + ", i32 " +
                std::to_string((1u << group) | (1u << (group + 6u))) + ", i32 0");
            status = operation("or i32 " + status + ", " + flag);
        }
        write_fmac_status(status);
        if ((m_flag_history_mask & k_mac_history) != 0u)
        {
            push_ring("mac", m_flag_time, mac);
        }
        if ((m_flag_history_mask & k_status_history) != 0u)
        {
            push_ring("status", m_flag_time, status);
        }
    }

    std::string acc_pointer(uint32_t lane)
    {
        const auto base = acc_base();
        return lane == 0u ? base : operation("getelementptr i32, ptr " +
            base + ", i32 " + std::to_string(lane));
    }

    std::string acc(uint32_t lane)
    {
        auto& value = m_acc_lanes[lane];
        if (value.empty())
        {
            value = m_acc_vector.empty()
                ? operation("load i32, ptr " + acc_pointer(lane) + ", align 4")
                : operation("extractelement <4 x i32> " + m_acc_vector + ", i32 " +
                    std::to_string(lane));
        }
        return value;
    }

    std::string acc_vector()
    {
        if (m_acc_vector.empty())
        {
            if (reuse_partial_vectors() && all_lanes_known(m_acc_lanes))
            {
                m_acc_vector = assemble_vector(m_acc_lanes);
            }
            else
            {
                m_acc_vector = operation("load <4 x i32>, ptr " + acc_base() + ", align 4");
            }
        }
        return m_acc_vector;
    }

    std::string fp_binary(const char* helper, const std::string& lhs,
        const std::string& rhs)
    {
        return operation(std::string("call i32 @") + helper +
            "(i32 " + lhs + ", i32 " + rhs + ")");
    }

    bool emit_upper(uint32_t hi)
    {
        const uint32_t funct = hi & 63u;
        const bool special = funct >= 0x3cu;
        const uint32_t op = special ?
            (((hi >> 6u) & 31u) << 2u) | (funct & 3u) : funct;
        const uint32_t mask = (hi >> 21u) & 15u;
        const uint32_t fs = (hi >> 11u) & 31u;
        const uint32_t ft = (hi >> 16u) & 31u;
        const uint32_t fd = (hi >> 6u) & 31u;
        if (special && op == 0x2fu)
        {
            return true;
        }

        const bool abs = special && op == 0x1du;
        const bool cross = op == 0x2eu;
        const bool conversion = special && op >= 0x10u && op <= 0x17u;
        if (special && op == 0x1fu)
        {
            if (!m_flag_pipeline)
            {
                return false;
            }
            const auto source = vf_vector(fs);
            const auto w = vf(ft, 3u);
            const auto bits = operation("call i32 @vu_clip6_simd(<4 x i32> " +
                source + ", i32 " + w + ")");
            const auto old = operation("load i32, ptr %clip, align 4");
            const auto shifted = operation("shl i32 " + old + ", 6");
            const auto combined = operation("or i32 " + shifted + ", " + bits);
            m_pending_clip = operation("and i32 " + combined + ", 16777215");
            return true;
        }
        const bool madd = (op >= 0x08u && op <= 0x0bu) ||
            op == 0x21u || op == 0x23u || op == 0x29u;
        const bool msub = (op >= 0x0cu && op <= 0x0fu) ||
            op == 0x25u || op == 0x27u || op == 0x2du;
        const bool mul = (op >= 0x18u && op <= 0x1cu) ||
            op == 0x1eu || op == 0x2au;
        const char* helper = nullptr;
        if (op <= 0x03u || op == 0x20u || op == 0x22u || op == 0x28u)
        {
            helper = "vu_add";
        }
        else if ((op >= 0x04u && op <= 0x07u) ||
            op == 0x24u || op == 0x26u || op == 0x2cu)
        {
            helper = "vu_sub";
        }
        else if (mul)
        {
            helper = "vu_mul";
        }
        else if (!special && ((op >= 0x10u && op <= 0x13u) ||
            op == 0x1du || op == 0x2bu))
        {
            helper = "vu_max";
        }
        else if (!special && ((op >= 0x14u && op <= 0x17u) ||
            op == 0x1fu || op == 0x2fu))
        {
            helper = "vu_min";
        }
        if (!conversion && !abs && !cross && !madd && !msub && helper == nullptr)
        {
            return false;
        }
        const bool flags = !conversion && !abs && !(op >= 0x10u && op <= 0x17u) &&
            op != 0x1du && op != 0x1fu && op != 0x2bu && op != 0x2fu;
        const bool uses_q = op == 0x1cu || op == 0x20u || op == 0x21u ||
            op == 0x24u || op == 0x25u;
        const bool uses_i = op == 0x1du || op == 0x1eu || op == 0x1fu ||
            op == 0x22u || op == 0x23u || op == 0x26u || op == 0x27u;
        const uint32_t write_mask = cross ? 0xeu : mask;
        std::array<std::string, 4> values{};
        // Multi-lane MAX/MINI preserve raw guest ordering, including
        // signed zero and every exponent payload. Stage before lower writes.
        const bool extreme = !special && ((op >= 0x10u && op <= 0x17u) ||
            op == 0x1du || op == 0x1fu || op == 0x2bu || op == 0x2fu);
        if (extreme && (write_mask & (write_mask - 1u)) != 0u)
        {
            const auto lhs = vf_vector(fs);
            std::string rhs;
            if (op <= 0x17u)
            {
                rhs = splat(vf(ft, funct & 3u));
            }
            else if (uses_i)
            {
                rhs = splat(operation("load i32, ptr %i, align 4"));
            }
            else
            {
                rhs = vf_vector(ft);
            }
            const bool maximum = op <= 0x13u || op == 0x1du || op == 0x2bu;
            const auto bits = operation("call <4 x i32> @vu_extreme4(<4 x i32> " +
                lhs + ", <4 x i32> " + rhs + ", i1 " +
                (maximum ? "true" : "false") + ")");
            m_upper_vector = bits;
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if ((write_mask & (8u >> lane)) != 0u)
                {
                    values[lane] = operation("extractelement <4 x i32> " + bits +
                        ", i32 " + std::to_string(lane));
                }
            }
            m_upper_target = fd;
            m_upper_mask = write_mask;
            m_upper_values = std::move(values);
            m_upper_flags = false;
            m_upper_acc = false;
            return true;
        }
        // Stage all active lanes before lower execution. Single-lane FMAC
        // keeps scalar lowering; multi-lane FMAC uses integer vectors.
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        if (conversion && (write_mask & (write_mask - 1u)) != 0u)
        {
            constexpr uint32_t fractions[]{0u, 4u, 12u, 15u};
            const std::string helper_name = op <= 0x13u ?
                "native_vu_from_fixed4" : "native_vu_to_fixed4";
            const auto source = vf_vector(fs);
            const auto bits = operation("call <4 x i32> @" + helper_name +
                "(<4 x i32> " + source + ", i32 " + std::to_string(fractions[op & 3u]) + ")");
            m_upper_vector = bits;
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if ((write_mask & (8u >> lane)) != 0u)
                {
                    values[lane] = operation("extractelement <4 x i32> " + bits +
                        ", i32 " + std::to_string(lane));
                }
            }
        }
        else
#endif
        if (flags && (write_mask & (write_mask - 1u)) != 0u)
        {
            const uint32_t kind = (cross && special) || mul ? 2u :
                madd ? 3u : (msub || cross) ? 4u :
                std::string(helper) == "vu_sub" ? 1u : 0u;
            const bool mac = kind >= 3u;
            auto lhs = vf_vector(fs);
            std::string rhs;
            if (cross)
            {
                lhs = operation("shufflevector <4 x i32> " + lhs +
                    ", <4 x i32> poison, <4 x i32> <i32 1, i32 2, i32 0, i32 0>");
                rhs = operation("shufflevector <4 x i32> " + vf_vector(ft) +
                    ", <4 x i32> poison, <4 x i32> <i32 2, i32 0, i32 1, i32 0>");
            }
            else if (op <= 0x1bu)
            {
                rhs = splat(vf(ft, funct & 3u));
            }
            else if (uses_q || uses_i)
            {
                rhs = splat(operation(uses_q ? "load i32, ptr %q, align 4" :
                    "load i32, ptr %i, align 4"));
            }
            else
            {
                rhs = vf_vector(ft);
            }
            if (write_mask != 15u)
            {
                std::string active = "<";
                for (uint32_t lane = 0u; lane < 4u; ++lane)
                {
                    if (lane != 0u)
                    {
                        active += ", ";
                    }
                    active += (write_mask & (8u >> lane)) != 0u ? "i1 true" : "i1 false";
                }
                active += ">";
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
                if (kind < 2u)
                {
                    // Dummy normal operands prevent inactive lanes from
                    // forcing a whole-vector strict ADD/SUB fallback.
                    const std::string normal = "<i32 1065353216, i32 1065353216, i32 1065353216, i32 1065353216>";
                    lhs = operation("select <4 x i1> " + active + ", <4 x i32> " +
                        lhs + ", <4 x i32> " + normal);
                    rhs = operation("select <4 x i1> " + active + ", <4 x i32> " +
                        rhs + ", <4 x i32> " + normal);
                }
                else
#endif
                {
                    // Inactive lanes cannot enter the Booth correction path.
                    lhs = operation("select <4 x i1> " + active + ", <4 x i32> " +
                        lhs + ", <4 x i32> zeroinitializer");
                }
            }
            const auto acc_value = mac ? acc_vector() : std::string("zeroinitializer");
            std::string latched = "zeroinitializer";
            if (mac)
            {
                const auto latch = splat(operation("load i32, ptr %acc_overflow, align 4"));
                const auto bits = operation("and <4 x i32> " + latch +
                    ", <i32 8, i32 4, i32 2, i32 1>");
                latched = operation("icmp ne <4 x i32> " + bits + ", zeroinitializer");
            }
            const std::string type = "{ <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> }";
            std::string bits, over, under, sticky;
            if ((m_register_pilots & 64u) != 0u && kind == 2u && !cross &&
                op <= 0x1bu && ft == 0u && (funct & 3u) != 3u)
            {
                // VF0.xyz is +0. Exact multiplication is signed zero
                // even for exponent-255 operands, with no range events.
                bits = operation("and <4 x i32> " + lhs +
                    ", <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>");
                over = under = sticky = "zeroinitializer";
            }
            else
            {
                const auto result = operation("call " + type + " @vu_fmac4(i32 " +
                    std::to_string(kind) + ", <4 x i32> " + acc_value +
                    ", <4 x i32> " + lhs + ", <4 x i32> " + rhs +
                    ", <4 x i1> " + latched + ")");
                bits = operation("extractvalue " + type + " " + result + ", 0");
                over = operation("extractvalue " + type + " " + result + ", 1");
                under = operation("extractvalue " + type + " " + result + ", 2");
                sticky = operation("extractvalue " + type + " " + result + ", 3");
            }
            m_upper_vector = bits;
            m_upper_over_vector = over;
            m_upper_under_vector = under;
            m_upper_sticky_vector = sticky;
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if ((write_mask & (8u >> lane)) != 0u)
                {
                    const auto index = ", i32 " + std::to_string(lane);
                    values[lane] = operation("extractelement <4 x i32> " + bits + index);
                    m_upper_overflow[lane] = operation("extractelement <4 x i1> " + over + index);
                    m_upper_underflow[lane] = operation("extractelement <4 x i1> " + under + index);
                    m_upper_sticky[lane] = operation("extractelement <4 x i32> " + sticky + index);
                }
            }
        }
        else
        {
            for (uint32_t lane = 0u; lane < 4u; ++lane)
            {
                if ((write_mask & (8u >> lane)) == 0u)
                {
                    continue;
                }
                const auto lhs = vf(fs, cross ? (lane + 1u) % 3u : lane);
                if (conversion)
                {
                    constexpr uint32_t fractions[]{0u, 4u, 12u, 15u};
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
                    values[lane] = fp_binary(op <= 0x13u ? "native_vu_from_fixed" : "native_vu_to_fixed",
                        lhs, std::to_string(fractions[op & 3u]));
#else
                    values[lane] = fp_binary(op <= 0x13u ? "vu_from_fixed" : "vu_to_fixed",
                        lhs, std::to_string(fractions[op & 3u]));
#endif
                }
                else if (abs)
                {
                    values[lane] = operation("and i32 " + lhs + ", 2147483647");
                }
                else
                {
                    const auto rhs = cross ? vf(ft, (lane + 2u) % 3u) :
                        op <= 0x1bu ? vf(ft, funct & 3u) :
                        uses_q ? operation("load i32, ptr %q, align 4") : uses_i ?
                        operation("load i32, ptr %i, align 4") : vf(ft, lane);
                    if (flags)
                    {
                        const uint32_t kind = (cross && special) || mul ? 2u :
                            madd ? 3u : (msub || cross) ? 4u :
                            std::string(helper) == "vu_sub" ? 1u : 0u;
                        const bool mac = kind >= 3u;
                        const auto acc_value = mac ? acc(lane) : std::string("0");
                        std::string latched = "false";
                        if (mac)
                        {
                            const auto latch = operation("load i32, ptr %acc_overflow, align 4");
                            const auto bit = operation("and i32 " + latch + ", " + std::to_string(8u >> lane));
                            latched = operation("icmp ne i32 " + bit + ", 0");
                        }
                        const auto tuple = operation("call { i32, i1, i1, i32 } @vu_fmac(i32 " +
                            std::to_string(kind) + ", i32 " + acc_value + ", i32 " + lhs +
                            ", i32 " + rhs + ", i1 " + latched + ")");
                        const std::string type = "extractvalue { i32, i1, i1, i32 } ";
                        values[lane] = operation(type + tuple + ", 0");
                        m_upper_overflow[lane] = operation(type + tuple + ", 1");
                        m_upper_underflow[lane] = operation(type + tuple + ", 2");
                        m_upper_sticky[lane] = operation(type + tuple + ", 3");
                    }
                    else
                    {
                        values[lane] = fp_binary(helper, lhs, rhs);
                    }
                }
            }
        }
        m_upper_target = conversion || abs ? ft : fd;
        m_upper_mask = write_mask;
        m_upper_values = std::move(values);
        m_upper_flags = flags;
        m_upper_acc = special && !abs && !conversion;
        return true;
    }

    std::string tmp()
    {
        return "%v" + std::to_string(m_counter++);
    }

    void line(const std::string& text)
    {
        m_ir += "  " + text + "\n";
    }

    std::string pointer(uint32_t reg_index)
    {
        if (m_dynamic && (m_register_pilots & 2u) != 0u &&
            reg_index != 0u && reg_index < 16u)
        {
            m_local_vi_accessed.set(reg_index);
            return "%vi_local_" + std::to_string(reg_index);
        }
        const auto result = tmp();
        line(result + " = getelementptr i16, ptr %vi, i32 " +
            std::to_string(reg_index));
        return result;
    }

    std::string reg(uint32_t reg_index)
    {
        if (reg_index == 0u)
        {
            return "0";
        }
        const auto address = pointer(reg_index);
        const auto value = tmp();
        line(value + " = load i16, ptr " + address + ", align 2");
        return value;
    }

    void store(uint32_t reg_index, const std::string& value)
    {
        if (reg_index != 0u)
        {
            const auto address = pointer(reg_index);
            if (m_dynamic && (m_register_pilots & 2u) != 0u && reg_index < 16u)
            {
                m_local_vi_written.set(reg_index);
            }
            const uint32_t bit = 1u << reg_index;
            if (m_dynamic && m_delay_vi_writes &&
                (m_branch_vi_mask & bit) != 0u && (m_delay_vi_mask & bit) == 0u)
            {
                // Capture the pre-pair value once, even when ILW writes
                // several selected lanes to the same integer register.
                const auto previous = operation("load i16, ptr " + address + ", align 2");
                const auto saved = operation("getelementptr i16, ptr %previous_vi, i32 " +
                    std::to_string(reg_index));
                line("store i16 " + previous + ", ptr " + saved + ", align 2");
                m_delay_vi_mask |= bit;
            }
            line("store i16 " + value + ", ptr " + address + ", align 2");
        }
    }

    void binary(const char* op, uint32_t target, uint32_t source,
        const std::string& rhs)
    {
        if (target != 0u)
        {
            const auto lhs = reg(source);
            const auto result = tmp();
            // No nsw/nuw: VI arithmetic wraps at 16 bits.
            line(result + " = " + op + " i16 " + lhs + ", " + rhs);
            store(target, result);
        }
    }

    std::string m_ir;
    const uint32_t m_register_pilots;
    bool m_ready_plan_enabled = false;
    std::bitset<144> m_runtime_ready{};
    bool m_defer_mac = false;
    bool m_dead_mac = false;
    uint32_t m_dead_upper_lanes = 0u;
    std::string m_straight_status;
    std::bitset<16> m_local_vi_accessed{}, m_local_vi_written{};
    // Write-through SSA cache: within a dynamic pair or across the proven
    // straight-line path. Lower writes update cache before upper retirement.
    size_t m_dynamic_local_offset = 0u;
    std::bitset<32> m_dynamic_vf_accessed{}, m_dynamic_vf_written{};
    bool m_dynamic_acc_accessed = false;
    bool m_dynamic_acc_written = false;
    std::array<std::array<std::string, 4>, 32> m_vf_lanes{};
    std::array<std::string, 32> m_vf_vectors{};
    std::array<std::string, 4> m_acc_lanes{};
    std::string m_acc_vector;
    std::string m_upper_vector, m_upper_over_vector, m_upper_under_vector, m_upper_sticky_vector;
    std::array<std::string, 4> m_upper_values{};
    std::array<std::string, 4> m_upper_overflow{};
    std::array<std::string, 4> m_upper_underflow{};
    std::array<std::string, 4> m_upper_sticky{};
    uint32_t m_upper_target = 0u;
    uint32_t m_upper_mask = 0u;
    bool m_upper_flags = false;
    bool m_upper_acc = false;
    bool m_writes_data = false;
    bool m_dynamic = false;
    bool m_delay_vi_writes = false;
    uint32_t m_delay_vi_mask = 0u;
    uint32_t m_branch_vi_mask = 0u;
    bool m_flag_pipeline = false;
    uint32_t m_flag_history_mask = 0u;
    bool m_q_pipeline = false;
    bool m_p_pipeline = false;
    bool m_scalar_readiness = false;
    std::string m_flag_time;
    std::string m_issue_cycle;
    std::string m_pending_clip;
    int32_t m_fsset = -1;
    uint32_t m_current_pc = 0u;
    std::string m_next_target;
    std::string m_pair_steps, m_pair_npc, m_pair_sequential, m_pair_vi_mask;
    uint32_t m_counter = 0u;
};
} // namespace

// Restrict the first pilot to adjacent ADD/SUB/MUL vector or ACC
// writes. Unlike scoreboard timing metadata, this proof refuses any
// possible next upper source alias and any nonliteral lower observer.
static uint32_t dead_adjacent_upper_lanes(uint32_t hi, uint32_t next_lo,
    uint32_t next_hi)
{
    if ((next_hi & 0x38000000u) != 0u ||
        ((next_hi & 0x80000000u) == 0u && next_lo != 0x8000033cu))
    {
        return 0u;
    }
    const auto decode = [](uint32_t word)
    {
        const uint32_t funct = word & 63u;
        return funct >= 0x3cu ? (((word >> 6u) & 31u) << 2u) | (funct & 3u) : funct;
    };
    const auto independent = [](uint32_t op)
    {
        return op == 0x28u || op == 0x2au || op == 0x2cu;
    };
    const bool acc = (hi & 63u) >= 0x3cu;
    const bool next_acc = (next_hi & 63u) >= 0x3cu;
    if (acc != next_acc || !independent(decode(hi)) || !independent(decode(next_hi)))
    {
        return 0u;
    }
    if (!acc)
    {
        const uint32_t fd = (hi >> 6u) & 31u;
        if (fd == 0u || fd != ((next_hi >> 6u) & 31u) ||
            fd == ((next_hi >> 11u) & 31u) || fd == ((next_hi >> 16u) & 31u))
        {
            return 0u;
        }
    }
    return ((hi >> 21u) & (next_hi >> 21u)) & 15u;
}

// Extend only across neutral pairs with no VF/ACC/latch observations.
// Retain adjacent proof for the actual overwriter; cap lift-time work.
static uint32_t dead_window_upper_lanes(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t pc, uint32_t hi, uint32_t steps)
{
    bool terminal = (hi & 0x40000000u) != 0u;
    for (uint32_t distance = 1u; distance <= 8u && steps + distance <= 2049u;
        ++distance)
    {
        pc = (pc + 8u) & 0x3fffu;
        const uint32_t lo = read_word(code.data() + pc);
        const uint32_t upper = read_word(code.data() + pc + 4u);
        // Only exact upper NOP (with I/E controls), and lower NOP or I.
        // Never skip the terminal delay pair or unsupported debug bits.
        if (terminal || (upper & 0x3fffffffu) != 0x000002ffu ||
            ((upper & 0x80000000u) == 0u && lo != 0x8000033cu))
        {
            return dead_adjacent_upper_lanes(hi, lo, upper);
        }
        terminal = (upper & 0x40000000u) != 0u;
    }
    return 0u;
}

s_ee_vu1_ir_program vu1_lift_straight_line_ir(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t address, uint32_t register_pilots)
{
    if ((address & 7u) != 0u)
    {
        return {};
    }
    // Straight-line admission excludes lower flag observers, XGKICK,
    // Q/P producers and branches. Every accepted pair executes once in
    // this bounded sequence, including the E delay slot. Only the last
    // MAC publication is live at exit. Use execution ordinal rather
    // than PC: the 2049th pair can revisit the entry after a full wrap.
    uint32_t last_mac = 0u;
    if ((register_pilots & 256u) != 0u && (register_pilots & 16u) == 0u)
    {
        uint32_t scan = address & 0x3ff8u;
        bool scan_ending = false;
        bool complete = false;
        for (uint32_t step = 1u; step <= 2049u; ++step)
        {
            const uint32_t lo = read_word(code.data() + scan);
            const uint32_t hi = read_word(code.data() + scan + 4u);
            if ((hi & 0x38000000u) != 0u || is_flag_pair(lo, hi) ||
                is_q_pair(lo, hi) || is_p_pair(lo, hi) || is_kick_pair(lo, hi) ||
                is_branch(lo, hi))
            {
                return {};
            }
            if (upper_writes_mac(hi))
            {
                last_mac = step;
            }
            if (scan_ending)
            {
                complete = true;
                break;
            }
            scan_ending = (hi & 0x40000000u) != 0u;
            scan = (scan + 8u) & 0x3fffu;
        }
        if (!complete)
        {
            return {};
        }
    }
    // The original emitter still validates every pair and refuses the
    // whole program on unsupported encodings; the scan is not admission.
    c_straight_line_emitter emitter(register_pilots);
    s_ee_vu1_dependency dependencies{};
    uint32_t cycle = 16u;
    uint32_t pc = address & 0x3ff8u;
    bool ending = false;
    // A straight-line program must encounter E within one revolution
    // of micro memory, followed by its actual delay-slot pair.
    for (uint32_t steps = 1u; steps <= 2049u; ++steps)
    {
        const uint32_t lo = read_word(code.data() + pc);
        const uint32_t hi = read_word(code.data() + pc + 4u);
        emitter.set_dead_mac(steps < last_mac && upper_writes_mac(hi));
        // Never inspect beyond the actual E delay slot, including wrap.
        // Exclude existing residency and rejected STATUS chain pilots.
        uint32_t dead_lanes = 0u;
        if (!ending && (register_pilots & 2048u) != 0u &&
            (register_pilots & (1u | 16u | 512u)) == 0u)
        {
            const uint32_t next_pc = (pc + 8u) & 0x3fffu;
            dead_lanes = (register_pilots & 4096u) != 0u ?
                dead_window_upper_lanes(code, pc, hi, steps) :
                dead_adjacent_upper_lanes(hi, read_word(code.data() + next_pc),
                    read_word(code.data() + next_pc + 4u));
        }
        emitter.set_dead_upper_lanes(dead_lanes);
        if (is_flag_pair(lo, hi) || is_q_pair(lo, hi) ||
            is_p_pair(lo, hi) || is_kick_pair(lo, hi) || !emitter.emit(lo, hi))
        {
            return {};
        }
        // With no branches, Q/P producers or dynamic waits, the
        // same scoreboard can calculate all issue cycles at lift time.
        const auto use = s_ee_vu1_dependency::decode(lo, hi);
        cycle = dependencies.issue(use, cycle + 1u);
        dependencies.retire(use, cycle);
        pc = (pc + 8u) & 0x3fffu;
        if (ending)
        {
            return {emitter.finish(steps, cycle - 16u, pc), steps, cycle - 16u, pc,
                emitter.writes_data()};
        }
        ending = (hi & 0x40000000u) != 0u;
    }
    return {};
}
s_ee_vu1_ir_program vu1_lift_program_ir(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t address, bool scalar_readiness, uint32_t register_pilots,
    s_ee_vu1_cfg_admission* admission)
{
    if (admission != nullptr)
    {
        *admission = {};
    }
    auto straight = vu1_lift_straight_line_ir(code, address, register_pilots);
    if (!straight.m_ir.empty() || (address & 7u) != 0u)
    {
        if (admission != nullptr)
        {
            admission->m_straight = !straight.m_ir.empty();
        }
        return straight;
    }
    // Discover direct control-flow with independent PC/NPC and E-delay
    // state. For indirect branches compile the known return continuations
    // and delay slots; an unknown target exits through the native guard.
    using t_visit = std::tuple<uint32_t, uint32_t, bool>;
    std::set<t_visit> visited;
    std::vector<t_visit> queue;
    std::bitset<2048> reached;
    std::array<uint32_t, 2048> direct_successors, alternate_successors;
    direct_successors.fill(k_unknown_pc);
    alternate_successors.fill(k_unknown_pc);
    std::bitset<2048> incomplete_successors;
    // Incoming state facts are independent of outgoing-edge discovery:
    // an E-delay pair still consumes NPC and publishes the final TPC.
    std::array<uint32_t, 2048> incoming_npcs;
    incoming_npcs.fill(k_unknown_pc);
    std::bitset<2048> incoming_seen, incoming_npc_ambiguous;
    std::bitset<2048> ending_seen, nonending_seen;
    std::bitset<2048> indirect_pairs, link_continuations, mac_producers, mac_observers;
    bool has_indirect = false;
    const uint32_t start = address & 0x3ff8u;
    const auto enqueue = [&](uint32_t pc, uint32_t npc, bool ending)
    {
        if (pc != k_unknown_pc && visited.emplace(pc, npc, ending).second)
        {
            queue.emplace_back(pc, npc, ending);
        }
    };
    enqueue(start, (start + 8u) & 0x3fffu, false);
    bool has_end = false;
    bool has_branch = false;
    bool has_flags = false;
    bool has_q = false;
    bool has_kick = false;
    bool has_p = false;
    uint32_t branch_vi_mask = 0u;
    uint32_t flag_history_mask = 0u;
    for (size_t index = 0u; index < queue.size(); ++index)
    {
        // Avoid pathological branch-in-delay graphs at lift time.
        if (queue.size() > 16384u)
        {
            if (admission != nullptr)
            {
                admission->m_graph_bounded = false;
            }
            return {};
        }
        const auto [pc, npc, ending] = queue[index];
        const auto pair_index = pc >> 3u;
        reached.set(pair_index);
        if (!incoming_seen.test(pair_index))
        {
            incoming_seen.set(pair_index);
            incoming_npcs[pair_index] = npc;
        }
        else if (incoming_npcs[pair_index] != npc)
        {
            incoming_npc_ambiguous.set(pair_index);
        }
        if (ending)
        {
            ending_seen.set(pair_index);
        }
        else
        {
            nonending_seen.set(pair_index);
        }
        const uint32_t lo = read_word(code.data() + pc);
        const uint32_t hi = read_word(code.data() + pc + 4u);
        const bool branch = is_branch(lo, hi);
        has_branch |= branch;
        // Include every emitted conditional branch, even an E-delay
        // pair. Indirect transfers can only target emitted switch cases.
        if (branch)
        {
            const uint32_t major = lo >> 25u;
            has_indirect |= major == 0x24u || major == 0x25u;
            if (major == 0x24u || major == 0x25u)
            {
                indirect_pairs.set(pair_index);
            }
            if (major == 0x28u || major == 0x29u ||
                (major >= 0x2cu && major <= 0x2fu))
            {
                branch_vi_mask |= 1u << ((lo >> 11u) & 15u);
                if (major == 0x28u || major == 0x29u)
                {
                    branch_vi_mask |= 1u << ((lo >> 16u) & 15u);
                }
            }
        }
        has_flags |= is_flag_pair(lo, hi);
        flag_history_mask |= flag_history_reads(lo, hi);
        if ((register_pilots & 256u) != 0u)
        {
            mac_producers.set(pair_index, upper_writes_mac(hi));
            mac_observers.set(pair_index, (flag_history_reads(lo, hi) & k_mac_history) != 0u ||
                ((hi & 0x80000000u) == 0u && (lo >> 25u) == 0x15u) || is_kick_pair(lo, hi));
        }
        has_q |= is_q_pair(lo, hi);
        has_kick |= is_kick_pair(lo, hi);
        has_p |= is_p_pair(lo, hi);
        if (ending)
        {
            has_end = true;
            continue;
        }
        // The next executed PC is the incoming delayed NPC, not the
        // branch target produced by this pair. Only nonterminating states
        // contribute outgoing edges. Unknown NPCs cannot prove an edge.
        if (npc == k_unknown_pc)
        {
            incomplete_successors.set(pair_index);
        }
        else if (npc != direct_successors[pair_index] &&
                 npc != alternate_successors[pair_index])
        {
            auto& direct = direct_successors[pair_index];
            auto& alternate = alternate_successors[pair_index];
            if (direct == k_unknown_pc)
            {
                direct = npc;
            }
            else if (alternate == k_unknown_pc)
            {
                alternate = npc;
            }
            else
            {
                // Bound code growth. Retain two fast targets but never
                // assume they exhaust a larger successor set.
                incomplete_successors.set(pair_index);
                if (npc == ((pc + 8u) & 0x3fffu))
                {
                    alternate = npc;
                }
            }
            // Favor fallthrough as the first comparison.
            if (alternate == ((pc + 8u) & 0x3fffu))
            {
                std::swap(direct, alternate);
            }
        }
        const bool next_end = (hi & 0x40000000u) != 0u;
        const uint32_t sequential = npc == k_unknown_pc ?
            k_unknown_pc : (npc + 8u) & 0x3fffu;
        if (!branch)
        {
            enqueue(npc, sequential, next_end);
            continue;
        }
        const uint32_t major = lo >> 25u;
        if (major == 0x21u || major == 0x25u)
        {
            // Link continuation is a possible indirect return target.
            link_continuations.set(((pc + 16u) & 0x3fffu) >> 3u);
            enqueue((pc + 16u) & 0x3fffu, (pc + 24u) & 0x3fffu, false);
        }
        if (major == 0x24u || major == 0x25u)
        {
            enqueue(npc, k_unknown_pc, next_end);
            continue;
        }
        enqueue(npc, relative_target(pc, lo), next_end);
        if (major != 0x20u && major != 0x21u)
        {
            enqueue(npc, sequential, next_end);
        }
    }
    if (admission != nullptr)
    {
        admission->m_reached = reached;
        admission->m_indirect = indirect_pairs;
        admission->m_incomplete = incomplete_successors;
        admission->m_ambiguous_npc = incoming_npc_ambiguous;
        admission->m_ambiguous_end = ending_seen & nonending_seen;
        admission->m_link_continuations = link_continuations;
        admission->m_has_q = has_q;
        admission->m_has_p = has_p;
    }
    if ((!has_branch && !has_flags && !has_q && !has_kick && !has_p) || !has_end)
    {
        return {};
    }
    // Join predecessor bounds by max over all discovered PC/NPC/E
    // states. Unknown edges disable the entire specialization. Seed
    // every reached node, including conservative link continuations.
    const bool analyze_scalar = scalar_readiness && !has_indirect &&
        incomplete_successors.none() && (has_q || has_p);
    std::array<s_scalar_readiness, 2048> pending{};
    if (analyze_scalar)
    {
        std::vector<uint32_t> work;
        std::bitset<2048> queued = reached;
        for (uint32_t index = 0u; index < reached.size(); ++index)
        {
            if (reached.test(index))
            {
                work.push_back(index);
            }
        }
        while (!work.empty())
        {
            const uint32_t index = work.back();
            work.pop_back();
            queued.reset(index);
            const auto next = scalar_successor(pending[index],
                read_word(code.data() + index * 8u),
                read_word(code.data() + index * 8u + 4u));
            for (uint32_t pc : {direct_successors[index], alternate_successors[index]})
            {
                if (pc == k_unknown_pc || !reached.test(pc >> 3u))
                {
                    continue;
                }
                const uint32_t successor = pc >> 3u;
                auto& joined = pending[successor];
                if (next.m_q > joined.m_q || next.m_p > joined.m_p)
                {
                    joined.m_q = std::max(joined.m_q, next.m_q);
                    joined.m_p = std::max(joined.m_p, next.m_p);
                    if (!queued.test(successor))
                    {
                        queued.set(successor);
                        work.push_back(successor);
                    }
                }
            }
        }
    }
    // A complete direct-flow graph is required. Joining PC/NPC/E
    // states at the PC only over-approximates readiness, never removes
    // a possible predecessor. Unknown indirect edges keep the scoreboard.
    const bool complete_graph = !has_indirect && incomplete_successors.none();
    const bool plan_ready = (register_pilots & 140u) != 0u && complete_graph;
    std::vector<s_vu1_ready_plan> ready_plans(reached.size());
    std::bitset<144> runtime_ready;
    bool ready_complete = plan_ready;
    if (plan_ready && (register_pilots & 128u) != 0u)
    {
        constexpr size_t k_per_pair_cap = 32u, k_total_cap = 8192u;
        std::vector<std::vector<t_vu1_ready_state>> states(reached.size());
        std::vector<std::pair<uint32_t, size_t>> work;
        size_t total = 0u;
        const auto add = [&](uint32_t index, const t_vu1_ready_state& state)
        {
            auto& row = states[index];
            if (std::find(row.begin(), row.end(), state) != row.end())
            {
                return true;
            }
            if (row.size() >= k_per_pair_cap || total >= k_total_cap)
            {
                return false;
            }
            work.emplace_back(index, row.size());
            row.push_back(state);
            ++total;
            return true;
        };
        add(start >> 3u, {});
        while (!work.empty() && ready_complete)
        {
            const auto [index, state_index] = work.back();
            work.pop_back();
            // Copy before any successor insertion can reallocate a vector.
            const auto state = states[index][state_index];
            const auto use = s_ee_vu1_dependency::decode(
                read_word(code.data() + index * 8u), read_word(code.data() + index * 8u + 4u));
            for (uint32_t wait = 0u; wait <= (has_q || has_p ? 4u : 0u); ++wait)
            {
                const auto next = vu1_concrete_ready_successor(state, use, wait);
                for (const auto pc : {direct_successors[index], alternate_successors[index]})
                {
                    if (pc != k_unknown_pc && reached.test(pc >> 3u) && !add(pc >> 3u, next))
                    {
                        ready_complete = false;
                    }
                }
            }
        }
        if (admission != nullptr)
        {
            admission->m_states = static_cast<uint32_t>(total);
            admission->m_state_cap = !ready_complete;
        }
        for (uint32_t index = 0u; ready_complete && index < reached.size(); ++index)
        {
            if (!reached.test(index))
            {
                continue;
            }
            if (states[index].empty())
            {
                ready_complete = false;
                break;
            }
            const auto use = s_ee_vu1_dependency::decode(
                read_word(code.data() + index * 8u), read_word(code.data() + index * 8u + 4u));
            ready_plans[index] = vu1_make_state_ready_plan(states[index], use,
                (register_pilots & 4u) != 0u);
            runtime_ready |= ready_plans[index].m_checks;
        }
    }
    else if (plan_ready)
    {
        std::vector<s_vu1_ready_interval> states(reached.size());
        states[start >> 3u].m_reached = true;
        std::vector<uint32_t> work{start >> 3u};
        std::bitset<2048> queued;
        queued.set(start >> 3u);
        while (!work.empty())
        {
            const auto index = work.back();
            work.pop_back();
            queued.reset(index);
            const auto use = s_ee_vu1_dependency::decode(
                read_word(code.data() + index * 8u), read_word(code.data() + index * 8u + 4u));
            const auto next = vu1_ready_successor(states[index], use, has_q || has_p);
            for (uint32_t pc : {direct_successors[index], alternate_successors[index]})
            {
                if (pc == k_unknown_pc || !reached.test(pc >> 3u))
                {
                    continue;
                }
                const auto successor = pc >> 3u;
                if (vu1_join_ready(states[successor], next) && !queued.test(successor))
                {
                    queued.set(successor);
                    work.push_back(successor);
                }
            }
        }
        for (uint32_t index = 0u; index < reached.size(); ++index)
        {
            if (!reached.test(index))
            {
                continue;
            }
            if (!states[index].m_reached)
            {
                ready_complete = false;
                break;
            }
            const auto use = s_ee_vu1_dependency::decode(
                read_word(code.data() + index * 8u), read_word(code.data() + index * 8u + 4u));
            ready_plans[index] = vu1_make_ready_plan(states[index], use,
                (register_pilots & 4u) != 0u, (register_pilots & 8u) != 0u);
            runtime_ready |= ready_plans[index].m_checks;
        }
    }
    std::bitset<2048> dead_mac;
    if ((register_pilots & 256u) != 0u && (register_pilots & 16u) == 0u && complete_graph)
    {
        dead_mac = vu1_dead_mac_plan(reached, ending_seen, mac_producers, mac_observers,
            direct_successors, alternate_successors, (flag_history_mask & k_mac_history) != 0u);
    }
    if (admission != nullptr)
    {
        admission->m_ready_admitted = ready_complete;
        admission->m_dead_mac = dead_mac;
        if (ready_complete)
        {
            admission->m_fixed_stalls = static_cast<uint32_t>(std::count_if(
                ready_plans.begin(), ready_plans.end(),
                [](const s_vu1_ready_plan& plan) { return plan.m_fixed_issue != 0u; }));
        }
    }
    // The first pilot is isolated from all other register pilots and
    // scalar pipelines. A failed graph proof leaves ordinary IR intact.
    const bool want_region = register_pilots == k_vu1_region_ssa_pilot &&
        !scalar_readiness && !has_q && !has_p;
    s_vu1_region_plan region_plan;
    t_vu1_region_bits region_barriers, region_interiors;
    if (admission != nullptr || want_region)
    {
        auto barriers = incoming_npc_ambiguous |
            (ending_seen & nonending_seen) | link_continuations;
        for (uint32_t i = 0u; i < reached.size(); ++i)
        {
            if (!reached.test(i))
            {
                continue;
            }
            const uint32_t lo = read_word(code.data() + i * 8u);
            const uint32_t hi = read_word(code.data() + i * 8u + 4u);
            if (region_pair_barrier(lo, hi))
            {
                barriers.set(i);
            }
            // The actual incoming NPC of a branch is its delay pair.
            // Mark every discovered outgoing edge, not a guessed PC+8.
            if (is_branch(lo, hi) || (hi & 0x40000000u) != 0u)
            {
                for (const uint32_t successor :
                    {direct_successors[i], alternate_successors[i]})
                {
                    if (successor < c_ee_vu1::k_memory_size)
                    {
                        barriers.set(successor >> 3u);
                    }
                }
            }
        }
        const auto terminal = ending_seen & ~nonending_seen;
        region_barriers = barriers | terminal;
        // Link continuations can introduce conservative extra roots;
        // refuse all link-bearing graphs in the initial experiment.
        region_plan = vu1_make_region_plan(start, reached,
            terminal, barriers, direct_successors, alternate_successors,
            complete_graph && link_continuations.none());
    }
    std::vector<uint32_t> region_order;
    if (want_region && region_plan.m_valid)
    {
        for (uint32_t i = 0u; i < reached.size(); ++i)
        {
            region_interiors.set(i,
                region_plan.m_previous[i] != k_vu1_region_unknown);
        }
        if (region_interiors.any())
        {
            t_vu1_region_bits emitted;
            for (uint32_t head = 0u; head < reached.size(); ++head)
            {
                if (!reached.test(head) || region_interiors.test(head))
                {
                    continue;
                }
                uint32_t i = head;
                for (;;)
                {
                    if (emitted.test(i))
                    {
                        break;
                    }
                    emitted.set(i);
                    region_order.push_back(i);
                    const auto target = direct_successors[i];
                    if (target >= c_ee_vu1::k_memory_size ||
                        region_plan.m_previous[target >> 3u] != i * 8u)
                    {
                        break;
                    }
                    i = target >> 3u;
                }
            }
            // A defensive consistency check before changing any IR.
            if (emitted != reached || region_order.size() != reached.count())
            {
                region_interiors.reset();
                region_order.clear();
            }
        }
    }
    c_straight_line_emitter emitter(register_pilots);
    if (ready_complete)
    {
        emitter.set_ready_plan(runtime_ready);
    }
    else
    {
        // Do not consume partially computed fixed stalls on fallback.
        ready_plans.assign(reached.size(), {});
    }
    // VI0 is constant, and JR/JALR consume live VI values.
    emitter.begin_dynamic(start, reached, has_flags, has_q, has_p,
        branch_vi_mask & ~1u, flag_history_mask, analyze_scalar, region_interiors);
    const auto emission_count = region_order.empty() ? reached.size() : region_order.size();
    for (size_t ordinal = 0u; ordinal < emission_count; ++ordinal)
    {
        const auto index = region_order.empty() ? static_cast<uint32_t>(ordinal) : region_order[ordinal];
        if (!reached.test(index))
        {
            continue;
        }
        const uint32_t pc = index * 8u;
        const auto direct = direct_successors[index];
        const auto alternate = alternate_successors[index];
        const bool emitted = direct != k_unknown_pc && reached.test(direct >> 3u);
        const bool alternate_emitted = alternate != k_unknown_pc &&
            reached.test(alternate >> 3u);
        // With no indirect branch the discovery graph conservatively
        // enumerates every incoming PC/NPC/E state from the entry.
        const bool proven = emitted && !has_indirect && !incomplete_successors.test(index) &&
            (alternate == k_unknown_pc || alternate_emitted);
        // Indirect transfers may enter any emitted pair with a different
        // delayed state. Do not infer constants for such programs.
        const auto incoming_npc = !has_indirect && !incoming_npc_ambiguous.test(index) ?
            incoming_npcs[index] : k_unknown_pc;
        const bool ending_known = !has_indirect &&
            ending_seen.test(index) != nonending_seen.test(index);
        if (!emitter.emit_dynamic_pair(pc, read_word(code.data() + pc),
                read_word(code.data() + pc + 4u), emitted ? direct : k_unknown_pc,
                alternate_emitted ? alternate : k_unknown_pc, proven,
                incoming_npc, ending_known, ending_seen.test(index),
                !analyze_scalar || pending[index].m_q != 0u,
                !analyze_scalar || pending[index].m_p != 0u, ready_plans[index],
                dead_mac.test(index), region_interiors.test(index)))
        {
            return {};
        }
    }
    if (admission != nullptr)
    {
        admission->m_region_barriers = region_barriers;
        admission->m_region_plan = region_plan;
        admission->m_region_forwarded = region_interiors;
    }
    // The full image remains in library metadata, but the loader only
    // needs to compare instruction bytes for emitted switch cases.
    return {emitter.finish_dynamic(), 0u, 0u, 0u, emitter.writes_data(), reached};
}

std::string vu1_aot_module_ir(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t address, bool windows_exports, bool scalar_readiness, uint32_t register_pilots,
    s_ee_vu1_cfg_admission* admission)
{
    auto program = vu1_lift_program_ir(code, address, scalar_readiness, register_pilots, admission);
    if (program.m_ir.empty())
    {
        return {};
    }
    const uint32_t start = address & 0x3ff8u;
    const std::string linkage = windows_exports ? "dso_local dllexport " : "dso_local ";
    if (windows_exports)
    {
        const auto at = program.m_ir.find("define dso_local i32 @ee_vu1_program");
        program.m_ir.replace(at, sizeof("define dso_local ") - 1u,
            "define " + linkage);
        // COFF codegen references the MSVC floating-point marker when
        // DIV/SQRT/RSQRT lower to host FP. These DLLs intentionally have
        // no CRT or entry point; supply the marker locally in each DLL.
        program.m_ir += "\n@_fltused = dso_local global i32 9875, align 4\n";
    }
    program.m_ir += "\n@vu1_metadata = private constant [5 x i32] [i32 " +
        std::to_string(k_vu1_aot_abi) + ", i32 " + std::to_string(start) +
        ", i32 " + std::to_string(program.m_steps) + ", i32 " +
        std::to_string(program.m_cycles) + ", i32 " +
        std::to_string(program.m_next_pc) + "]\n";
    const uint32_t size = program.m_steps == 0u ?
        c_ee_vu1::k_memory_size : program.m_steps * 8u;
    program.m_ir += "@vu1_code = private constant [" +
        std::to_string(size) + " x i8] c\"";
    constexpr char hex[] = "0123456789abcdef";
    for (uint32_t i = 0u; i < size; ++i)
    {
        const uint8_t byte = code[(start + i) & 0x3fffu];
        program.m_ir += '\\';
        program.m_ir += hex[byte >> 4u];
        program.m_ir += hex[byte & 15u];
    }
    program.m_ir += "\"\n";
    program.m_ir += "define " + linkage +
        "ptr @ee_vu1_aot_info() { ret ptr @vu1_metadata }\n";
    program.m_ir += "define " + linkage +
        "ptr @ee_vu1_aot_code() { ret ptr @vu1_code }\n";
    return program.m_ir;
}
} // namespace ee
