#include "module_builder.h"
#include "../architecture/ee_scalar_constant.h"

#include <cassert>
#include <charconv>
#include <cstdio>

namespace llvm
{
namespace
{
// Only emitter-owned decimal literals qualify. SSA names and backing
// loads are never treated as compile-time values.
bool read_constant_u64(const std::string& operand, uint64_t& value)
{
    const auto result = std::from_chars(operand.data(),
        operand.data() + operand.size(), value, 10);
    return result.ec == std::errc{} &&
        result.ptr == operand.data() + operand.size();
}

std::string reg_lo(uint8_t r)  { char b[16]; std::snprintf(b, sizeof(b), "%%g%d_lo", r); return b; }
std::string reg_hi(uint8_t r)  { char b[16]; std::snprintf(b, sizeof(b), "%%g%d_hi", r); return b; }
} // namespace

std::string module_builder::gptr_lo(uint8_t reg)
{
    // Emits "%tN = getelementptr ..." (a GEP is not a valid inline operand
    // for load/store) and returns the temp holding the pointer.
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "getelementptr %%ee_cpu_state, ptr %%cpu, i32 0, i32 0, i32 %u, i32 0",
        (unsigned)reg);
    std::string t = newtemp();
    m_out += "  " + t + " = " + buf + "\n";
    return t;
}

std::string module_builder::gptr_hi(uint8_t reg)
{
    // Emits "%tN = getelementptr ..." (a GEP is not a valid inline operand
    // for load/store) and returns the temp holding the pointer.
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "getelementptr %%ee_cpu_state, ptr %%cpu, i32 0, i32 0, i32 %u, i32 1",
        (unsigned)reg);
    std::string t = newtemp();
    m_out += "  " + t + " = " + buf + "\n";
    return t;
}

std::string module_builder::cop0_ptr(uint8_t reg)
{
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "getelementptr %%ee_cpu_state, ptr %%cpu, i32 0, i32 9, i32 %u",
        (unsigned)reg);
    return buf;
}

std::string module_builder::fpr_ptr(uint8_t reg)
{
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "getelementptr %%ee_cpu_state, ptr %%cpu, i32 0, i32 10, i32 %u",
        (unsigned)reg);
    return buf;
}

std::string module_builder::fcsr_ptr()
{
    return "getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 12";
}

std::string module_builder::fpu_acc_ptr()
{
    return "getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 13";
}

void module_builder::clear_cop1_tracking()
{
    m_fpr_bits.clear();
    m_cop1_acc_bits.clear();
    m_cop1_acc_latch.clear();
    m_cache_cop1 = false;
}

std::string module_builder::load_fpr_i32(uint8_t freg)
{
    if (m_cache_cop1)
    {
        const auto found = m_fpr_bits.find(freg);
        if (found != m_fpr_bits.end())
        {
            return found->second;
        }
    }
    std::string p = newtemp();
    std::string v64 = newtemp();
    std::string v32 = newtemp();
    m_out += "  " + p + " = " + fpr_ptr(freg) + "\n";
    m_out += "  " + v64 + " = load i64, ptr " + p + "\n";
    m_out += "  " + v32 + " = trunc i64 " + v64 + " to i32\n";
    if (m_cache_cop1)
    {
        m_fpr_bits[freg] = v32;
    }
    return v32;
}

std::string module_builder::load_fpr_f32(uint8_t freg)
{
    std::string bits = load_fpr_i32(freg);
    std::string f = newtemp();
    m_out += "  " + f + " = bitcast i32 " + bits + " to float\n";
    return f;
}

void module_builder::store_fpr_i32(uint8_t freg, const std::string& ival)
{
    std::string p = newtemp();
    std::string v64 = newtemp();
    m_out += "  " + p + " = " + fpr_ptr(freg) + "\n";
    m_out += "  " + v64 + " = zext i32 " + ival + " to i64\n";
    m_out += "  store i64 " + v64 + ", ptr " + p + "\n";
    if (m_cache_cop1)
    {
        m_fpr_bits[freg] = ival;
    }
}

