#include "module_builder.h"
#include "module_builder_detail.h"
#include "../architecture/ee_scalar_constant.h"
#include "ee_opcode.h"
#include "ee_pcsx2_timing.h"
#include "ee_vu0_macro_ir.h"
#include "ee_native_add_ir.h"
#include "ee_runtime.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>

namespace llvm
{
using module_builder_detail::u32hex;

std::pair<std::string, std::string> module_builder::emit_divrem32(
    const std::string& lhs, const std::string& rhs, bool is_unsigned)
{
    const std::string zero = newtemp();
    m_out += "  " + zero + " = icmp eq i32 " + rhs + ", 0\n";
    std::string exceptional = zero;
    std::string fallback = "-1";
    if (!is_unsigned)
    {
        const std::string is_min = newtemp();
        const std::string is_neg_one = newtemp();
        const std::string overflow = newtemp();
        exceptional = newtemp();
        m_out += "  " + is_min + " = icmp eq i32 " + lhs + ", -2147483648\n";
        m_out += "  " + is_neg_one + " = icmp eq i32 " + rhs + ", -1\n";
        m_out += "  " + overflow + " = and i1 " + is_min + ", " + is_neg_one + "\n";
        m_out += "  " + exceptional + " = or i1 " + zero + ", " + overflow + "\n";
        const std::string negative = newtemp();
        fallback = newtemp();
        m_out += "  " + negative + " = icmp slt i32 " + lhs + ", 0\n";
        m_out += "  " + fallback + " = select i1 " + negative + ", i32 1, i32 -1\n";
    }

    // INT_MIN / 1 already yields the required wrapped quotient and
    // zero remainder for guest INT_MIN / -1. No numerator repair or
    // post-division overflow selection is needed. Division by zero
    // still selects the guest's deterministic quotient/remainder.
    const std::string safe_rhs = newtemp();
    const std::string raw_q = newtemp();
    const std::string raw_r = newtemp();
    const std::string quotient = newtemp();
    const std::string remainder = newtemp();
    m_out += "  " + safe_rhs + " = select i1 " + exceptional + ", i32 1, i32 " + rhs + "\n";
    m_out += "  " + raw_q + " = " + (is_unsigned ? "udiv" : "sdiv") + " i32 " + lhs + ", " + safe_rhs + "\n";
    m_out += "  " + raw_r + " = " + (is_unsigned ? "urem" : "srem") + " i32 " + lhs + ", " + safe_rhs + "\n";
    m_out += "  " + quotient + " = select i1 " + zero + ", i32 " + fallback + ", i32 " + raw_q + "\n";
    m_out += "  " + remainder + " = select i1 " + zero + ", i32 " + lhs + ", i32 " + raw_r + "\n";
    return {quotient, remainder};
}

std::string module_builder::emit_vu0_transfer_sync(const ee::s_ee_instruction& ins,
    uint32_t sync_mode, const std::string& prefix, const std::string& suffix)
{
    const std::string fields = prefix + "fields_" + suffix;
    const std::string sync = prefix + "sync_" + suffix;
    const std::string fail = prefix + "fail_" + suffix;
    const std::string commit = prefix + "commit_" + suffix;
    const auto gep = [&](const std::string& base, size_t offset)
    {
        const std::string ptr = newtemp();
        m_out += "  " + ptr + " = getelementptr i8, ptr " + base + ", i64 " +
                 std::to_string(offset) + "\n";
        return ptr;
    };
    const auto load = [&](const char* type, const std::string& ptr)
    {
        const std::string value = newtemp();
        m_out += "  " + value + " = load " + type + ", ptr " + ptr + "\n";
        return value;
    };
    const std::string missing_rt = newtemp();
    m_out += "  " + missing_rt + " = icmp eq ptr %rt, null\n";
    m_out += "  br i1 " + missing_rt + ", label %" + fail + ", label %" + fields + "\n";
    m_out += fields + ":\n";
    const std::string state_ptr = gep("%rt", offsetof(ee::s_ee_runtime, m_vu0_state));
    const std::string callback_ptr = gep("%rt", offsetof(ee::s_ee_runtime, m_vu0_sync));
    const std::string state = load("ptr", state_ptr);
    const std::string callback = load("ptr", callback_ptr);
    const std::string no_state = newtemp();
    const std::string no_callback = newtemp();
    const std::string missing = newtemp();
    m_out += "  " + no_state + " = icmp eq ptr " + state + ", null\n";
    m_out += "  " + no_callback + " = icmp eq ptr " + callback + ", null\n";
    m_out += "  " + missing + " = or i1 " + no_state + ", " + no_callback + "\n";
    m_out += "  br i1 " + missing + ", label %" + fail + ", label %" + sync + "\n";
    m_out += sync + ":\n";
    const std::string user_ptr = gep("%rt", offsetof(ee::s_ee_runtime, m_vu0_user));
    const std::string user = load("ptr", user_ptr);
    const std::string result = newtemp();
    const std::string ok = newtemp();
    m_out += "  " + result + " = call i32 " + callback + "(ptr " + user +
             ", ptr %cpu, ptr " + state + ", i32 " + std::to_string(sync_mode) +
             ", i32 " + std::to_string(ins.pc) + ")\n";
    m_out += "  " + ok + " = icmp eq i32 " + result + ", 0\n";
    m_out += "  br i1 " + ok + ", label %" + commit + ", label %" + fail + "\n";
    m_out += fail + ":\n";
    const std::string pc_ptr = state_field(6);
    const std::string exit_ptr = state_field(7);
    m_out += "  store i32 " + std::to_string(ins.pc) + ", ptr " + pc_ptr + "\n";
    m_out += "  store i32 4, ptr " + exit_ptr + "\n";
    m_out += "  ret i32 4\n";
    m_out += commit + ":\n";
    return state_ptr;
}

void module_builder::emit_vu0_indexed_memory(const ee::s_ee_instruction& ins,
    uint32_t secondary)
{
    const uint32_t word = ins.opcode_word;
    const bool read = (secondary & 1u) == 0u;
    const bool predecrement = (secondary & 2u) != 0u;
    const uint32_t fs = (word >> 11u) & 31u;
    const uint32_t ft = (word >> 16u) & 31u;
    const uint32_t base = read ? fs : ft;
    const uint32_t vector = read ? ft : fs;
    const uint32_t mask = (word >> 21u) & 15u;

    // Invalid control-register bases are left to the original helper,
    // which rejects them before invoking synchronization.
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string state_ptr = emit_vu0_transfer_sync(ins, 1u,
        "vu0_indexed_", suffix);
    const bool access_memory = mask != 0u && (!read || vector != 0u);
    // Empty masks and writes to VF0 still synchronize and update VI.
    if (!access_memory && base == 0u)
    {
        return;
    }

    const auto gep = [&](const std::string& pointer, size_t offset)
    {
        const std::string result = newtemp();
        m_out += "  " + result + " = getelementptr i8, ptr " + pointer +
                 ", i64 " + std::to_string(offset) + "\n";
        return result;
    };
    const auto unary = [&](const std::string& operation, const std::string& operand)
    {
        const std::string result = newtemp();
        m_out += "  " + result + " = " + operation + operand + "\n";
        return result;
    };
    // The runtime helper reads the descriptor after the callback. Do not
    // use the pre-sync state or pre-sync VI/VF data.
    const std::string active = unary("load ptr, ptr ", state_ptr);
    const std::string absent = unary("icmp eq ptr ", active + ", null");
    const std::string fail = "vu0_indexed_post_fail_" + suffix;
    const std::string commit = "vu0_indexed_memory_" + suffix;
    const std::string done = "vu0_indexed_done_" + suffix;
    // The original empty-mask helper also tolerates a removed state:
    // read_vi(null) returns zero and write_vi(null) discards the update.
    // A nonempty memory operation instead fails closed if the callback
    // removes the backing state.
    m_out += "  br i1 " + absent + ", label %" + (mask == 0u ? done : fail) +
             ", label %" + commit + "\n";
    if (mask != 0u)
    {
        m_out += fail + ":\n";
        const std::string pc_ptr = state_field(6);
        const std::string exit_ptr = state_field(7);
        m_out += "  store i32 " + std::to_string(ins.pc) + ", ptr " + pc_ptr + "\n";
        m_out += "  store i32 4, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 4\n";
    }
    m_out += commit + ":\n";

    std::string vi = "0";
    std::string vi_ptr;
    if (base != 0u)
    {
        vi_ptr = gep(active, offsetof(ee::s_ee_vu0_state, m_vi) +
                             base * sizeof(uint32_t));
        const std::string raw = unary("load i32, ptr ", vi_ptr);
        vi = unary("trunc i32 ", raw + " to i16");
        if (predecrement)
        {
            vi = unary("sub i16 ", vi + ", 1");
        }
    }
    if (access_memory)
    {
        std::string memory = gep(active, offsetof(ee::s_ee_vu0_state, m_data_memory));
        if (base != 0u)
        {
            // 256 quadwords in 4 KiB, regardless of the full 16-bit VI.
            const std::string index = unary("trunc i16 ", vi + " to i8");
            const std::string widened = unary("zext i8 ", index + " to i64");
            const std::string offset = unary("shl i64 ", widened + ", 4");
            memory = unary("getelementptr i8, ptr ", memory + ", i64 " + offset);
        }
        const size_t vf_offset = offsetof(ee::s_ee_cpu_state, m_vu0) +
                                 vector * sizeof(ee::s_ee_u128);
        // No access to disabled lanes. Use a single packed move for the
        // full mask and pair adjacent selected lanes in partial masks.
        for (uint32_t lane = 0u; lane < 4u;)
        {
            if ((mask & (8u >> lane)) == 0u)
            {
                ++lane;
                continue;
            }
            const uint32_t lanes = mask == 15u ? 4u :
                (lane < 3u && (mask & (8u >> (lane + 1u))) != 0u ? 2u : 1u);
            const std::string type = lanes == 4u ? "<2 x i64>" :
                (lanes == 2u ? "i64" : "i32");
            const std::string mem_ptr = lane == 0u ? memory : gep(memory, lane * 4u);
            std::string vf_ptr;
            if (vector != 0u)
            {
                vf_ptr = gep("%cpu", vf_offset + lane * 4u);
            }
            std::string value;
            if (read)
            {
                value = newtemp();
                m_out += "  " + value + " = load " + type + ", ptr " + mem_ptr + ", align 1\n";
                m_out += "  store " + type + " " + value + ", ptr " + vf_ptr + ", align 4\n";
            }
            else
            {
                if (vector == 0u)
                {
                    value = lanes == 4u ? "<i64 0, i64 4575657221408423936>" :
                        (lanes == 2u ? (lane == 2u ? "4575657221408423936" : "0") :
                         (lane == 3u ? "1065353216" : "0"));
                }
                else
                {
                    value = newtemp();
                    m_out += "  " + value + " = load " + type + ", ptr " + vf_ptr + ", align 4\n";
                }
                m_out += "  store " + type + " " + value + ", ptr " + mem_ptr + ", align 1\n";
            }
            lane += lanes;
        }
    }
    if (base != 0u)
    {
        const std::string next = predecrement ? vi : unary("add i16 ", vi + ", 1");
        const std::string extended = unary("zext i16 ", next + " to i32");
        m_out += "  store i32 " + extended + ", ptr " + vi_ptr + "\n";
    }
    if (mask == 0u)
    {
        m_out += "  br label %" + done + "\n";
        m_out += done + ":\n";
    }
}

void module_builder::emit_vu0_register_transfer(const ee::s_ee_instruction& ins,
    uint32_t sync_mode)
{
    // Decoded register indices and mode are constants. Retain the original
    // synchronization boundary, but eliminate the generic transfer dispatch.
    const uint32_t gpr = ins.rt;
    const uint32_t index = ins.rd;
    const bool quad = ins.rs == 1u || ins.rs == 5u;
    const bool read = ins.rs == 1u || ins.rs == 2u;
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string commit = "vu0_transfer_commit_" + suffix;
    const std::string done = "vu0_transfer_done_" + suffix;

    const auto gep = [&](const std::string& base, size_t offset)
    {
        const std::string ptr = newtemp();
        m_out += "  " + ptr + " = getelementptr i8, ptr " + base + ", i64 " +
                 std::to_string(offset) + "\n";
        return ptr;
    };
    const auto load = [&](const char* type, const std::string& ptr)
    {
        const std::string value = newtemp();
        m_out += "  " + value + " = load " + type + ", ptr " + ptr + "\n";
        return value;
    };
    const auto mask = [&](const std::string& value, uint32_t bits)
    {
        if (bits == 0xffffffffu)
        {
            return value;
        }
        const std::string masked = newtemp();
        m_out += "  " + masked + " = and i32 " + value + ", " + std::to_string(bits) + "\n";
        return masked;
    };
    const std::string state_ptr = emit_vu0_transfer_sync(ins, sync_mode,
                                                         "vu0_transfer_", suffix);

    // The callback may modify either register bank or replace the VU
    // state pointer. All transfer loads occur after successful sync.
    if (quad)
    {
        const uint32_t dst = read ? gpr : index;
        const uint32_t src = read ? index : gpr;
        if (dst != 0u)
        {
            const size_t source_base = read ? offsetof(ee::s_ee_cpu_state, m_vu0)
                                            : offsetof(ee::s_ee_cpu_state, m_gpr);
            const size_t dest_base = read ? offsetof(ee::s_ee_cpu_state, m_gpr)
                                          : offsetof(ee::s_ee_cpu_state, m_vu0);
            std::string bits = read ? "<i64 0, i64 4575657221408423936>" : "zeroinitializer";
            if (src != 0u)
            {
                const std::string ptr = gep("%cpu", source_base + src * sizeof(ee::s_ee_u128));
                bits = newtemp();
                m_out += "  " + bits + " = load <2 x i64>, ptr " + ptr + ", align 8\n";
            }
            const std::string ptr = gep("%cpu", dest_base + dst * sizeof(ee::s_ee_u128));
            m_out += "  store <2 x i64> " + bits + ", ptr " + ptr + ", align 8\n";
        }
    }
    else if (read && gpr != 0u)
    {
        const std::string active = load("ptr", state_ptr);
        const std::string absent = newtemp();
        const std::string available = "vu0_transfer_read_" + suffix;
        const std::string merge = "vu0_transfer_read_join_" + suffix;
        m_out += "  " + absent + " = icmp eq ptr " + active + ", null\n";
        m_out += "  br i1 " + absent + ", label %" + merge + ", label %" + available + "\n";
        m_out += available + ":\n";
        size_t offset = offsetof(ee::s_ee_vu0_state, m_vi) + index * sizeof(uint32_t);
        uint32_t bits = 0xffffffffu;
        std::string value;
        switch (index)
        {
        case 0: case 23: case 25: value = "0"; break;
        case 19: value = "11824"; break;
        case 16: offset = offsetof(ee::s_ee_vu0_state, m_status_flags); bits = 0xfffu; break;
        case 17: offset = offsetof(ee::s_ee_vu0_state, m_mac_flags); bits = 0xffffu; break;
        case 18: offset = offsetof(ee::s_ee_vu0_state, m_clip_flags); bits = 0xffffffu; break;
        case 20: bits = 0x7fffffu; break;
        case 24: bits = 0xc0cu; break;
        case 26: offset = offsetof(ee::s_ee_vu0_state, m_tpc); bits = 0xffffu; break;
        case 27: bits = 0xffffu; break;
        case 28: offset = offsetof(ee::s_ee_vu0_state, m_fbrst); break;
        case 29: offset = offsetof(ee::s_ee_vu0_state, m_vpu_status); break;
        case 31: offset = offsetof(ee::s_ee_vu0_state, m_cmsar1); bits = 0xffffu; break;
        default:
            if (index < 16u)
            {
                bits = 0xffffu;
            }
            break;
        }
        if (value.empty())
        {
            value = mask(load("i32", gep(active, offset)), bits);
        }
        m_out += "  br label %" + merge + "\n";
        m_out += merge + ":\n";
        const std::string word = newtemp();
        m_out += "  " + word + " = phi i32 [ 0, %" + commit + " ], [ " + value +
                 ", %" + available + " ]\n";
        const std::string dest = gep("%cpu", offsetof(ee::s_ee_cpu_state, m_gpr) +
                                            gpr * sizeof(ee::s_ee_u128));
        if (index == 20u)
        {
            // R writes only the low word, preserving all other GPR bits.
            m_out += "  store i32 " + word + ", ptr " + dest + ", align 4\n";
        }
        else
        {
            const std::string extended = newtemp();
            m_out += "  " + extended + " = sext i32 " + word + " to i64\n";
            m_out += "  store i64 " + extended + ", ptr " + dest + ", align 8\n";
        }
    }
    else if (!read && index != 0u && index != 17u && index != 19u &&
             index != 23u && index != 25u && index != 26u && index != 29u)
    {
        // CTC2 FBRST/CMSAR1 and STATUS stay on the runtime helper path.
        const std::string active = load("ptr", state_ptr);
        const std::string absent = newtemp();
        const std::string write = "vu0_transfer_write_" + suffix;
        m_out += "  " + absent + " = icmp eq ptr " + active + ", null\n";
        m_out += "  br i1 " + absent + ", label %" + done + ", label %" + write + "\n";
        m_out += write + ":\n";
        std::string value = "0";
        if (gpr != 0u)
        {
            value = load("i32", gep("%cpu", offsetof(ee::s_ee_cpu_state, m_gpr) +
                                           gpr * sizeof(ee::s_ee_u128)));
        }
        if (index < 16u || index == 27u)
        {
            value = mask(value, 0xffffu);
        }
        else if (index == 18u)
        {
            value = mask(value, 0xffffffu);
        }
        else if (index == 24u)
        {
            value = mask(value, 0xc0cu);
        }
        else if (index == 20u)
        {
            value = mask(value, 0x7fffffu);
            const std::string implicit = newtemp();
            m_out += "  " + implicit + " = or i32 " + value + ", 1065353216\n";
            value = implicit;
        }
        const std::string dest = gep(active, offsetof(ee::s_ee_vu0_state, m_vi) +
                                             index * sizeof(uint32_t));
        m_out += "  store i32 " + value + ", ptr " + dest + "\n";
        if (index == 18u)
        {
            const std::string mirror = gep(active, offsetof(ee::s_ee_vu0_state, m_clip_flags));
            m_out += "  store i32 " + value + ", ptr " + mirror + "\n";
        }
    }
    m_out += "  br label %" + done + "\n";
    m_out += done + ":\n";
}

void module_builder::emit_guest_instruction_count(const ee::s_ee_instruction& ins)
{
    m_out += "  call void @ee_count_guest_instruction(ptr %rt, i32 " +
             std::to_string(ins.pc) + ", i32 " + std::to_string(ins.opcode_word);
    if (m_pcsx2_shadow)
    {
        m_out += ", ptr %cpu, i64 " + std::to_string(ee::pcsx2_opcode_weight(ins));
    }
    m_out += ")\n";
}

void module_builder::emit_insn(const ee::s_ee_instruction& ins,
                               bool is_last_in_block,
                               uint32_t fallthrough_pc,
                               bool in_delay_slot, bool count_instruction)
{
    using ee::e_ee_opcode;
    // Restore the previous instruction even when an opcode emits an early
    // return (or is a branch delay-slot instruction). LLVM register writes
    // outside emit_insn must never inherit a stale guest instruction PC.
    const ee::s_ee_instruction* saved_insn = m_current_guest_insn;
    m_current_guest_insn = &ins;
    struct s_insn_trace_restore
    {
        const ee::s_ee_instruction*& m_target;
        const ee::s_ee_instruction* m_saved;
        ~s_insn_trace_restore()
        {
            m_target = m_saved;
        }
    } restore{m_current_guest_insn, saved_insn};

    // Extend the existing write-through FP cache to direct MTC1/MFC1
    // transfers in the opt-in arm. MFC1 to V0 can invoke its separate
    // register observer; retain the original invalidation there.
    const bool direct_transfer = (m_execution_pilots & 1u) != 0u &&
        (ins.rs == 4u || (ins.rs == 0u && ins.rt != 2u));
    const bool cache_cop1 = ins.valid == ee::e_ee_valid::VALID &&
        ins.opcode == e_ee_opcode::OP_COP1 &&
        (ins.rs == 0x10u || ins.rs == 0x14u || direct_transfer) && !in_delay_slot;
    if (!cache_cop1)
    {
        clear_cop1_tracking();
    }
    m_cache_cop1 = cache_cop1;
    if (ins.valid != ee::e_ee_valid::VALID ||
        ins.opcode != e_ee_opcode::OP_MMI || in_delay_slot)
    {
        m_mmi_vectors.clear();
    }
    m_out += "  ; ";
    m_out += u32hex(ins.pc);
    m_out += ": ";
    m_out += ins.mnemonic;
    m_out += "\n";

    if (ins.valid != ee::e_ee_valid::VALID)
    {
        // Never silently skip or approximate an instruction we cannot lower
        // (PLAN.md guardrail). Record the guest pc + reason and leave the
        // function with EE_EXIT_UNSUPPORTED so the host can see exactly which
        // instruction was reached. Code after it in the block is unreachable.
        // Flush registers already computed in this block (they live in SSA
        // temps) so the host sees correct architectural state at the exit.
        {
            std::set<uint8_t> all;
            for (uint8_t r : m_dirty_lo) all.insert(r);
            store_dirty_regs(all);
        }
        char pcbuf[32];
        std::snprintf(pcbuf, sizeof(pcbuf), "%u", ins.pc);
        std::string ppc = state_field(6);   // m_pc
        m_out += "  store i32 " + std::string(pcbuf) + ", ptr " + ppc + "\n";
        std::string pex = state_field(7);   // m_exit_reason
        m_out += "  store i32 4, ptr " + pex + "\n";
        m_out += "  ret i32 4\n";
        m_out += "unsup_cont_" + std::string(pcbuf) + "_" + std::to_string(m_temp_counter++) + ":\n";
        return;
    }

    // Instructions that the code generator refuses remain uncounted.
    // The call is internal to each IR module, so it has no host ABI cost.
    if (count_instruction)
    {
        emit_guest_instruction_count(ins);
    }

    if (try_specialize_scalar(ins))
    {
        return;
    }

    if (fallthrough_pc == 0)
        fallthrough_pc = ins.pc + 8;

    // MIPS scalar loads/stores and VU0 quadword transfers raise
    // AdEL/AdES before any memory or destination-register side effect.
    // LQ/SQ are intentionally exempt: they mask address bits 0..3.
    // Commit prior SSA writes before taking the exception so EPC,
    // Cause.BD and BadVAddr observe precise guest architectural state.
    const auto guard_memory_alignment =
        [&](const std::string& address, uint32_t width, uint32_t excode)
    {
        if ((value_bits(address).m_zero & (width - 1u)) == (width - 1u))
        {
            // Preserve the existing publication boundary for memory callbacks.
            // A proven aligned address cannot enter the exception arm.
            std::set<uint8_t> dirty(m_dirty_lo.begin(), m_dirty_lo.end());
            store_dirty_regs(dirty);
            reset_tracking();
            return;
        }
        const std::string bits = newtemp();
        const std::string misaligned = newtemp();
        const std::string suffix = std::to_string(m_temp_counter++);
        const std::string fault = "memory_alignment_fault_" + suffix;
        const std::string aligned = "memory_alignment_ok_" + suffix;
        m_out += "  " + bits + " = and i32 " + address + ", " +
                 std::to_string(width - 1u) + "\n";
        m_out += "  " + misaligned + " = icmp ne i32 " + bits + ", 0\n";
        std::set<uint8_t> dirty(m_dirty_lo.begin(), m_dirty_lo.end());
        store_dirty_regs(dirty);
        reset_tracking();
        m_out += "  br i1 " + misaligned + ", label %" + fault +
                 ", label %" + aligned + "\n";
        m_out += fault + ":\n";
        m_out += "  call i32 @ee_raise_exception(ptr %cpu, ptr %rt, i32 " +
                 std::to_string(excode) + ", i32 " +
                 std::to_string(ins.pc) + ", i32 " +
                 std::to_string(in_delay_slot ? 1u : 0u) + ", i32 " +
                 address + ")\n";
        m_out += "  ret i32 1\n"; // EE_EXIT_EXCEPTION
        m_out += aligned + ":\n";
    };

    // Publish prior SSA state only on the terminal exception edge.
    // The normal path calls no architectural helper and keeps its cached
    // register values, including any packed upper halves. Never commit
    // the faulting arithmetic result before the check.
    const auto emit_checked_exception =
        [&](const std::string& condition, uint32_t excode)
    {
        const std::string suffix = std::to_string(m_temp_counter++);
        const std::string fault = "checked_fault_" + suffix;
        const std::string normal = "checked_continue_" + suffix;
        m_out += "  br i1 " + condition + ", label %" + fault +
                 ", label %" + normal + "\n";
        m_out += fault + ":\n";
        const std::set<uint8_t> dirty(m_dirty_lo.begin(), m_dirty_lo.end());
        store_dirty_regs(dirty);
        m_out += "  call i32 @ee_raise_exception(ptr %cpu, ptr %rt, i32 " +
                 std::to_string(excode) + ", i32 " + std::to_string(ins.pc) +
                 ", i32 " + std::to_string(in_delay_slot ? 1u : 0u) +
                 ", i32 0)\n";
        m_out += "  ret i32 1\n";
        m_out += normal + ":\n";
    };

    switch (ins.opcode)
    {
    case ee::e_ee_opcode::OP_ADDI:
    case ee::e_ee_opcode::OP_DADDI:
    {
        // Signed 32-bit ADDI and 64-bit DADDI overflow before the write.
        const bool word = ins.opcode == ee::e_ee_opcode::OP_ADDI;
        const std::string lhs = word
            ? trunc32_sext64(src_lo(ins.rs)) : src_lo(ins.rs);
        const std::string rhs = std::to_string(ins.immediate);
        const std::string overflow = newtemp();
        if (word)
        {
            const std::string wide = newtemp();
            m_out += "  " + wide + " = add i64 " + lhs + ", " + rhs + "\n";
            const std::string result = trunc32_sext64(wide);
            m_out += "  " + overflow + " = icmp ne i64 " +
                     result + ", " + wide + "\n";
            emit_checked_exception(overflow, 12u);
            set_gpr_lo64(ins.rt, result);
        }
        else
        {
            const std::string source_wide = newtemp();
            const std::string wide = newtemp();
            const std::string result = newtemp();
            const std::string result_wide = newtemp();
            m_out += "  " + source_wide + " = sext i64 " + lhs + " to i128\n";
            m_out += "  " + wide + " = add i128 " + source_wide + ", " + rhs + "\n";
            m_out += "  " + result + " = trunc i128 " + wide + " to i64\n";
            m_out += "  " + result_wide + " = sext i64 " + result + " to i128\n";
            m_out += "  " + overflow + " = icmp ne i128 " +
                     wide + ", " + result_wide + "\n";
            emit_checked_exception(overflow, 12u);
            set_gpr_lo64(ins.rt, result);
        }
        break;
    }
    case ee::e_ee_opcode::OP_ADDIU:
    {
        // 32-bit add, result sign-extended into low 64; upper 64 preserved.
        // PCSX2: UD[0] = (s64)(s32)(UL[0] + Imm)
        const auto bits = ee::scalar_constant::add_low_bits(register_bits(ins.rs),
            ee::scalar_constant::exact_bits(ee::scalar_constant::sign_extend<16>(ins.immediate)));
        const std::string source = src_lo(ins.rs);
        std::string d = newtemp();
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%d", ins.immediate);
        m_out += "  " + d + " = add i64 " + source + ", " + imm + "\n";
        record_bits(d, bits);
        set_gpr_lo32_sext(ins.rt, d);
        break;
    }
    case ee::e_ee_opcode::OP_DADDIU:
    {
        // Full 64-bit add; upper 64 preserved.
        const auto bits = ee::scalar_constant::add_low_bits(register_bits(ins.rs),
            ee::scalar_constant::exact_bits(ee::scalar_constant::sign_extend<16>(ins.immediate)));
        const std::string source = src_lo(ins.rs);
        std::string d = newtemp();
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%d", ins.immediate);
        m_out += "  " + d + " = add i64 " + source + ", " + imm + "\n";
        record_bits(d, bits);
        set_gpr_lo64(ins.rt, d);
        break;
    }
    case ee::e_ee_opcode::OP_ORI:
    {
        // Zero-extend 16-bit imm, OR into full 64; upper 64 preserved.
        const std::string source = src_lo(ins.rs);
        std::string d = newtemp();
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%u", ins.uimmediate);
        m_out += "  " + d + " = or i64 " + source + ", " + imm + "\n";
        set_gpr_lo64(ins.rt, d);
        break;
    }
    case ee::e_ee_opcode::OP_ANDI:
    {
        const std::string source = src_lo(ins.rs);
        std::string d = newtemp();
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%u", ins.uimmediate);
        m_out += "  " + d + " = and i64 " + source + ", " + imm + "\n";
        set_gpr_lo64(ins.rt, d);
        break;
    }
    case ee::e_ee_opcode::OP_XORI:
    {
        const std::string source = src_lo(ins.rs);
        std::string d = newtemp();
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%u", ins.uimmediate);
        m_out += "  " + d + " = xor i64 " + source + ", " + imm + "\n";
        set_gpr_lo64(ins.rt, d);
        break;
    }
    case ee::e_ee_opcode::OP_LUI:
    {
        // LUI writes a 32-bit constant << 16, sign-extended into low 64.
        set_gpr_lo64(ins.rt, std::to_string(
            *ee::scalar_constant::evaluate(ee::scalar_constant::e_op::lui, 0, ins.uimmediate)));
        break;
    }
    case ee::e_ee_opcode::OP_LB:
    case ee::e_ee_opcode::OP_LBU:
    case ee::e_ee_opcode::OP_LH:
    case ee::e_ee_opcode::OP_LHU:
    case ee::e_ee_opcode::OP_LW:
    case ee::e_ee_opcode::OP_LWU:
    case ee::e_ee_opcode::OP_LD:
    {
        // Integer loads: addr = trunc32(rs + sext16(imm)); result into low 64,
        // upper 64 preserved (except full 64-bit LD still only writes lo64).
        const std::string addr = emit_effective_address(ins);
        const uint32_t width =
            ins.opcode == ee::e_ee_opcode::OP_LH ||
            ins.opcode == ee::e_ee_opcode::OP_LHU ? 2u :
            ins.opcode == ee::e_ee_opcode::OP_LD ? 8u :
            ins.opcode == ee::e_ee_opcode::OP_LW ||
            ins.opcode == ee::e_ee_opcode::OP_LWU ? 4u : 1u;
        if (width != 1u)
        {
            guard_memory_alignment(addr, width, 4u); // AdEL
        }

        if (ins.opcode == ee::e_ee_opcode::OP_LB ||
            ins.opcode == ee::e_ee_opcode::OP_LBU) {
            const std::string b = emit_scalar_access(addr, 1u);
            std::string d = newtemp();
            if (ins.opcode == ee::e_ee_opcode::OP_LB)
                m_out += "  " + d + " = sext i8 " + b + " to i64\n";
            else
                m_out += "  " + d + " = zext i8 " + b + " to i64\n";
            record_bits(d, ins.opcode == ee::e_ee_opcode::OP_LBU
                ? ee::scalar_constant::unsigned_bits(8) : ee::scalar_constant::word_bits({}));
            set_gpr_lo64(ins.rt, d);
        } else if (ins.opcode == ee::e_ee_opcode::OP_LH ||
                   ins.opcode == ee::e_ee_opcode::OP_LHU) {
            const std::string h = emit_scalar_access(addr, 2u);
            std::string d = newtemp();
            if (ins.opcode == ee::e_ee_opcode::OP_LH)
                m_out += "  " + d + " = sext i16 " + h + " to i64\n";
            else
                m_out += "  " + d + " = zext i16 " + h + " to i64\n";
            record_bits(d, ins.opcode == ee::e_ee_opcode::OP_LHU
                ? ee::scalar_constant::unsigned_bits(16) : ee::scalar_constant::word_bits({}));
            set_gpr_lo64(ins.rt, d);
        } else if (ins.opcode == ee::e_ee_opcode::OP_LD) {
            const std::string d = emit_scalar_access(addr, 8u);
            set_gpr_lo64(ins.rt, d);
        } else {
            // LW / LWU
            const std::string w = emit_scalar_access(addr, 4u);
            std::string d = newtemp();
            if (ins.opcode == ee::e_ee_opcode::OP_LWU)
                m_out += "  " + d + " = zext i32 " + w + " to i64\n";
            else
                m_out += "  " + d + " = sext i32 " + w + " to i64\n";
            record_bits(d, ins.opcode == ee::e_ee_opcode::OP_LWU
                ? ee::scalar_constant::unsigned_bits(32) : ee::scalar_constant::word_bits({}));
            set_gpr_lo64(ins.rt, d);
        }
        break;
    }
    case ee::e_ee_opcode::OP_SB:
    case ee::e_ee_opcode::OP_SH:
    case ee::e_ee_opcode::OP_SW:
    case ee::e_ee_opcode::OP_SD:
    {
        const std::string addr = emit_effective_address(ins);
        const uint32_t width =
            ins.opcode == ee::e_ee_opcode::OP_SB ? 1u :
            ins.opcode == ee::e_ee_opcode::OP_SH ? 2u :
            ins.opcode == ee::e_ee_opcode::OP_SD ? 8u : 4u;
        if (width != 1u)
        {
            guard_memory_alignment(addr, width, 5u); // AdES
        }
        emit_guest_store_trace(ins, addr, addr, width, src_lo(ins.rt), 0u);
        if (ins.opcode == ee::e_ee_opcode::OP_SB) {
            std::string v = newtemp();
            m_out += "  " + v + " = trunc i64 " + src_lo(ins.rt) + " to i8\n";
            (void)emit_scalar_access(addr, 1u, v);
        } else if (ins.opcode == ee::e_ee_opcode::OP_SH) {
            std::string v = newtemp();
            m_out += "  " + v + " = trunc i64 " + src_lo(ins.rt) + " to i16\n";
            (void)emit_scalar_access(addr, 2u, v);
        } else if (ins.opcode == ee::e_ee_opcode::OP_SD) {
            (void)emit_scalar_access(addr, 8u, src_lo(ins.rt));
        } else {
            std::string v = newtemp();
            m_out += "  " + v + " = trunc i64 " + src_lo(ins.rt) + " to i32\n";
            (void)emit_scalar_access(addr, 4u, v);
        }
        break;
    }
    case ee::e_ee_opcode::OP_LQ:
    {
        // Load quadword into full 128-bit GPR (lo + hi).
        const std::string raw_addr = emit_effective_address(ins);
        std::string addr = newtemp();
        std::string vlo = newtemp();
        std::string vhi = newtemp();
        m_out += "  " + addr + " = and i32 " + raw_addr + ", -16\n";
        emit_quadword_read(addr, vlo, vhi);
        set_gpr_temp(ins.rt, vlo, vhi);
        break;
    }
    case ee::e_ee_opcode::OP_SQ:
    {
        // EE LQ/SQ mask the low four effective-address bits, unlike
        // LQC2/SQC2. Retain the original address in store diagnostics.
        const std::string raw_addr = emit_effective_address(ins);
        std::string addr = newtemp();
        m_out += "  " + addr + " = and i32 " + raw_addr + ", -16\n";
        const std::string lo = src_lo(ins.rt);
        const std::string hi = src_hi(ins.rt);
        emit_quadword_store(ins, raw_addr, addr, lo, hi);
        break;
    }
    case ee::e_ee_opcode::OP_LWL:
    case ee::e_ee_opcode::OP_LWR:
    case ee::e_ee_opcode::OP_LDL:
    case ee::e_ee_opcode::OP_LDR:
    {
        // Exact R5900 partial-load merge: the low GPR word/doubleword
        // retains the unaffected lanes. Upper GPR 64 bits are preserved.
        const char* name =
            ins.opcode == ee::e_ee_opcode::OP_LWL ? "lwl" :
            ins.opcode == ee::e_ee_opcode::OP_LWR ? "lwr" :
            ins.opcode == ee::e_ee_opcode::OP_LDL ? "ldl" : "ldr";
        const std::string addr = emit_effective_address(ins);
        const std::string old = src_lo(ins.rt);
        const bool word = ins.opcode == ee::e_ee_opcode::OP_LWL ||
                          ins.opcode == ee::e_ee_opcode::OP_LWR;
        const bool left = ins.opcode == ee::e_ee_opcode::OP_LWL ||
                          ins.opcode == ee::e_ee_opcode::OP_LDL;
        const std::string merged = emit_unaligned_access(ins, addr, old, word ? 4u : 8u,
                                                         left, false, name);
        set_gpr_lo64(ins.rt, merged);
        break;
    }
    case ee::e_ee_opcode::OP_SWL:
    case ee::e_ee_opcode::OP_SWR:
    case ee::e_ee_opcode::OP_SDL:
    case ee::e_ee_opcode::OP_SDR:
    {
        // Read-modify-write at the aligned containing word/doubleword.
        const char* name =
            ins.opcode == ee::e_ee_opcode::OP_SWL ? "swl" :
            ins.opcode == ee::e_ee_opcode::OP_SWR ? "swr" :
            ins.opcode == ee::e_ee_opcode::OP_SDL ? "sdl" : "sdr";
        const std::string addr = emit_effective_address(ins);
        const bool is_word =
            ins.opcode == ee::e_ee_opcode::OP_SWL ||
            ins.opcode == ee::e_ee_opcode::OP_SWR;
        const bool left = ins.opcode == ee::e_ee_opcode::OP_SWL ||
                          ins.opcode == ee::e_ee_opcode::OP_SDL;
        const std::string source = src_lo(ins.rt);
        emit_unaligned_access(ins, addr, source, is_word ? 4u : 8u, left, true, name);
        break;
    }
    case ee::e_ee_opcode::OP_LQC2:
    {
        // LQC2 transfers a full 128-bit vector register, not a scalar dword.
        const std::string addr = emit_effective_address(ins);
        std::string vlo = newtemp();
        std::string vhi = newtemp();
        guard_memory_alignment(addr, 16u, 4u); // EX_AdEL
        emit_quadword_read(addr, vlo, vhi);
        // VF00 is hardwired to (0,0,0,1). The access may still trap
        // or read mapped memory, but it may not mutate the VF0 slot.
        if (ins.rt != 0u)
        {
            m_out += "  store i64 " + vlo + ", ptr " + vu0_lo_ptr(ins.rt) + "\n";
            m_out += "  store i64 " + vhi + ", ptr " + vu0_hi_ptr(ins.rt) + "\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_SQC2:
    {
        const std::string addr = emit_effective_address(ins);
        std::string vlo = newtemp();
        std::string vhi = newtemp();
        guard_memory_alignment(addr, 16u, 5u); // EX_AdES
        // SQC2 VF00 always stores (0,0,0,1), even if the host backing
        // VF0 bytes are stale. Only VF1..31 are backed by storage.
        if (ins.rt == 0u)
        {
            m_out += "  " + vlo + " = add i64 0, 0\n";
            m_out += "  " + vhi + " = add i64 4575657221408423936, 0\n";
        }
        else
        {
            m_out += "  " + vlo + " = load i64, ptr " + vu0_lo_ptr(ins.rt) + "\n";
            m_out += "  " + vhi + " = load i64, ptr " + vu0_hi_ptr(ins.rt) + "\n";
        }
        emit_quadword_store(ins, addr, addr, vlo, vhi);
        break;
    }
    case ee::e_ee_opcode::OP_CACHE:
    case ee::e_ee_opcode::OP_PREF:
        m_out += "  ; cache/pref nop\n";
        break;
    case ee::e_ee_opcode::OP_SLTI:
    case ee::e_ee_opcode::OP_SLTIU:
    {
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%d", ins.immediate);
        std::string cmp = newtemp();
        std::string d = newtemp();
        if (ins.opcode == ee::e_ee_opcode::OP_SLTI)
            m_out += "  " + cmp + " = icmp slt i64 " + src_lo(ins.rs) + ", " + imm + "\n";
        else {
            // SLTIU: imm is sign-extended then compared as unsigned (MIPS rule).
            m_out += "  " + cmp + " = icmp ult i64 " + src_lo(ins.rs) + ", " + imm + "\n";
        }
        m_out += "  " + d + " = zext i1 " + cmp + " to i64\n";
        set_gpr_lo64(ins.rt, d);
        break;
    }
    case ee::e_ee_opcode::OP_REGIMM:
    {
        auto rt = static_cast<ee::e_ee_opcode>(ins.rt);
        if (rt == ee::e_ee_opcode::REGIMM_MTSAB ||
            rt == ee::e_ee_opcode::REGIMM_MTSAH)
        {
            // MTSAB: ((GPR[rs] low 4 bits XOR immediate low 4 bits) * 8).
            // MTSAH: ((GPR[rs] low 3 bits XOR immediate low 3 bits) * 16).
            const bool is_byte = rt == ee::e_ee_opcode::REGIMM_MTSAB;
            const uint32_t lane_mask = is_byte ? 0x0fu : 0x07u;
            const uint32_t bit_shift = is_byte ? 3u : 4u;
            const std::string source = newtemp();
            const std::string shifted = newtemp();
            const std::string result = newtemp();
            const std::string result32 = newtemp();
            const std::string sa_ptr = state_field(5);
            m_out += "  " + source + " = and i64 " + src_lo(ins.rs) + ", " +
                     std::to_string(lane_mask) + "\n";
            m_out += "  " + shifted + " = xor i64 " + source + ", " +
                     std::to_string(ins.uimmediate & lane_mask) + "\n";
            m_out += "  " + result + " = shl i64 " + shifted + ", " +
                     std::to_string(bit_shift) + "\n";
            m_out += "  " + result32 + " = trunc i64 " + result + " to i32\n";
            m_out += "  store i32 " + result32 + ", ptr " + sa_ptr + "\n";
            break;
        }
        // Any REGIMM encoding not explicitly implemented below is not emitted
        // as a NOP. Decoder status normally exits before this switch for it.
        if ((ins.rt != 0x00 && ins.rt != 0x01 && ins.rt != 0x02 && ins.rt != 0x03 &&
             ins.rt != 0x08 && ins.rt != 0x09 && ins.rt != 0x0a && ins.rt != 0x0b &&
             ins.rt != 0x0c && ins.rt != 0x0e &&
             ins.rt != 0x10 && ins.rt != 0x11 && ins.rt != 0x12 && ins.rt != 0x13 &&
             ins.rt != 0x18 && ins.rt != 0x19)) {
            m_out += "  ; regimm rt=0x" + u32hex(ins.rt) + " reserved/nop\n";
            break;
        }
        // Immediate traps: conditional raise EX_Tr (code 13).
        if (rt == ee::e_ee_opcode::REGIMM_TGEI || rt == ee::e_ee_opcode::REGIMM_TGEIU ||
            rt == ee::e_ee_opcode::REGIMM_TLTI || rt == ee::e_ee_opcode::REGIMM_TLTIU ||
            rt == ee::e_ee_opcode::REGIMM_TEQI || rt == ee::e_ee_opcode::REGIMM_TNEI) {
            char imm[32];
            std::snprintf(imm, sizeof(imm), "%d", (int)ins.immediate);
            std::string imm64 = newtemp();
            std::string cmp = newtemp();
            m_out += "  " + imm64 + " = sext i32 " + imm + " to i64\n";
            const char* pred = "eq";
            if (rt == ee::e_ee_opcode::REGIMM_TGEI) pred = "sge";
            else if (rt == ee::e_ee_opcode::REGIMM_TGEIU) pred = "uge";
            else if (rt == ee::e_ee_opcode::REGIMM_TLTI) pred = "slt";
            else if (rt == ee::e_ee_opcode::REGIMM_TLTIU) pred = "ult";
            else if (rt == ee::e_ee_opcode::REGIMM_TNEI) pred = "ne";
            m_out += "  " + cmp + " = icmp " + std::string(pred) + " i64 " +
                     src_lo(ins.rs) + ", " + imm64 + "\n";
            emit_checked_exception(cmp, 13u);
            break;
        }
        // Branches: BLTZ/BGEZ family including link (*AL) and likely (*L/*ALL).
        const bool is_gez =
            (rt == ee::e_ee_opcode::REGIMM_BGEZ ||
             rt == ee::e_ee_opcode::REGIMM_BGEZL ||
             rt == ee::e_ee_opcode::REGIMM_BGEZAL ||
             rt == ee::e_ee_opcode::REGIMM_BGEZALL);
        const bool is_link =
            (rt == ee::e_ee_opcode::REGIMM_BLTZAL ||
             rt == ee::e_ee_opcode::REGIMM_BGEZAL ||
             rt == ee::e_ee_opcode::REGIMM_BLTZALL ||
             rt == ee::e_ee_opcode::REGIMM_BGEZALL);
        if (is_link) {
            std::string d = newtemp();
            char ra[32];
            std::snprintf(ra, sizeof(ra), "%u", (unsigned)(ins.pc + 8));
            m_out += "  " + d + " = add i64 " + ra + ", 0\n";
            set_gpr_lo64(31, d);
        }
        std::string cmp = newtemp();
        if (is_gez)
            m_out += "  " + cmp + " = icmp sge i64 " + src_lo(ins.rs) + ", 0\n";
        else
            m_out += "  " + cmp + " = icmp slt i64 " + src_lo(ins.rs) + ", 0\n";
        if (is_last_in_block) {
            m_out += "  br i1 " + cmp + ", label %" + block_label(ins.branch_target)
                   + ", label %" + block_label(fallthrough_pc) + "\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_BEQ:
    case ee::e_ee_opcode::OP_BEQL:
    {
        std::string cmp = newtemp();
        m_out += "  " + cmp + " = icmp eq i64 " + src_lo(ins.rs) + ", "
               + src_lo(ins.rt) + "\n";
        if (is_last_in_block) {
            m_out += "  br i1 " + cmp + ", label %" + block_label(ins.branch_target)
                   + ", label %" + block_label(fallthrough_pc) + "\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_BNE:
    case ee::e_ee_opcode::OP_BNEL:
    {
        std::string cmp = newtemp();
        m_out += "  " + cmp + " = icmp ne i64 " + src_lo(ins.rs) + ", "
               + src_lo(ins.rt) + "\n";
        if (is_last_in_block) {
            m_out += "  br i1 " + cmp + ", label %" + block_label(ins.branch_target)
                   + ", label %" + block_label(fallthrough_pc) + "\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_BLEZ:
    case ee::e_ee_opcode::OP_BLEZL:
    {
        std::string cmp = newtemp();
        m_out += "  " + cmp + " = icmp sle i64 " + src_lo(ins.rs) + ", 0\n";
        if (is_last_in_block) {
            m_out += "  br i1 " + cmp + ", label %" + block_label(ins.branch_target)
                   + ", label %" + block_label(fallthrough_pc) + "\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_BGTZ:
    case ee::e_ee_opcode::OP_BGTZL:
    {
        std::string cmp = newtemp();
        m_out += "  " + cmp + " = icmp sgt i64 " + src_lo(ins.rs) + ", 0\n";
        if (is_last_in_block) {
            m_out += "  br i1 " + cmp + ", label %" + block_label(ins.branch_target)
                   + ", label %" + block_label(fallthrough_pc) + "\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_J:
        if (is_last_in_block) {
            m_out += "  br label %" + block_label(ins.jump_target) + "\n";
        }
        break;
    case ee::e_ee_opcode::OP_JAL:
    {
        // Fallback for a missing delay-slot instruction: preserve the link
        // and dispatch to the direct call target.
        std::string d = newtemp();
        char imm[32];
        std::snprintf(imm, sizeof(imm), "%u", (unsigned)(ins.pc + 8u));
        m_out += "  " + d + " = add i64 " + imm + ", 0\n";
        set_gpr_lo64(31, d);
        if (is_last_in_block)
        {
            const std::string pc_ptr = state_field(6);
            const std::string exit_ptr = state_field(7);
            m_out += "  store i32 " + std::to_string(ins.jump_target) + ", ptr " + pc_ptr + "\n";
            m_out += "  store i32 3, ptr " + exit_ptr + "\n";
            m_out += "  ret i32 3\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_SPECIAL:
    {
        auto funct = static_cast<ee::e_ee_opcode>(ins.funct);
        if (funct == ee::e_ee_opcode::FUNCT_JR)
        {
            if (is_last_in_block)
            {
                const std::string target = src_lo(ins.rs);
                const std::string target32 = newtemp();
                m_out += "  " + target32 + " = trunc i64 " + target + " to i32\n";
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                const uint32_t exit_reason = ins.rs == 31 ? 0u : 3u;
                m_out += "  store i32 " + target32 + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 " + std::to_string(exit_reason) + ", ptr " + exit_ptr + "\n";
                m_out += "  ret i32 " + std::to_string(exit_reason) + "\n";
            }
        }
        else if (funct == ee::e_ee_opcode::FUNCT_JALR)
        {
            const std::string target = src_lo(ins.rs);
            std::string d = newtemp();
            char imm[32];
            std::snprintf(imm, sizeof(imm), "%u", (unsigned)(ins.pc + 8u));
            m_out += "  " + d + " = add i64 " + imm + ", 0\n";
            set_gpr_lo64(ins.rd, d);
            if (is_last_in_block)
            {
                const std::string target32 = newtemp();
                m_out += "  " + target32 + " = trunc i64 " + target + " to i32\n";
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                m_out += "  store i32 " + target32 + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 3, ptr " + exit_ptr + "\n";
                m_out += "  ret i32 3\n";
            }
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MFHI)
        {
            // MFHI moves the full 64-bit HI into the low doubleword; upper preserved.
            std::string ge = state_field(1);
            std::string v = newtemp();
            m_out += "  " + v + " = load i64, ptr " + ge + "\n";
            set_gpr_lo64(ins.rd, v);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MFLO)
        {
            std::string ge = state_field(2);
            std::string v = newtemp();
            m_out += "  " + v + " = load i64, ptr " + ge + "\n";
            set_gpr_lo64(ins.rd, v);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MFSA)
        {
            // Architectural SA is four bits in byte units; the stable
            // runtime field stores a bit count for the LLVM funnel shift.
            const std::string raw = newtemp();
            const std::string bytes = newtemp();
            const std::string masked = newtemp();
            const std::string value = newtemp();
            m_out += "  " + raw + " = load i32, ptr " + state_field(5) + "\n";
            m_out += "  " + bytes + " = lshr i32 " + raw + ", 3\n";
            m_out += "  " + masked + " = and i32 " + bytes + ", 15\n";
            m_out += "  " + value + " = zext i32 " + masked + " to i64\n";
            set_gpr_lo64(ins.rd, value);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MTSA)
        {
            const std::string source = src_lo(ins.rs);
            const std::string bytes = newtemp();
            const std::string bits = newtemp();
            const std::string narrow = newtemp();
            m_out += "  " + bytes + " = and i64 " + source + ", 15\n";
            m_out += "  " + bits + " = shl i64 " + bytes + ", 3\n";
            m_out += "  " + narrow + " = trunc i64 " + bits + " to i32\n";
            m_out += "  store i32 " + narrow + ", ptr " + state_field(5) + "\n";
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MTHI)
        {
            m_out += "  store i64 " + src_lo(ins.rs) + ", ptr " + state_field(1) + "\n";
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MTLO)
        {
            m_out += "  store i64 " + src_lo(ins.rs) + ", ptr " + state_field(2) + "\n";
        }
        else if (funct == ee::e_ee_opcode::FUNCT_SYSCALL ||
                 funct == ee::e_ee_opcode::FUNCT_BREAK)
        {
            // Full exception entry via runtime helper.
            // EX_Sys = 8, EX_Bp = 9. BD=0 for the exception PC = this insn.
            const char* code =
                (funct == ee::e_ee_opcode::FUNCT_SYSCALL) ? "8" : "9";
            char pcbuf[32];
            std::snprintf(pcbuf, sizeof(pcbuf), "%u", (unsigned)ins.pc);
            std::string vec = newtemp();
            m_out += "  " + vec + " = call i32 @ee_raise_exception(ptr %cpu, ptr %rt, i32 " +
                     std::string(code) + ", i32 " + pcbuf + ", i32 0, i32 0)\n";
            // Exit translated function so the host can dispatch to the vector.
            m_out += "  ret i32 1\n"; // EE_EXIT_EXCEPTION
        }
        else if (funct == ee::e_ee_opcode::FUNCT_SLL ||
                 funct == ee::e_ee_opcode::FUNCT_SRL ||
                 funct == ee::e_ee_opcode::FUNCT_SRA ||
                 ins.funct == 0x04 || // SLLV (enum also names ROTR)
                 ins.funct == 0x06 || // SRLV (enum also names ROTRV)
                 ins.funct == 0x07)   // SRAV
        {
            // 32-bit shifts: operate on low 32 of rt (or rs for *V), result
            // sign-extended into low 64; upper 64 preserved.
            const bool variable = (ins.funct == 0x04 || ins.funct == 0x06 ||
                                   ins.funct == 0x07);
            std::string val32 = newtemp();
            m_out += "  " + val32 + " = trunc i64 " + src_lo(ins.rt) + " to i32\n";
            std::string shamt;
            if (variable) {
                std::string rs32 = newtemp();
                std::string mask = newtemp();
                m_out += "  " + rs32 + " = trunc i64 " + src_lo(ins.rs) + " to i32\n";
                m_out += "  " + mask + " = and i32 " + rs32 + ", 31\n";
                shamt = mask;
            } else {
                char sa[16];
                std::snprintf(sa, sizeof(sa), "%u", (unsigned)(ins.sa & 31));
                shamt = sa;
            }
            std::string r32 = newtemp();
            std::string r64 = newtemp();
            if (funct == ee::e_ee_opcode::FUNCT_SLL || ins.funct == 0x04)
                m_out += "  " + r32 + " = shl i32 " + val32 + ", " + shamt + "\n";
            else if (funct == ee::e_ee_opcode::FUNCT_SRA || ins.funct == 0x07)
                m_out += "  " + r32 + " = ashr i32 " + val32 + ", " + shamt + "\n";
            else
                m_out += "  " + r32 + " = lshr i32 " + val32 + ", " + shamt + "\n";
            m_out += "  " + r64 + " = sext i32 " + r32 + " to i64\n";
            set_gpr_lo64(ins.rd, r64);
        }
        else if (ins.funct == 0x38 || ins.funct == 0x3a || ins.funct == 0x3b ||
                 ins.funct == 0x3c || ins.funct == 0x3e || ins.funct == 0x3f ||
                 funct == ee::e_ee_opcode::FUNCT_DSLL ||
                 funct == ee::e_ee_opcode::FUNCT_DSRL ||
                 funct == ee::e_ee_opcode::FUNCT_DSRA)
        {
            // 64-bit shifts (DSLL/DSRL/DSRA and *32 variants).
            // Encoding (R5900/MIPS III): 0x38 DSLL, 0x3a DSRL, 0x3b DSRA,
            // 0x3c DSLL32, 0x3e DSRL32, 0x3f DSRA32.
            unsigned sa = ins.sa & 31;
            if (ins.funct == 0x3c || ins.funct == 0x3e || ins.funct == 0x3f)
                sa += 32;
            char sa_s[16];
            std::snprintf(sa_s, sizeof(sa_s), "%u", sa);
            std::string r = newtemp();
            if (ins.funct == 0x38 || ins.funct == 0x3c ||
                funct == ee::e_ee_opcode::FUNCT_DSLL)
                m_out += "  " + r + " = shl i64 " + src_lo(ins.rt) + ", " + sa_s + "\n";
            else if (ins.funct == 0x3b || ins.funct == 0x3f ||
                     funct == ee::e_ee_opcode::FUNCT_DSRA)
                m_out += "  " + r + " = ashr i64 " + src_lo(ins.rt) + ", " + sa_s + "\n";
            else
                m_out += "  " + r + " = lshr i64 " + src_lo(ins.rt) + ", " + sa_s + "\n";
            set_gpr_lo64(ins.rd, r);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MULT ||
                 funct == ee::e_ee_opcode::FUNCT_MULTU)
        {
            // 32x32 -> 64 product into HI:LO (each half sign-extended to 64).
            std::string a32 = newtemp();
            std::string b32 = newtemp();
            std::string a64 = newtemp();
            std::string b64 = newtemp();
            std::string prod = newtemp();
            std::string lo32 = newtemp();
            std::string hi32 = newtemp();
            std::string lo64 = newtemp();
            std::string hi64 = newtemp();
            m_out += "  " + a32 + " = trunc i64 " + src_lo(ins.rs) + " to i32\n";
            m_out += "  " + b32 + " = trunc i64 " + src_lo(ins.rt) + " to i32\n";
            if (funct == ee::e_ee_opcode::FUNCT_MULT) {
                m_out += "  " + a64 + " = sext i32 " + a32 + " to i64\n";
                m_out += "  " + b64 + " = sext i32 " + b32 + " to i64\n";
            } else {
                m_out += "  " + a64 + " = zext i32 " + a32 + " to i64\n";
                m_out += "  " + b64 + " = zext i32 " + b32 + " to i64\n";
            }
            m_out += "  " + prod + " = mul i64 " + a64 + ", " + b64 + "\n";
            m_out += "  " + lo32 + " = trunc i64 " + prod + " to i32\n";
            std::string shift = newtemp();
            m_out += "  " + shift + " = lshr i64 " + prod + ", 32\n";
            m_out += "  " + hi32 + " = trunc i64 " + shift + " to i32\n";
            m_out += "  " + lo64 + " = sext i32 " + lo32 + " to i64\n";
            m_out += "  " + hi64 + " = sext i32 " + hi32 + " to i64\n";
            m_out += "  store i64 " + lo64 + ", ptr " + state_field(2) + "\n";
            m_out += "  store i64 " + hi64 + ", ptr " + state_field(1) + "\n";
            // R5900 MULT/MULTU additionally write the low signed 32-bit
            // product into their encoded rd GPR. Unlike generic MIPS III,
            // this field is not reserved. It is used by SDBZ's SIFCMD
            // registration for its 12-byte handler entry offsets.
            // Source operands were captured before this write, so rd may
            // alias rs or rt; $zero remains hard-wired.
            set_gpr_lo64(ins.rd, lo64);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_DIV ||
                 funct == ee::e_ee_opcode::FUNCT_DIVU)
        {
            // DIV/DIVU operate on low 32-bit words and sign-extend both HI
            // (remainder) and LO (quotient). LLVM division by zero and signed
            // INT_MIN / -1 are undefined, so neither case may reach sdiv/srem.
            // Although the manual leaves zero division undefined, hardware
            // observations (ps2autotests cpu/ee/muldiv.expected) give LO
            // -1 (signed negative dividend: +1), and HI = dividend.
            const bool is_unsigned = funct == ee::e_ee_opcode::FUNCT_DIVU;
            const std::string lhs32 = newtemp();
            const std::string rhs32 = newtemp();
            m_out += "  " + lhs32 + " = trunc i64 " + src_lo(ins.rs) + " to i32\n";
            m_out += "  " + rhs32 + " = trunc i64 " + src_lo(ins.rt) + " to i32\n";
            const auto [quotient, remainder] = emit_divrem32(lhs32, rhs32, is_unsigned);
            const std::string quotient64 = newtemp();
            const std::string remainder64 = newtemp();
            const std::string hi_ptr = state_field(1);
            const std::string lo_ptr = state_field(2);
            m_out += "  " + quotient64 + " = sext i32 " + quotient + " to i64\n";
            m_out += "  " + remainder64 + " = sext i32 " + remainder + " to i64\n";
            m_out += "  store i64 " + remainder64 + ", ptr " + hi_ptr + "\n";
            m_out += "  store i64 " + quotient64 + ", ptr " + lo_ptr + "\n";
        }
        else if (funct == ee::e_ee_opcode::FUNCT_SLT ||
                 funct == ee::e_ee_opcode::FUNCT_SLTU)
        {
            std::string cmp = newtemp();
            std::string d = newtemp();
            if (funct == ee::e_ee_opcode::FUNCT_SLT)
                m_out += "  " + cmp + " = icmp slt i64 " + src_lo(ins.rs) + ", " +
                         src_lo(ins.rt) + "\n";
            else
                m_out += "  " + cmp + " = icmp ult i64 " + src_lo(ins.rs) + ", " +
                         src_lo(ins.rt) + "\n";
            m_out += "  " + d + " = zext i1 " + cmp + " to i64\n";
            set_gpr_lo64(ins.rd, d);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_MOVZ ||
                 funct == ee::e_ee_opcode::FUNCT_MOVN ||
                 funct == ee::e_ee_opcode::FUNCT_MOVNI)
        {
            // MOVZ: rd = rs if rt == 0; MOVN: rd = rs if rt != 0.
            std::string cmp = newtemp();
            std::string d = newtemp();
            if (funct == ee::e_ee_opcode::FUNCT_MOVZ)
                m_out += "  " + cmp + " = icmp eq i64 " + src_lo(ins.rt) + ", 0\n";
            else
                m_out += "  " + cmp + " = icmp ne i64 " + src_lo(ins.rt) + ", 0\n";
            m_out += "  " + d + " = select i1 " + cmp + ", i64 " + src_lo(ins.rs) +
                     ", i64 " + src_lo(ins.rd) + "\n";
            set_gpr_lo64(ins.rd, d);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_SYNC)
        {
            m_out += "  ; sync (nop in static recompiler)\n";
        }
        else if (funct == ee::e_ee_opcode::FUNCT_TGE ||
                 funct == ee::e_ee_opcode::FUNCT_TGEU ||
                 funct == ee::e_ee_opcode::FUNCT_TLT ||
                 funct == ee::e_ee_opcode::FUNCT_TLTU ||
                 funct == ee::e_ee_opcode::FUNCT_TEQ ||
                 funct == ee::e_ee_opcode::FUNCT_TNE)
        {
            const char* pred = "eq";
            if (funct == ee::e_ee_opcode::FUNCT_TGE) pred = "sge";
            else if (funct == ee::e_ee_opcode::FUNCT_TGEU) pred = "uge";
            else if (funct == ee::e_ee_opcode::FUNCT_TLT) pred = "slt";
            else if (funct == ee::e_ee_opcode::FUNCT_TLTU) pred = "ult";
            else if (funct == ee::e_ee_opcode::FUNCT_TNE) pred = "ne";
            const std::string cmp = newtemp();
            m_out += "  " + cmp + " = icmp " + pred + " i64 " +
                     src_lo(ins.rs) + ", " + src_lo(ins.rt) + "\n";
            emit_checked_exception(cmp, 13u);
        }
        else if (funct == ee::e_ee_opcode::FUNCT_DADD ||
                 funct == ee::e_ee_opcode::FUNCT_DSUB)
        {
            // Exact signed i64 overflow detection without LLVM poison.
            const std::string lhs = src_lo(ins.rs);
            const std::string rhs = src_lo(ins.rt);
            const std::string lhs_wide = newtemp();
            const std::string rhs_wide = newtemp();
            const std::string wide = newtemp();
            const std::string result = newtemp();
            const std::string result_wide = newtemp();
            const std::string overflow = newtemp();
            const char* op = funct == ee::e_ee_opcode::FUNCT_DADD
                ? "add" : "sub";
            m_out += "  " + lhs_wide + " = sext i64 " + lhs + " to i128\n";
            m_out += "  " + rhs_wide + " = sext i64 " + rhs + " to i128\n";
            m_out += "  " + wide + " = " + op + " i128 " +
                     lhs_wide + ", " + rhs_wide + "\n";
            m_out += "  " + result + " = trunc i128 " + wide + " to i64\n";
            m_out += "  " + result_wide + " = sext i64 " + result + " to i128\n";
            m_out += "  " + overflow + " = icmp ne i128 " +
                     result_wide + ", " + wide + "\n";
            emit_checked_exception(overflow, 12u);
            set_gpr_lo64(ins.rd, result);
        }
        else if (funct == e_ee_opcode::FUNCT_ADD || funct == e_ee_opcode::FUNCT_SUB)
        {
            // Widen the signed low words before arithmetic. The exact sum or
            // difference fits in i64, including both signed-overflow cases.
            const std::string lhs = trunc32_sext64(src_lo(ins.rs));
            const std::string rhs = trunc32_sext64(src_lo(ins.rt));
            const std::string wide = newtemp();
            const char* operation = funct == e_ee_opcode::FUNCT_ADD ? "add" : "sub";
            m_out += "  " + wide + " = " + operation + " i64 " + lhs + ", " + rhs + "\n";
            const std::string result = trunc32_sext64(wide);
            const std::string overflow = newtemp();
            m_out += "  " + overflow + " = icmp ne i64 " + result + ", " + wide + "\n";
            emit_checked_exception(overflow, 12u);
            set_gpr_lo64(ins.rd, result);
        }
        else if (ins.funct == 0x14 || ins.funct == 0x16 || ins.funct == 0x17)
        {
            // DSLLV / DSRLV / DSRAV: 64-bit variable shift, amount = rs & 63.
            std::string sh = newtemp();
            std::string mask = newtemp();
            std::string r = newtemp();
            m_out += "  " + sh + " = trunc i64 " + src_lo(ins.rs) + " to i32\n";
            m_out += "  " + mask + " = and i32 " + sh + ", 63\n";
            std::string mask64 = newtemp();
            m_out += "  " + mask64 + " = zext i32 " + mask + " to i64\n";
            if (ins.funct == 0x14)
                m_out += "  " + r + " = shl i64 " + src_lo(ins.rt) + ", " + mask64 + "\n";
            else if (ins.funct == 0x17)
                m_out += "  " + r + " = ashr i64 " + src_lo(ins.rt) + ", " + mask64 + "\n";
            else
                m_out += "  " + r + " = lshr i64 " + src_lo(ins.rt) + ", " + mask64 + "\n";
            set_gpr_lo64(ins.rd, r);
        }
        else
        {
            auto a = src_lo(ins.rs);
            auto b = src_lo(ins.rt);
            std::string r = newtemp();
            const char* op = "add";
            bool is_32bit_arith = false;
            bool known = true;
            switch (funct)
            {
            case e_ee_opcode::FUNCT_ADDU:
                op = "add"; is_32bit_arith = true; break;
            case e_ee_opcode::FUNCT_SUBU:
                op = "sub"; is_32bit_arith = true; break;
            case e_ee_opcode::FUNCT_DADD:
            case e_ee_opcode::FUNCT_DADDU:
                op = "add"; is_32bit_arith = false; break; // full 64-bit
            case e_ee_opcode::FUNCT_DSUB:
            case e_ee_opcode::FUNCT_DSUBU:
                op = "sub"; is_32bit_arith = false; break;
            case e_ee_opcode::FUNCT_AND: op = "and"; break;
            case e_ee_opcode::FUNCT_OR:  op = "or";  break;
            case e_ee_opcode::FUNCT_XOR: op = "xor"; break;
            case e_ee_opcode::FUNCT_NOR: op = "or";  break;
            default:
                known = false;
                break;
            }
            if (!known)
            {
                m_out += "  ; special funct 0x" + u32hex(ins.funct) +
                         " not yet lowered\n";
            }
            else if (funct == e_ee_opcode::FUNCT_NOR)
            {
                std::string o = newtemp();
                m_out += "  " + o + " = or i64 " + a + ", " + b + "\n";
                m_out += "  " + r + " = xor i64 " + o + ", -1\n";
                set_gpr_lo64(ins.rd, r);
            }
            else
            {
                m_out += "  " + r + " = " + std::string(op) + " i64 " + a + ", " + b + "\n";
                if (funct == e_ee_opcode::FUNCT_ADDU || funct == e_ee_opcode::FUNCT_SUBU ||
                    funct == e_ee_opcode::FUNCT_DADDU || funct == e_ee_opcode::FUNCT_DSUBU)
                {
                    record_bits(r, ee::scalar_constant::add_low_bits(
                        value_bits(a), value_bits(b),
                        funct == e_ee_opcode::FUNCT_SUBU || funct == e_ee_opcode::FUNCT_DSUBU));
                }
                if (is_32bit_arith)
                    set_gpr_lo32_sext(ins.rd, r); // 32-bit result, sext into low 64
                else
                    set_gpr_lo64(ins.rd, r);      // full 64-bit result
            }
        }
        break;
    }
    case ee::e_ee_opcode::OP_MMI:
        emit_mmi_insn(ins);
        if (in_delay_slot)
        {
            m_mmi_vectors.clear();
        }
        break;
    case ee::e_ee_opcode::OP_COP0:
    {
        // COP0: rs/fmt selects class; rd = CP0 register, rt = GPR.
        // CP0 regs of interest: 12=Status, 13=Cause, 14=EPC, 9=Count, 11=Compare.
        const uint8_t fmt = ins.rs;
        const uint8_t cp0_reg = ins.rd;
        const uint8_t gpr = ins.rt;

        if (cp0_reg == 25u &&
            (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP0_MFC0) ||
             fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP0_MTC0)))
        {
            // The core-global performance bank lives in the runtime.
            // Commit cached GPR operands before the helper reads/writes them.
            const std::set<uint8_t> dirty(m_dirty_lo.begin(), m_dirty_lo.end());
            store_dirty_regs(dirty);
            reset_tracking();
            const std::string result = newtemp();
            const std::string success = newtemp();
            const std::string suffix = std::to_string(m_temp_counter++);
            const std::string fail = "perf_fail_" + suffix;
            const std::string ready = "perf_ready_" + suffix;
            m_out += "  " + result +
                " = call i32 @ee_cop0_perf_transfer(ptr %cpu, ptr %rt, i32 " +
                std::to_string(ins.opcode_word) + ")\n";
            m_out += "  " + success + " = icmp eq i32 " + result + ", 0\n";
            m_out += "  br i1 " + success + ", label %" + ready + ", label %" + fail + "\n";
            m_out += fail + ":\n";
            const std::string pc_ptr = state_field(6);
            const std::string exit_ptr = state_field(7);
            m_out += "  store i32 " + std::to_string(ins.pc) + ", ptr " + pc_ptr + "\n";
            m_out += "  store i32 4, ptr " + exit_ptr + "\n";
            m_out += "  ret i32 4\n";
            m_out += ready + ":\n";
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP0_MFC0))
        {
            // Count must be sampled even for a discarded GPR0 result.
            if (cp0_reg == 9u || cp0_reg == 11u)
            {
                m_out += "  call void @ee_cop0_clock_sync(ptr %cpu, ptr %rt)\n";
            }
            // GPR.rt = sext32(COP0[rd])
            std::string p = newtemp();
            std::string v32 = newtemp();
            std::string v64 = newtemp();
            m_out += "  " + p + " = " + cop0_ptr(cp0_reg) + "\n";
            m_out += "  " + v32 + " = load i32, ptr " + p + "\n";
            m_out += "  " + v64 + " = sext i32 " + v32 + " to i64\n";
            set_gpr_lo64(gpr, v64);
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP0_MTC0))
        {
            // Guest MTC0 side effects are owned by the runtime (not a raw
            // store into m_cop0). In particular Compare writes clear IP7.
            const std::string v32 = newtemp();
            m_out += "  " + v32 + " = trunc i64 " + src_lo(gpr) + " to i32\n";
            if (cp0_reg == 9u || cp0_reg == 11u)
            {
                m_out += "  call void @ee_cop0_clock_write(ptr %cpu, ptr %rt, i32 " +
                         std::to_string(cp0_reg) + ", i32 " + v32 + ")\n";
            }
            else
            {
                if (cp0_reg == 12u)
                {
                    // Account elapsed time in the previous privilege mode.
                    m_out += "  call void @ee_cop0_clock_sync(ptr %cpu, ptr %rt)\n";
                }
                m_out += "  call void @ee_cop0_write(ptr %cpu, i32 " +
                         std::to_string(cp0_reg) + ", i32 " + v32 + ")\n";
            }
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP0_BC0))
        {
            // Branches are lowered by the control-flow block emitter, never
            // as a straight-line instruction with a guessed predicate.
            const std::string pc_ptr = state_field(6);
            const std::string exit_ptr = state_field(7);
            m_out += "  store i32 " + std::to_string(ins.pc) + ", ptr " + pc_ptr + "\n";
            m_out += "  store i32 4, ptr " + exit_ptr + "\n";
            m_out += "  ret i32 4\n";
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP0_CO))
        {
            const uint8_t fn = ins.funct;
            if (fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_ERET))
            {
                // Full exception return: clear EXL, PC <- EPC, exit DISPATCH.
                m_out += "  call void @ee_cop0_clock_sync(ptr %cpu, ptr %rt)\n";
                std::string epc = newtemp();
                m_out += "  " + epc + " = call i32 @ee_exception_return(ptr %cpu)\n";
                m_out += "  ret i32 3\n"; // EE_EXIT_DISPATCH
            }
            else if (fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_EI) ||
                     fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_DI))
            {
                // EE-ISA v6.0 pp.314-315: change EIE only in effective
                // kernel mode or when Status.EDI permits the instruction.
                const bool enable = fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_EI);
                const std::string sp = newtemp();
                const std::string st = newtemp();
                const std::string ksu = newtemp();
                const std::string kernel = newtemp();
                const std::string override_bits = newtemp();
                const std::string override_allowed = newtemp();
                const std::string allowed = newtemp();
                const std::string changed = newtemp();
                const std::string result = newtemp();
                m_out += "  " + sp + " = " + cop0_ptr(12) + "\n";
                m_out += "  " + st + " = load i32, ptr " + sp + "\n";
                m_out += "  " + ksu + " = and i32 " + st + ", 24\n";
                m_out += "  " + kernel + " = icmp eq i32 " + ksu + ", 0\n";
                // EXL, ERL or EDI permits the change regardless of KSU.
                m_out += "  " + override_bits + " = and i32 " + st + ", 131078\n";
                m_out += "  " + override_allowed + " = icmp ne i32 " + override_bits + ", 0\n";
                m_out += "  " + allowed + " = or i1 " + kernel + ", " + override_allowed + "\n";
                m_out += "  " + changed + " = " + (enable ? "or i32 " : "and i32 ") +
                    st + (enable ? ", 65536\n" : ", -65537\n");
                m_out += "  " + result + " = select i1 " + allowed + ", i32 " +
                    changed + ", i32 " + st + "\n";
                m_out += "  store i32 " + result + ", ptr " + sp + "\n";
            }
            else if (fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_TLBR) ||
                     fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_TLBWI) ||
                     fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_TLBWR) ||
                     fn == static_cast<uint8_t>(ee::e_ee_opcode::COP0_TLBP))
            {
                // TLB ops: no host TLB model yet — architectural no-op with note.
                m_out += "  ; cop0 tlb funct=0x" + u32hex(fn) + " (nop in static recompiler)\n";
            }
            else
            {
                m_out += "  ; cop0 co funct=0x" + u32hex(fn) + "\n";
            }
        }
        else
        {
            m_out += "  ; cop0 fmt=0x" + u32hex(fmt) + " not yet lowered\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_LWC1:
    case ee::e_ee_opcode::OP_SWC1:
    {
        // Primary LWC1/SWC1: base=rs, ft=rt, offset=imm.
        const std::string addr = emit_effective_address(ins);
        guard_memory_alignment(addr, 4u,
                               ins.opcode == ee::e_ee_opcode::OP_LWC1
                                   ? 4u : 5u);
        if (ins.opcode == ee::e_ee_opcode::OP_LWC1) {
            const std::string w = emit_scalar_access(addr, 4u);
            store_fpr_i32(ins.rt, w);
        } else {
            std::string w = load_fpr_i32(ins.rt);
            const std::string source64 = newtemp();
            m_out += "  " + source64 + " = zext i32 " + w + " to i64\n";
            emit_guest_store_trace(ins, addr, addr, 4u, source64, 0u);
            (void)emit_scalar_access(addr, 4u, w);
        }
        break;
    }
    case ee::e_ee_opcode::OP_COP1:
    {
        // MIPS COP1 encoding:
        //   bits 25-21 (rs/fmt): MFC1=0 CFC1=2 MTC1=4 CTC1=6 BC=8
        //                        S=16 D=17 W=20 L=21
        //   For moves: rt=GPR, rd=FS
        //   For arith: rt=FT, rd=FS, sa=FD, funct=op
        const uint8_t fmt = ins.rs;
        const uint8_t ft = ins.rt;
        const uint8_t fs = ins.rd;
        const uint8_t fd = static_cast<uint8_t>(ins.sa);
        const uint8_t fp_funct = ins.funct;

        if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP1_MFC1))
        {
            // GPR.rt = sext32(FPR.fs)
            std::string bits = load_fpr_i32(fs);
            std::string sx = newtemp();
            m_out += "  " + sx + " = sext i32 " + bits + " to i64\n";
            set_gpr_lo64(ft, sx);
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP1_MTC1))
        {
            // FPR.fs = low32(GPR.rt)
            std::string lo32 = newtemp();
            m_out += "  " + lo32 + " = trunc i64 " + src_lo(ft) + " to i32\n";
            store_fpr_i32(fs, lo32);
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP1_CFC1))
        {
            // Hardware FCR read aliases: selectors 0..15 read FCR0,
            // 16..31 read FCR31. See ps2autotests ee_fpu/fcr.expected.
            if (fs < 16u)
            {
                set_gpr_lo64(ft, "11824"); // R5900 FPU revision 0x2e30
            }
            else
            {
                const std::string p = newtemp();
                const std::string raw = newtemp();
                const std::string masked = newtemp();
                const std::string value = newtemp();
                const std::string sx = newtemp();
                m_out += "  " + p + " = " + fcsr_ptr() + "\n";
                m_out += "  " + raw + " = load i32, ptr " + p + "\n";
                m_out += "  " + masked + " = and i32 " + raw + ", " +
                         std::to_string(0x0083c078u) + "\n";
                m_out += "  " + value + " = or i32 " + masked + ", " +
                         std::to_string(0x01000001u) + "\n";
                m_out += "  " + sx + " = zext i32 " + value + " to i64\n";
                set_gpr_lo64(ft, sx);
            }
        }
        else if (fmt == static_cast<uint8_t>(ee::e_ee_opcode::COP1_CTC1))
        {
            // FCR0 is read-only. FCR31 exposes only condition,
            // cause and sticky bits plus hardwired FS and RM bits.
            if (fs == 31u)
            {
                const std::string lo32 = newtemp();
                const std::string masked = newtemp();
                const std::string value = newtemp();
                const std::string p = newtemp();
                m_out += "  " + lo32 + " = trunc i64 " + src_lo(ft) + " to i32\n";
                m_out += "  " + masked + " = and i32 " + lo32 + ", " +
                         std::to_string(0x0083c078u) + "\n";
                m_out += "  " + value + " = or i32 " + masked + ", " +
                         std::to_string(0x01000001u) + "\n";
                m_out += "  " + p + " = " + fcsr_ptr() + "\n";
                m_out += "  store i32 " + value + ", ptr " + p + "\n";
            }
        }
        else if (fmt == 0x08)
        {
            // BC1: rt selects F/T and likely (bits of rt).
            // rt: 0=BC1F, 1=BC1T, 2=BC1FL, 3=BC1TL (common encoding).
            const bool branch_true = (ft & 1) != 0;
            std::string p = newtemp();
            std::string fcsr = newtemp();
            std::string fcc = newtemp();
            std::string cmp = newtemp();
            m_out += "  " + p + " = " + fcsr_ptr() + "\n";
            m_out += "  " + fcsr + " = load i32, ptr " + p + "\n";
            // FCC0 in bit 23 of FCSR (MIPS standard).
            m_out += "  " + fcc + " = and i32 " + fcsr + ", 8388608\n";
            if (branch_true)
                m_out += "  " + cmp + " = icmp ne i32 " + fcc + ", 0\n";
            else
                m_out += "  " + cmp + " = icmp eq i32 " + fcc + ", 0\n";
            if (is_last_in_block) {
                m_out += "  br i1 " + cmp + ", label %" + block_label(ins.branch_target)
                       + ", label %" + block_label(fallthrough_pc) + "\n";
            }
        }
        else if (fmt == 0x10 || fmt == 0x14)
        {
            // fmt S (16) or W (20). Encodings match PCSX2 tbl_COP1_S.
            auto store_acc_i32 = [&](const std::string& bits) {
                const std::string p = newtemp();
                m_out += "  " + p + " = " + fpu_acc_ptr() + "\n";
                m_out += "  store i32 " + bits + ", ptr " + p + "\n";
                if (m_cache_cop1)
                {
                    m_cop1_acc_bits = bits;
                }
            };
            auto store_acc_overflow = [&](const std::string& overflow) {
                const std::string p = newtemp();
                const std::string word = newtemp();
                m_out += "  " + p + " = getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 14\n";
                m_out += "  " + word + " = zext i1 " + overflow + " to i32\n";
                m_out += "  store i32 " + word + ", ptr " + p + "\n";
                if (m_cache_cop1)
                {
                    m_cop1_acc_latch = overflow;
                }
            };
            auto set_fcc = [&](const std::string& cmp_i1) {
                std::string p = newtemp();
                std::string fcsr = newtemp();
                std::string cleared = newtemp();
                std::string bit = newtemp();
                std::string merged = newtemp();
                m_out += "  " + p + " = " + fcsr_ptr() + "\n";
                m_out += "  " + fcsr + " = load i32, ptr " + p + "\n";
                m_out += "  " + cleared + " = and i32 " + fcsr + ", -8388609\n";
                m_out += "  " + bit + " = select i1 " + cmp_i1 + ", i32 8388608, i32 0\n";
                m_out += "  " + merged + " = or i32 " + cleared + ", " + bit + "\n";
                m_out += "  store i32 " + merged + ", ptr " + p + "\n";
            };

            // ADD/SUB/MUL share the result and exception interface for
            // FPR and accumulator destinations.
            if (fmt == 0x10 && (fp_funct <= 0x02 ||
                                (fp_funct >= 0x18 && fp_funct <= 0x1a)))
            {
                const std::string lhs = load_fpr_i32(fs);
                const std::string rhs = load_fpr_i32(ft);
                const std::string tuple = newtemp();
                const std::string bits = newtemp();
                const std::string overflow = newtemp();
                const std::string underflow = newtemp();
                const bool subtract = fp_funct == 0x01 || fp_funct == 0x19;
                if (fp_funct == 0x02 || fp_funct == 0x1a)
                {
                    m_out += "  " + tuple + " = call { i32, i1, i1 } @ee_cop1_mul_bits(i32 " +
                             lhs + ", i32 " + rhs + ")\n";
                }
                else
                {
                    m_out += "  " + tuple + " = call { i32, i1, i1 } @" +
                             selected_cop1_add_name() + "(i32 " +
                             lhs + ", i32 " + rhs + ", i1 " + (subtract ? "true" : "false") + ")\n";
                }
                m_out += "  " + bits + " = extractvalue { i32, i1, i1 } " + tuple + ", 0\n";
                m_out += "  " + overflow + " = extractvalue { i32, i1, i1 } " + tuple + ", 1\n";
                m_out += "  " + underflow + " = extractvalue { i32, i1, i1 } " + tuple + ", 2\n";

                const std::string fcsr = newtemp();
                const std::string old_flags = newtemp();
                const std::string cleared = newtemp();
                const std::string o_flags = newtemp();
                const std::string u_flags = newtemp();
                const std::string merged = newtemp();
                const std::string final_flags = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + old_flags + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + cleared + " = and i32 " + old_flags + ", -49153\n";
                m_out += "  " + o_flags + " = select i1 " + overflow + ", i32 32784, i32 0\n";
                m_out += "  " + u_flags + " = select i1 " + underflow + ", i32 16392, i32 0\n";
                m_out += "  " + merged + " = or i32 " + cleared + ", " + o_flags + "\n";
                m_out += "  " + final_flags + " = or i32 " + merged + ", " + u_flags + "\n";
                m_out += "  store i32 " + final_flags + ", ptr " + fcsr + "\n";
                if (fp_funct >= 0x18)
                {
                    store_acc_i32(bits);
                    store_acc_overflow(overflow);
                }
                else
                {
                    store_fpr_i32(fd, bits);
                }
            }
            else if (fmt == 0x10 && fp_funct == 0x03) // DIV.S
            {
                // Divide-by-zero is detected from the raw divisor exponent;
                // denormals count as zero. The result is signed FMAX, and the
                // I/D causes are replaced; their sticky bits accumulate.
                const std::string raw_fs = load_fpr_i32(fs);
                const std::string raw_ft = load_fpr_i32(ft);
                const std::string fs_exponent = newtemp();
                const std::string ft_exponent = newtemp();
                const std::string numerator_is_zero = newtemp();
                const std::string divisor_is_zero = newtemp();

                m_out += "  " + fs_exponent + " = and i32 " + raw_fs + ", 2139095040\n";
                m_out += "  " + ft_exponent + " = and i32 " + raw_ft + ", 2139095040\n";
                m_out += "  " + numerator_is_zero + " = icmp eq i32 " + fs_exponent + ", 0\n";
                m_out += "  " + divisor_is_zero + " = icmp eq i32 " + ft_exponent + ", 0\n";
                // Use the same signed-digit divider as RSQRT.S. This
                // retains exponent 255 and the hardware quotient rounding,
                // including signed zero and saturation to the EE maximum.
                const std::string result = newtemp();
                m_out += "  " + result + " = call i32 @ee_cop1_radix_quotient(i32 " +
                         raw_fs + ", i32 " + raw_ft + ")\n";
                store_fpr_i32(fd, result);

                const std::string divide_zero_flags = newtemp();
                const std::string old_flags = newtemp();
                const std::string cleared_flags = newtemp();
                const std::string flags_to_set = newtemp();
                const std::string flags_if_divide_zero = newtemp();
                const std::string fcsr = newtemp();
                m_out += "  " + divide_zero_flags + " = select i1 " + numerator_is_zero +
                         ", i32 131136, i32 65568\n";
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + old_flags + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + cleared_flags + " = and i32 " + old_flags + ", -196609\n";
                m_out += "  " + flags_to_set + " = or i32 " + cleared_flags + ", " + divide_zero_flags + "\n";
                m_out += "  " + flags_if_divide_zero + " = select i1 " + divisor_is_zero +
                         ", i32 " + flags_to_set + ", i32 " + cleared_flags + "\n";
                m_out += "  store i32 " + flags_if_divide_zero + ", ptr " + fcsr + "\n";
            }
            else if (fmt == 0x10 && fp_funct == 0x04) // SQRT.S fd, ft
            {
                const std::string raw = load_fpr_i32(ft);
                const std::string negative = newtemp();
                const std::string result = newtemp();
                m_out += "  " + negative + " = icmp slt i32 " + raw + ", 0\n";
                // The divide unit's signed-digit root is not always the
                // nearest IEEE result. Reuse the RSQRT.S root recurrence.
                m_out += "  " + result + " = call i32 @ee_cop1_radix_root(i32 " + raw + ")\n";
                store_fpr_i32(fd, result);

                // The R5900 checks Ft's raw sign before flushing exponent
                // zero. Negative zero/denormals set I|SI and return +0.
                const std::string fcsr = newtemp();
                const std::string old_flags = newtemp();
                const std::string cleared_flags = newtemp();
                const std::string invalid_flags = newtemp();
                const std::string final_flags = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + old_flags + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + cleared_flags + " = and i32 " + old_flags + ", -196609\n";
                m_out += "  " + invalid_flags + " = or i32 " + cleared_flags + ", 131136\n";
                m_out += "  " + final_flags + " = select i1 " + negative +
                         ", i32 " + invalid_flags + ", i32 " + cleared_flags + "\n";
                m_out += "  store i32 " + final_flags + ", ptr " + fcsr + "\n";
            }
            else if (fmt == 0x10 && fp_funct == 0x05) // ABS.S
            {
                // ABS.S is a raw sign-bit clear in the EE interpreter. Keep
                // NaN payloads and signalling encodings untouched.
                const std::string raw = load_fpr_i32(fs);
                const std::string result = newtemp();
                m_out += "  " + result + " = and i32 " + raw + ", 2147483647\n";
                store_fpr_i32(fd, result);

                // ABS.S clears overflow/underflow cause flags only.
                const std::string fcsr = newtemp();
                const std::string fcsr_value = newtemp();
                const std::string fcsr_updated = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + fcsr_value + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + fcsr_updated + " = and i32 " + fcsr_value + ", -49153\n";
                m_out += "  store i32 " + fcsr_updated + ", ptr " + fcsr + "\n";
            }
            else if (fmt == 0x10 && fp_funct == 0x06) // MOV.S
            {
                store_fpr_i32(fd, load_fpr_i32(fs));
            }
            else if (fmt == 0x10 && fp_funct == 0x07) // NEG.S
            {
                // NEG.S toggles only the sign bit, preserving every payload
                // bit (including NaN payloads and denormal encodings).
                const std::string raw = load_fpr_i32(fs);
                const std::string result = newtemp();
                m_out += "  " + result + " = xor i32 " + raw + ", -2147483648\n";
                store_fpr_i32(fd, result);

                // NEG.S clears overflow/underflow cause flags only.
                const std::string fcsr = newtemp();
                const std::string fcsr_value = newtemp();
                const std::string fcsr_updated = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + fcsr_value + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + fcsr_updated + " = and i32 " + fcsr_value + ", -49153\n";
                m_out += "  store i32 " + fcsr_updated + ", ptr " + fcsr + "\n";
            }
            else if (fmt == 0x10 && fp_funct == 0x16) // RSQRT.S  fd = fs / sqrt(ft)
            {
                const std::string raw_fs = load_fpr_i32(fs);
                const std::string raw_ft = load_fpr_i32(ft);
                const std::string fs_exponent = newtemp();
                const std::string numerator_is_zero = newtemp();
                const std::string ft_exponent = newtemp();
                const std::string divisor_is_zero = newtemp();
                const std::string sign = newtemp();
                const std::string negative = newtemp();
                m_out += "  " + ft_exponent + " = and i32 " + raw_ft + ", 2139095040\n";
                m_out += "  " + divisor_is_zero + " = icmp eq i32 " + ft_exponent + ", 0\n";
                m_out += "  " + sign + " = and i32 " + raw_ft + ", -2147483648\n";
                m_out += "  " + negative + " = icmp ne i32 " + sign + ", 0\n";
                // An exponent-zero numerator distinguishes invalid from divide-by-zero.
                m_out += "  " + fs_exponent + " = and i32 " + raw_fs + ", 2139095040\n";
                m_out += "  " + numerator_is_zero + " = icmp eq i32 " + fs_exponent + ", 0\n";
                // A host sqrt/div pair loses exponent-255 values and can
                // round the last significand bit differently. The R5900
                // recurrence works directly on the original guest words.
                const std::string result = newtemp();
                m_out += "  " + result + " = call i32 @ee_cop1_rsqrt_bits(i32 " +
                         raw_fs + ", i32 " + raw_ft + ")\n";
                store_fpr_i32(fd, result);

                // Negative Ft sets I independently of the zero test.
                // Zero/zero sets I; nonzero/zero sets D (PCSX2 interpreter).
                // Preserve existing cause/sticky policy; result saturation is
                // handled by the integer recurrence.
                const std::string fcsr = newtemp();
                const std::string old_flags = newtemp();
                const std::string cleared_flags = newtemp();
                const std::string negative_flags = newtemp();
                const std::string invalid_flags = newtemp();
                const std::string divide_flags = newtemp();
                const std::string zero_flags = newtemp();
                const std::string base_flags = newtemp();
                const std::string final_flags = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + old_flags + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + cleared_flags + " = and i32 " + old_flags + ", -196609\n";
                m_out += "  " + negative_flags + " = or i32 " + cleared_flags + ", 131136\n";
                m_out += "  " + base_flags + " = select i1 " + negative +
                         ", i32 " + negative_flags + ", i32 " + cleared_flags + "\n";
                m_out += "  " + invalid_flags + " = or i32 " + base_flags + ", 131136\n";
                m_out += "  " + divide_flags + " = or i32 " + base_flags + ", 65568\n";
                m_out += "  " + zero_flags + " = select i1 " + numerator_is_zero +
                         ", i32 " + invalid_flags + ", i32 " + divide_flags + "\n";
                m_out += "  " + final_flags + " = select i1 " + divisor_is_zero +
                         ", i32 " + zero_flags + ", i32 " + base_flags + "\n";
                m_out += "  store i32 " + final_flags + ", ptr " + fcsr + "\n";
            }
            else if (fmt == 0x10 && fp_funct >= 0x1c && fp_funct <= 0x1f)
            {
                const bool subtract = (fp_funct & 1u) != 0;
                const std::string lhs = load_fpr_i32(fs);
                const std::string rhs = load_fpr_i32(ft);
                std::string acc = m_cop1_acc_bits;
                std::string latch = m_cop1_acc_latch;
                if (acc.empty())
                {
                    const auto ptr = newtemp();
                    acc = newtemp();
                    m_out += "  " + ptr + " = " + fpu_acc_ptr() + "\n";
                    m_out += "  " + acc + " = load i32, ptr " + ptr + "\n";
                    if (m_cache_cop1)
                    {
                        m_cop1_acc_bits = acc;
                    }
                }
                if (latch.empty())
                {
                    const auto ptr = newtemp();
                    const auto word = newtemp();
                    latch = newtemp();
                    m_out += "  " + ptr + " = getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 14\n";
                    m_out += "  " + word + " = load i32, ptr " + ptr + "\n";
                    m_out += "  " + latch + " = icmp ne i32 " + word + ", 0\n";
                    if (m_cache_cop1)
                    {
                        m_cop1_acc_latch = latch;
                    }
                }
                const std::string tuple = newtemp();
                const std::string bits = newtemp();
                const std::string overflow = newtemp();
                const std::string underflow = newtemp();
                const std::string product_underflow = newtemp();
                m_out += "  " + tuple + " = call { i32, i1, i1, i1 } @ee_cop1_mac_bits(i32 " +
                         acc + ", i32 " + lhs + ", i32 " + rhs + ", i1 " +
                         (subtract ? "true" : "false") + ", i1 " + latch + ")\n";
                m_out += "  " + bits + " = extractvalue { i32, i1, i1, i1 } " + tuple + ", 0\n";
                m_out += "  " + overflow + " = extractvalue { i32, i1, i1, i1 } " + tuple + ", 1\n";
                m_out += "  " + underflow + " = extractvalue { i32, i1, i1, i1 } " + tuple + ", 2\n";
                m_out += "  " + product_underflow + " = extractvalue { i32, i1, i1, i1 } " + tuple + ", 3\n";

                // Product underflow contributes sticky SU independently
                // of the final accumulation's cause bits.
                const std::string fcsr = newtemp();
                const std::string old_flags = newtemp();
                const std::string cleared = newtemp();
                const std::string o_flags = newtemp();
                const std::string u_flags = newtemp();
                const std::string product_flags = newtemp();
                const std::string after_o = newtemp();
                const std::string after_u = newtemp();
                const std::string final_flags = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + old_flags + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + cleared + " = and i32 " + old_flags + ", -49153\n";
                m_out += "  " + o_flags + " = select i1 " + overflow + ", i32 32784, i32 0\n";
                m_out += "  " + u_flags + " = select i1 " + underflow + ", i32 16392, i32 0\n";
                m_out += "  " + product_flags + " = select i1 " + product_underflow + ", i32 8, i32 0\n";
                m_out += "  " + after_o + " = or i32 " + cleared + ", " + o_flags + "\n";
                m_out += "  " + after_u + " = or i32 " + after_o + ", " + u_flags + "\n";
                m_out += "  " + final_flags + " = or i32 " + after_u + ", " + product_flags + "\n";
                m_out += "  store i32 " + final_flags + ", ptr " + fcsr + "\n";
                if (fp_funct >= 0x1e)
                {
                    store_acc_i32(bits);
                    store_acc_overflow(overflow);
                }
                else
                {
                    store_fpr_i32(fd, bits);
                }
            }
            else if (fmt == 0x10 && (fp_funct == 0x28 || fp_funct == 0x29)) // MAX/MIN
            {
                // The EE interpreter implements MAX.S/MIN.S with signed
                // integer ordering of the raw IEEE-754 words. In particular,
                // do not replace this with host fcmp/select: the bitwise rule
                // defines the result for signed zero, infinities and NaNs too.
                const std::string a = load_fpr_i32(fs);
                const std::string b = load_fpr_i32(ft);
                const std::string a_negative = newtemp();
                const std::string b_negative = newtemp();
                const std::string both_negative = newtemp();
                const std::string a_less = newtemp();
                const std::string a_not_less = newtemp();
                const std::string choose_a = newtemp();
                const std::string result = newtemp();

                m_out += "  " + a_negative + " = icmp slt i32 " + a + ", 0\n";
                m_out += "  " + b_negative + " = icmp slt i32 " + b + ", 0\n";
                m_out += "  " + both_negative + " = and i1 " + a_negative + ", " + b_negative + "\n";
                m_out += "  " + a_less + " = icmp slt i32 " + a + ", " + b + "\n";
                m_out += "  " + a_not_less + " = xor i1 " + a_less + ", true\n";

                // For two negative encodings, signed order is reversed:
                // MAX chooses the signed minimum and MIN the signed maximum.
                if (fp_funct == 0x28)
                    m_out += "  " + choose_a + " = select i1 " + both_negative + ", i1 " + a_less + ", i1 " + a_not_less + "\n";
                else
                    m_out += "  " + choose_a + " = select i1 " + both_negative + ", i1 " + a_not_less + ", i1 " + a_less + "\n";

                m_out += "  " + result + " = select i1 " + choose_a + ", i32 " + a + ", i32 " + b + "\n";
                store_fpr_i32(fd, result);

                // MAX.S/MIN.S clear only the overflow/underflow cause flags.
                // Sticky flags and every other FCSR bit remain untouched.
                const std::string fcsr = newtemp();
                const std::string fcsr_value = newtemp();
                const std::string fcsr_updated = newtemp();
                m_out += "  " + fcsr + " = " + fcsr_ptr() + "\n";
                m_out += "  " + fcsr_value + " = load i32, ptr " + fcsr + "\n";
                m_out += "  " + fcsr_updated + " = and i32 " + fcsr_value + ", -49153\n";
                m_out += "  store i32 " + fcsr_updated + ", ptr " + fcsr + "\n";
            }
            else if (fp_funct == 0x20 || (fmt == 0x14 && fp_funct == 0x20))
            {
                // CVT.S.W truncates toward zero (ps2autotests convert.expected).
                // The native rounded integer is within 128 of the input.
                // Convert back to i64 so +INT_MAX rounding to +2^31 is
                // defined, then subtract modulo 2^32: the signed delta is
                // exact even at that boundary. XOR with the sign mask
                // and compare against the mask to detect magnitude overshoot.
                const std::string wi = load_fpr_i32(fs);
                const std::string fr = newtemp();
                const std::string back64 = newtemp();
                const std::string back32 = newtemp();
                const std::string delta = newtemp();
                const std::string sign = newtemp();
                const std::string adjusted = newtemp();
                const std::string overshot = newtemp();
                const std::string raw = newtemp();
                const std::string correction = newtemp();
                const std::string result = newtemp();
                m_out += "  " + fr + " = sitofp i32 " + wi + " to float\n";
                m_out += "  " + back64 + " = fptosi float " + fr + " to i64\n";
                m_out += "  " + back32 + " = trunc i64 " + back64 + " to i32\n";
                m_out += "  " + delta + " = sub i32 " + back32 + ", " + wi + "\n";
                m_out += "  " + sign + " = ashr i32 " + wi + ", 31\n";
                m_out += "  " + adjusted + " = xor i32 " + delta + ", " + sign + "\n";
                m_out += "  " + overshot + " = icmp sgt i32 " + adjusted + ", " + sign + "\n";
                m_out += "  " + raw + " = bitcast float " + fr + " to i32\n";
                m_out += "  " + correction + " = zext i1 " + overshot + " to i32\n";
                m_out += "  " + result + " = sub i32 " + raw + ", " + correction + "\n";
                store_fpr_i32(fd, result);
            }
            else if (fmt == 0x10 && fp_funct == 0x24) // CVT.W.S
            {
                // Raw magnitude >= 2^31 includes every exponent-255 payload.
                // Sanitize the input before native conversion, not merely
                // guard the result: LLVM can speculate a branch-only fptosi
                // and raise host FE_INVALID even if the guest result is right.
                const std::string raw = load_fpr_i32(fs);
                const std::string magnitude = newtemp();
                const std::string in_range = newtemp();
                const std::string safe_bits = newtemp();
                const std::string safe_float = newtemp();
                const std::string converted = newtemp();
                const std::string sign = newtemp();
                const std::string saturated = newtemp();
                const std::string result = newtemp();
                m_out += "  " + magnitude + " = and i32 " + raw + ", 2147483647\n";
                m_out += "  " + in_range + " = icmp ult i32 " + magnitude + ", 1325400064\n";
                m_out += "  " + safe_bits + " = select i1 " + in_range +
                         ", i32 " + raw + ", i32 0\n";
                m_out += "  " + safe_float + " = bitcast i32 " + safe_bits + " to float\n";
                m_out += "  " + converted + " = fptosi float " + safe_float + " to i32\n";
                m_out += "  " + sign + " = ashr i32 " + raw + ", 31\n";
                m_out += "  " + saturated + " = xor i32 " + sign + ", 2147483647\n";
                m_out += "  " + result + " = select i1 " + in_range +
                         ", i32 " + converted + ", i32 " + saturated + "\n";
                store_fpr_i32(fd, result);
            }
            else if (fmt == 0x10 && (fp_funct == 0x30 || fp_funct == 0x32 ||
                                     fp_funct == 0x34 || fp_funct == 0x36))
            {
                // ps2autotests ee_fpu/compare.expected: exponent-255
                // operands retain their mantissas; denormals and both
                // signed zeros compare equal. Build a monotonic unsigned
                // key from the raw sign/magnitude representation, avoiding
                // host IEEE NaN handling entirely.
                auto load_compare_key = [&](uint8_t freg) -> std::string
                {
                    const std::string raw = load_fpr_i32(freg);
                    const std::string exponent = newtemp();
                    const std::string zero = newtemp();
                    const std::string bits = newtemp();
                    m_out += "  " + exponent + " = and i32 " + raw + ", 2139095040\n";
                    m_out += "  " + zero + " = icmp eq i32 " + exponent + ", 0\n";
                    m_out += "  " + bits + " = select i1 " + zero +
                             ", i32 0, i32 " + raw + "\n";
                    const std::string negative = newtemp();
                    const std::string negative_key = newtemp();
                    const std::string positive_key = newtemp();
                    const std::string key = newtemp();
                    m_out += "  " + negative + " = icmp slt i32 " + bits + ", 0\n";
                    m_out += "  " + negative_key + " = xor i32 " + bits + ", -1\n";
                    m_out += "  " + positive_key + " = xor i32 " + bits + ", -2147483648\n";
                    m_out += "  " + key + " = select i1 " + negative +
                             ", i32 " + negative_key + ", i32 " + positive_key + "\n";
                    return key;
                };

                // C.F always clears FCC0 and does not inspect either FPR.
                if (fp_funct == 0x30)
                {
                    const std::string false_value = newtemp();
                    m_out += "  " + false_value + " = add i1 0, 0\n";
                    set_fcc(false_value);
                }
                else if (fp_funct == 0x32)
                {
                    // Raw equality or two exponent-zero words. One combined
                    // exponent test handles signed zeros and all denormals;
                    // every nonzero-exponent payload remains significant.
                    const std::string fa = load_fpr_i32(fs);
                    const std::string fb = load_fpr_i32(ft);
                    const std::string combined = newtemp();
                    const std::string exponents = newtemp();
                    const std::string both_zero = newtemp();
                    const std::string raw_equal = newtemp();
                    const std::string cmp = newtemp();
                    m_out += "  " + combined + " = or i32 " + fa + ", " + fb + "\n";
                    m_out += "  " + exponents + " = and i32 " + combined + ", 2139095040\n";
                    m_out += "  " + both_zero + " = icmp eq i32 " + exponents + ", 0\n";
                    m_out += "  " + raw_equal + " = icmp eq i32 " + fa + ", " + fb + "\n";
                    m_out += "  " + cmp + " = or i1 " + both_zero + ", " + raw_equal + "\n";
                    set_fcc(cmp);
                }
                else
                {
                    const std::string fa = load_compare_key(fs);
                    const std::string fb = load_compare_key(ft);
                    const std::string cmp = newtemp();
                    const char* pred = "eq";
                    if (fp_funct == 0x34) pred = "ult";
                    else if (fp_funct == 0x36) pred = "ule";
                    m_out += "  " + cmp + " = icmp " + std::string(pred) + " i32 " + fa +
                             ", " + fb + "\n";
                    set_fcc(cmp);
                }
            }
            else if (fmt == 0x10 && (fp_funct == 0x0d || fp_funct == 0x0c ||
                                     fp_funct == 0x0e || fp_funct == 0x0f))
            {
                // TRUNC/ROUND/CEIL/FLOOR.W.S — approximate with fptosi
                std::string fa = load_fpr_f32(fs);
                std::string wi = newtemp();
                m_out += "  " + wi + " = fptosi float " + fa + " to i32\n";
                store_fpr_i32(fd, wi);
            }
            else
            {
                m_out += "  ; cop1 fmt=" + u32hex(fmt) + " funct=0x" + u32hex(fp_funct) +
                         " not yet lowered\n";
            }
        }

        else
        {
            m_out += "  ; cop1 fmt=0x" + u32hex(fmt) + " not yet lowered\n";
        }
        break;
    }
    case ee::e_ee_opcode::OP_COP2:
    {
        const char* helper = nullptr;
        bool reads_vu0 = false;
        switch (ins.rs)
        {
        case static_cast<uint8_t>(e_ee_opcode::COP2_QMFC2):
            helper = "ee_vu0_qmfc2";
            reads_vu0 = true;
            break;
        case static_cast<uint8_t>(e_ee_opcode::COP2_CFC2):
            helper = "ee_vu0_cfc2";
            reads_vu0 = true;
            break;
        case static_cast<uint8_t>(e_ee_opcode::COP2_QMTC2):
            helper = "ee_vu0_qmtc2";
            break;
        case static_cast<uint8_t>(e_ee_opcode::COP2_CTC2):
            helper = "ee_vu0_ctc2";
            break;
        default:
            break;
        }

        const bool vu0_macro = ins.rs >= 0x10u;
        if (!helper && !vu0_macro)
        {
            // BC2 is emitted separately as a control-flow predicate.
            m_out += "  ; COP2 operation has no runtime lowering\n";
            break;
        }

        // The helpers access architectural state in memory. Flush the
        // block-local GPR cache before crossing that boundary, then invalidate
        // it so later guest instructions reload any GPR changed by QMFC2/CFC2.
        std::set<uint8_t> dirty;
        for (uint8_t reg : m_dirty_lo)
            dirty.insert(reg);
        store_dirty_regs(dirty);
        reset_tracking();

        // VU User's Manual v6.0, chapter 6: transfer bit 0 selects
        // the interlock with an active micro-subroutine. Non-interlocked
        // transfers may catch up to the current EE cycle but do not wait
        // for VCALLMS completion; .I reads wait for E, writes for E/M.
        // This choice is encoded in the guest instruction, not inferred
        // from whether the transfer occupies a branch delay slot.
        const bool interlock = (ins.opcode_word & 1u) != 0u;
        const uint32_t sync_mode = interlock
            ? (reads_vu0 ? 1u : 2u) : 0u;
        if (!vu0_macro && (ins.rs != 6u ||
            (ins.rd != 16u && ins.rd != 28u && ins.rd != 31u)))
        {
            emit_vu0_register_transfer(ins, sync_mode);
            break;
        }
        const std::string result = newtemp();
        if (vu0_macro)
        {
            const uint32_t special2 =
                (ins.opcode_word & 3u) | ((ins.opcode_word >> 4u) & 0x7cu);
            const bool indexed_memory =
                (ins.opcode_word & 0x3cu) == 0x3cu &&
                special2 >= 0x34u && special2 <= 0x37u;
            const bool scalar_q =
                (ins.opcode_word & 0x3cu) == 0x3cu &&
                (special2 >= 0x38u && special2 <= 0x3bu);
            if (indexed_memory)
            {
                const uint32_t base = (special2 & 1u) == 0u
                    ? (ins.opcode_word >> 11u) & 31u
                    : (ins.opcode_word >> 16u) & 31u;
                if (base < 16u)
                {
                    emit_vu0_indexed_memory(ins, special2);
                    break;
                }
            }
            s_vu0_ir_op fmac{};
            if (decode_vu0_ir_fmac(ins.opcode_word, fmac))
            {
                const uint32_t word = ins.opcode_word;
                m_out += "  " + result + " = call i32 @ee_vu0_ir_fmac(ptr %cpu, ptr %rt, i32 " +
                    std::to_string(ins.pc) + ", i32 " + std::to_string((word >> 11u) & 31u) +
                    ", i32 " + std::to_string((word >> 16u) & 31u) +
                    ", i32 " + std::to_string((word >> 6u) & 31u) +
                    ", i32 " + std::to_string((word >> 21u) & 15u) +
                    ", i32 " + std::to_string(fmac.m_kind) +
                    ", i32 " + std::to_string(fmac.m_source) +
                    ", i32 " + std::to_string(fmac.m_broadcast) +
                    ", i1 " + (fmac.m_acc ? "true" : "false") + ")\n";
            }
            else if ((ins.opcode_word & 0x3cu) == 0x3cu &&
                ((special2 >= 0x10u && special2 <= 0x17u) ||
                 special2 == 0x1du || special2 == 0x1fu || special2 == 0x2fu ||
                 special2 == 0x30u || special2 == 0x31u))
            {
                m_out += "  " + result + " = call i32 @ee_vu0_ir_misc(ptr %cpu, ptr %rt, i32 " +
                    std::to_string(ins.pc) + ", i32 " + std::to_string(ins.opcode_word) +
                    ", i32 " + std::to_string(special2) + ")\n";
            }
            else if (scalar_q)
            {
                m_out += "  " + result + " = call i32 @ee_vu0_ir_q(ptr %cpu, ptr %rt, i32 " +
                    std::to_string(ins.pc) + ", i32 " + std::to_string(ins.opcode_word) +
                    ", i32 " + std::to_string(special2 - 0x38u) + ")\n";
            }
            else
            {
                m_out += "  " + result + " = call i32 @" +
                    std::string(indexed_memory ? "ee_vu0_macro_indexed_memory"
                                               : "ee_vu0_macro_fmac") +
                    "(ptr %cpu, ptr %rt, i32 " + std::to_string(ins.opcode_word) +
                    ", i32 " + std::to_string(ins.pc) + ")\n";
            }
        }
        else
        {
            m_out += "  " + result + " = call i32 @" + helper +
                     "(ptr %cpu, ptr %rt, i32 " + std::to_string(ins.rt) +
                     ", i32 " + std::to_string(ins.rd) +
                     ", i32 " + std::to_string(sync_mode) +
                     ", i32 " + std::to_string(ins.pc) + ")\n";
        }

        // Do not execute following guest instructions when the scheduler or
        // control callback is unavailable/fails. Keep the guest PC at the
        // transfer and surface the existing unsupported exit reason until a
        // dedicated VU0 runtime-failure exit is introduced.
        const std::string succeeded = newtemp();
        m_out += "  " + succeeded + " = icmp eq i32 " + result + ", 0\n";
        const std::string suffix = std::to_string(m_temp_counter++);
        const std::string fail_label = "vu0_fail_" + suffix;
        const std::string success_label = "vu0_success_" + suffix;
        m_out += "  br i1 " + succeeded + ", label %" + success_label +
                 ", label %" + fail_label + "\n";
        m_out += fail_label + ":\n";
        const std::string pc_ptr = state_field(6);
        const std::string exit_ptr = state_field(7);
        m_out += "  store i32 " + std::to_string(ins.pc) + ", ptr " + pc_ptr + "\n";
        m_out += "  store i32 4, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 4\n";
        m_out += success_label + ":\n";
        break;
    }
    default:
        break;
    }
}

} // namespace llvm