void module_builder::store_fpr_f32(uint8_t freg, const std::string& fval)
{
    std::string bits = newtemp();
    m_out += "  " + bits + " = bitcast float " + fval + " to i32\n";
    store_fpr_i32(freg, bits);
}

std::string module_builder::vu0_lo_ptr(uint8_t reg)
{
    // Emits "%tN = getelementptr ..." (a GEP is not a valid inline operand
    // for load/store) and returns the temp holding the pointer.
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "getelementptr %%ee_cpu_state, ptr %%cpu, i32 0, i32 11, i32 %u, i32 0",
        (unsigned)reg);
    std::string t = newtemp();
    m_out += "  " + t + " = " + buf + "\n";
    return t;
}

std::string module_builder::vu0_hi_ptr(uint8_t reg)
{
    // Emits "%tN = getelementptr ..." (a GEP is not a valid inline operand
    // for load/store) and returns the temp holding the pointer.
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "getelementptr %%ee_cpu_state, ptr %%cpu, i32 0, i32 11, i32 %u, i32 1",
        (unsigned)reg);
    std::string t = newtemp();
    m_out += "  " + t + " = " + buf + "\n";
    return t;
}

std::string module_builder::state_field(int field)
{
    std::string ge = newtemp();
    m_out += "  " + ge + " = getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 " +
             std::to_string(field) + "\n";
    return ge;
}

std::string module_builder::newtemp()
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%%t%d", m_temp_counter++);
    return buf;
}

// ---- Register tracking (Phase 7: reduce register-state synchronisation) ----

std::string module_builder::load_gpr_temp(uint8_t reg)
{
    if (reg == 0) return "0";
    auto it = m_cur_lo.find(reg);
    if (it != m_cur_lo.end()) return it->second;
    const std::string lo = newtemp();
    m_out += "  " + lo + " = load i64, ptr " + gptr_lo(reg) + "\n";
    m_cur_lo[reg] = lo;
    return lo;
}

std::string module_builder::src_lo(uint8_t reg)
{
    if (reg == 0) return "0";
    return load_gpr_temp(reg);
}

std::string module_builder::src_hi(uint8_t reg)
{
    if (reg == 0) return "0";
    const auto it = m_cur_hi.find(reg);
    if (it != m_cur_hi.end()) return it->second;
    const std::string hi = newtemp();
    m_out += "  " + hi + " = load i64, ptr " + gptr_hi(reg) + "\n";
    m_cur_hi[reg] = hi;
    return hi;
}

void module_builder::emit_guest_v0_write(
    const std::string& old_value, const std::string& new_value
)
{
    if (m_current_guest_insn == nullptr)
    {
        return;
    }

    // All values refer to the emitter's live SSA GPR state. This observes
    // the guest V0 assignment without causing a second architectural write.
    m_out += "  call void @ee_guard_guest_v0_trace(ptr %rt, i32 " +
             std::to_string(m_current_guest_insn->pc) + ", i32 " +
             std::to_string(m_current_guest_insn->opcode_word) + ", i64 " +
             old_value + ", i64 " + new_value + ")\n";
}

void module_builder::set_gpr_temp(uint8_t reg, const std::string& lo,
                                  const std::string& hi)
{
    if (reg == 0) return; // $zero is hard-wired
    if (reg == 2 && m_current_guest_insn != nullptr)
    {
        const std::string old_value = src_lo(reg);
        emit_guest_v0_write(old_value, lo);
    }
    m_cur_lo[reg] = lo;
    m_cur_hi[reg] = hi;
    m_dirty_lo.insert(reg);
    m_dirty_hi.insert(reg);
}

// Write only the low 64 bits of a GPR; preserve the existing upper 64.
// Matches PCSX2 interpreter behaviour for scalar integer ops (UD[0] write only).
void module_builder::set_gpr_lo64(uint8_t reg, const std::string& lo)
{
    if (reg == 0) return;
    // Do not load or dirty hi just to preserve it. If an earlier packed
    // instruction has produced a dirty hi, leave that SSA value intact.
    if (reg == 2 && m_current_guest_insn != nullptr)
    {
        const std::string old_value = src_lo(reg);
        emit_guest_v0_write(old_value, lo);
    }
    m_cur_lo[reg] = lo;
    m_dirty_lo.insert(reg);
}

// Sign-extend a 32-bit (or low-32-of-64) result into the full low 64 bits,
// then preserve the upper 64. Used by ADDU/ADDIU/SUBU/LW/LUI/etc.
ee::scalar_constant::s_known_bits module_builder::value_bits(const std::string& value) const
{
    uint64_t constant = 0;
    if (read_constant_u64(value, constant))
    {
        return ee::scalar_constant::exact_bits(constant);
    }
    const auto found = m_value_bits.find(value);
    return found == m_value_bits.end() ? ee::scalar_constant::s_known_bits{} : found->second;
}

ee::scalar_constant::s_known_bits module_builder::register_bits(uint8_t reg) const
{
    if (reg == 0)
    {
        return ee::scalar_constant::exact_bits(0);
    }
    const auto found = m_cur_lo.find(reg);
    return found == m_cur_lo.end() ? ee::scalar_constant::s_known_bits{} :
        value_bits(found->second);
}

void module_builder::record_bits(const std::string& value,
                                 ee::scalar_constant::s_known_bits bits)
{
    assert((bits.m_zero & bits.m_one) == 0);
    if (!bits.empty())
    {
        m_value_bits[value] = bits;
    }
}

std::string module_builder::trunc32_sext64(const std::string& val)
{
    const auto bits = value_bits(val);
    if (bits.m_word)
    {
        return val;
    }
    const auto extended = ee::scalar_constant::word_bits(bits);
    if (const auto known = extended.constant())
    {
        return std::to_string(*known);
    }
    // trunc to i32 then sext to i64 so the high 32 of the low doubleword
    // become a proper sign extension of the 32-bit result.
    std::string t32 = newtemp();
    std::string t64 = newtemp();
    m_out += "  " + t32 + " = trunc i64 " + val + " to i32\n";
    m_out += "  " + t64 + " = sext i32 " + t32 + " to i64\n";
    record_bits(t64, extended);
    return t64;
}

void module_builder::set_gpr_lo32_sext(uint8_t reg, const std::string& val)
{
    if (reg != 0)
    {
        set_gpr_lo64(reg, trunc32_sext64(val));
    }
}

void module_builder::store_dirty_regs(const std::set<uint8_t>& live_out)
{
    for (uint8_t r : m_dirty_lo)
    {
        if (live_out.count(r) == 0) continue;
        m_out += "  store i64 " + m_cur_lo.at(r) + ", ptr " + gptr_lo(r) + "\n";
    }
    // A successor's scalar overwrite kills only its low half. Until CFG
    // liveness has separate half masks, never drop a dirty upper half on
    // an edge, at an exception boundary or before an architectural helper.
    for (uint8_t r : m_dirty_hi)
    {
        m_out += "  store i64 " + m_cur_hi.at(r) + ", ptr " + gptr_hi(r) + "\n";
    }
}

void module_builder::reset_tracking()
{
    m_cur_lo.clear();
    m_cur_hi.clear();
    m_value_bits.clear();
    m_mmi_vectors.clear();
    clear_cop1_tracking();
    m_dirty_lo.clear();
    m_dirty_hi.clear();
}

void module_builder::emit_gpr_loads(const std::vector<uint8_t>& regs)
{
    for (uint8_t r : regs)
    {
        std::string plo = gptr_lo(r);
        m_out += "  " + reg_lo(r) + " = load i64, ptr " + plo + "\n";
        std::string phi = gptr_hi(r);
        m_out += "  " + reg_hi(r) + " = load i64, ptr " + phi + "\n";
    }
}

void module_builder::emit_gpr_stores(const std::vector<uint8_t>& regs)
{
    for (uint8_t r : regs)
    {
        std::string plo = gptr_lo(r);
        m_out += "  store i64 " + reg_lo(r) + ", ptr " + plo + "\n";
        std::string phi = gptr_hi(r);
        m_out += "  store i64 " + reg_hi(r) + ", ptr " + phi + "\n";
    }
}

} // namespace llvm
