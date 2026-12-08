#include "module_builder.h"
#include "../architecture/ee_scalar_constant.h"
#include "ee_opcode.h"

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>

namespace llvm
{
// Specialize only nontrapping scalar ALU instructions. This runs after
// instruction accounting, and all writes still use the usual GPR/trace
// publication path. Facts are confined to the current SSA tracking scope.
bool module_builder::try_specialize_scalar(const ee::s_ee_instruction& ins)
{
    using ee::e_ee_opcode;
    using ee::scalar_constant::e_op;
    using ee::scalar_constant::evaluate;

    enum class e_form { reg, immediate, shift, variable_shift };
    e_form form = e_form::reg;
    std::optional<e_op> op;
    switch (ins.opcode)
    {
    case e_ee_opcode::OP_ADDIU: op = e_op::addiu; break;
    case e_ee_opcode::OP_DADDIU: op = e_op::daddiu; break;
    case e_ee_opcode::OP_ANDI: op = e_op::andi; break;
    case e_ee_opcode::OP_ORI: op = e_op::ori; break;
    case e_ee_opcode::OP_XORI: op = e_op::xori; break;
    case e_ee_opcode::OP_SLTI: op = e_op::slti; break;
    case e_ee_opcode::OP_SLTIU: op = e_op::sltiu; break;
    case e_ee_opcode::OP_SPECIAL:
        switch (ins.funct)
        {
        case 0x21: op = e_op::addu; break;
        case 0x23: op = e_op::subu; break;
        case 0x2d: op = e_op::daddu; break;
        case 0x2f: op = e_op::dsubu; break;
        case 0x24: op = e_op::bit_and; break;
        case 0x25: op = e_op::bit_or; break;
        case 0x26: op = e_op::bit_xor; break;
        case 0x27: op = e_op::bit_nor; break;
        case 0x2a: op = e_op::slt; break;
        case 0x2b: op = e_op::sltu; break;
        case 0x00: op = e_op::sll; form = e_form::shift; break;
        case 0x02: op = e_op::srl; form = e_form::shift; break;
        case 0x03: op = e_op::sra; form = e_form::shift; break;
        case 0x04: op = e_op::sllv; form = e_form::variable_shift; break;
        case 0x06: op = e_op::srlv; form = e_form::variable_shift; break;
        case 0x07: op = e_op::srav; form = e_form::variable_shift; break;
        case 0x38: op = e_op::dsll; form = e_form::shift; break;
        case 0x3a: op = e_op::dsrl; form = e_form::shift; break;
        case 0x3b: op = e_op::dsra; form = e_form::shift; break;
        case 0x3c: op = e_op::dsll32; form = e_form::shift; break;
        case 0x3e: op = e_op::dsrl32; form = e_form::shift; break;
        case 0x3f: op = e_op::dsra32; form = e_form::shift; break;
        case 0x14: op = e_op::dsllv; form = e_form::variable_shift; break;
        case 0x16: op = e_op::dsrlv; form = e_form::variable_shift; break;
        case 0x17: op = e_op::dsrav; form = e_form::variable_shift; break;
        default: break;
        }
        break;
    default:
        break;
    }
    if (!op)
    {
        return false;
    }
    if (ins.opcode != e_ee_opcode::OP_SPECIAL)
    {
        form = e_form::immediate;
    }
    const uint8_t dest = form == e_form::immediate ? ins.rt : ins.rd;
    // Only this explicit pure-ALU whitelist may discard a zero destination.
    if (dest == 0)
    {
        return true;
    }

    using namespace ee::scalar_constant;
    const bool shift = form == e_form::shift || form == e_form::variable_shift;
    const uint8_t lhs_reg = shift ? ins.rt : ins.rs;
    const uint8_t rhs_reg = shift ? ins.rs : ins.rt;
    const auto lhs_bits = register_bits(lhs_reg);
    const bool word_shift = *op == e_op::sll || *op == e_op::srl ||
        *op == e_op::sra || *op == e_op::sllv ||
        *op == e_op::srlv || *op == e_op::srav;
    const auto lhs = lhs_bits.constant();
    auto rhs_bits = register_bits(rhs_reg);
    if (form == e_form::immediate)
    {
        rhs_bits = exact_bits(*op == e_op::andi || *op == e_op::ori ||
            *op == e_op::xori ? ins.uimmediate : static_cast<uint16_t>(ins.immediate));
    }
    else if (form == e_form::shift)
    {
        rhs_bits = exact_bits(ins.sa & 31u);
    }
    // A variable shift only consumes the low 5/6 count bits.
    const auto rhs = form == e_form::variable_shift
        ? rhs_bits.masked_constant(word_shift ? 31u : 63u)
        : rhs_bits.constant();

    const auto write_constant = [&](uint64_t value)
    {
        set_gpr_lo64(dest, std::to_string(value));
    };
    if (lhs && rhs)
    {
        const auto result = evaluate(*op, *lhs, *rhs);
        assert(result.has_value());
        write_constant(*result);
        return true;
    }

    const bool same = form == e_form::reg && lhs_reg == rhs_reg;
    const bool lhs_zero = lhs && *lhs == 0;
    const bool rhs_zero = rhs && *rhs == 0;
    const bool lhs_ones = lhs && *lhs == UINT64_MAX;
    const bool rhs_ones = rhs && *rhs == UINT64_MAX;
    const bool lhs_word_zero = (lhs_bits.m_zero & 0xffffffffu) == 0xffffffffu;
    const bool rhs_word_zero = (rhs_bits.m_zero & 0xffffffffu) == 0xffffffffu;
    const auto move = [&](uint8_t reg, bool word)
    {
        const std::string value = src_lo(reg);
        if (word)
        {
            set_gpr_lo32_sext(dest, value);
        }
        else
        {
            set_gpr_lo64(dest, value);
        }
    };
    const auto complement = [&](uint8_t reg)
    {
        const std::string value = src_lo(reg);
        const std::string result = newtemp();
        m_out += "  " + result + " = xor i64 " + value + ", -1\n";
        record_bits(result, not_bits(value_bits(value)));
        set_gpr_lo64(dest, result);
    };
    switch (*op)
    {
    case e_op::addu:
        if (lhs_word_zero || rhs_word_zero)
        {
            move(lhs_word_zero ? rhs_reg : lhs_reg, true);
            return true;
        }
        break;
    case e_op::subu:
        if (same)
        {
            write_constant(0);
            return true;
        }
        if (rhs_word_zero)
        {
            move(lhs_reg, true);
            return true;
        }
        break;
    case e_op::daddu:
        if (lhs_zero || rhs_zero)
        {
            move(lhs_zero ? rhs_reg : lhs_reg, false);
            return true;
        }
        break;
    case e_op::dsubu:
        if (same)
        {
            write_constant(0);
            return true;
        }
        if (rhs_zero)
        {
            move(lhs_reg, false);
            return true;
        }
        break;
    case e_op::bit_and:
        if (lhs_zero || rhs_zero)
        {
            write_constant(0);
            return true;
        }
        if (same || lhs_ones || rhs_ones)
        {
            move(lhs_ones ? rhs_reg : lhs_reg, false);
            return true;
        }
        break;
    case e_op::bit_or:
        if (lhs_ones || rhs_ones)
        {
            write_constant(UINT64_MAX);
            return true;
        }
        if (same || lhs_zero || rhs_zero)
        {
            move(lhs_zero ? rhs_reg : lhs_reg, false);
            return true;
        }
        break;
    case e_op::bit_xor:
        if (same)
        {
            write_constant(0);
            return true;
        }
        if (lhs_zero || rhs_zero)
        {
            move(lhs_zero ? rhs_reg : lhs_reg, false);
            return true;
        }
        if (lhs_ones || rhs_ones)
        {
            complement(lhs_ones ? rhs_reg : lhs_reg);
            return true;
        }
        break;
    case e_op::bit_nor:
        if (lhs_ones || rhs_ones)
        {
            write_constant(0);
            return true;
        }
        if (same || lhs_zero || rhs_zero)
        {
            complement(lhs_zero ? rhs_reg : lhs_reg);
            return true;
        }
        break;
    case e_op::slt:
    case e_op::sltu:
        if (same || (*op == e_op::sltu && (rhs_zero || lhs_ones)))
        {
            write_constant(0);
            return true;
        }
        break;
    case e_op::andi:
    case e_op::sltiu:
        if (rhs_zero)
        {
            write_constant(0);
            return true;
        }
        break;
    case e_op::addiu:
    case e_op::daddiu:
    case e_op::ori:
    case e_op::xori:
        if (rhs_zero)
        {
            move(lhs_reg, *op == e_op::addiu);
            return true;
        }
        break;
    default:
        break;
    }

    // Propagate known bits through the logical and comparison families.
    // No source load is required when the result is proven independent.
    const bool logical = *op == e_op::bit_and || *op == e_op::bit_or ||
        *op == e_op::bit_xor || *op == e_op::bit_nor ||
        *op == e_op::andi || *op == e_op::ori || *op == e_op::xori;
    if (logical)
    {
        auto result_bits = logical_bits(*op, lhs_bits, rhs_bits);
        if (const auto value = result_bits.constant())
        {
            write_constant(*value);
            return true;
        }
        // If every changed bit is already known, a mask/or is an identity.
        if ((*op == e_op::andi && (lhs_bits.m_zero | rhs_bits.m_one) == UINT64_MAX) ||
            (*op == e_op::ori && (lhs_bits.m_one | rhs_bits.m_zero) == UINT64_MAX))
        {
            move(lhs_reg, false);
            return true;
        }
        const std::string a = src_lo(lhs_reg);
        const std::string b = form == e_form::immediate
            ? std::to_string(*rhs) : src_lo(rhs_reg);
        const char* operation = *op == e_op::bit_and || *op == e_op::andi ? "and" :
            *op == e_op::bit_xor || *op == e_op::xori ? "xor" : "or";
        std::string result = newtemp();
        m_out += "  " + result + " = " + operation + " i64 " + a + ", " + b + "\n";
        if (*op == e_op::bit_nor)
        {
            const std::string inverted = newtemp();
            m_out += "  " + inverted + " = xor i64 " + result + ", -1\n";
            result = inverted;
        }
        record_bits(result, result_bits);
        set_gpr_lo64(dest, result);
        return true;
    }
    if (*op == e_op::slt || *op == e_op::sltu ||
        *op == e_op::slti || *op == e_op::sltiu)
    {
        const bool signed_compare = *op == e_op::slt || *op == e_op::slti;
        const auto compare_rhs = form == e_form::immediate
            ? exact_bits(sign_extend<16>(*rhs)) : rhs_bits;
        if (const auto value = less_bits(lhs_bits, compare_rhs, signed_compare))
        {
            write_constant(*value);
            return true;
        }
        const std::string a = src_lo(lhs_reg);
        const std::string b = form == e_form::immediate
            ? std::to_string(ins.immediate) : src_lo(rhs_reg);
        const std::string cmp = newtemp();
        const std::string result = newtemp();
        m_out += "  " + cmp + " = icmp " + (signed_compare ? "slt" : "ult") +
            " i64 " + a + ", " + b + "\n";
        m_out += "  " + result + " = zext i1 " + cmp + " to i64\n";
        record_bits(result, unsigned_bits(1));
        set_gpr_lo64(dest, result);
        return true;
    }

    if (shift)
    {
        const bool word = word_shift;
        const bool arithmetic = *op == e_op::sra || *op == e_op::srav ||
            *op == e_op::dsra || *op == e_op::dsrav || *op == e_op::dsra32;
        const bool left = *op == e_op::sll || *op == e_op::sllv ||
            *op == e_op::dsll || *op == e_op::dsllv || *op == e_op::dsll32;
        if ((word && lhs_word_zero) || lhs_zero ||
            (arithmetic && lhs && (word ? (*lhs & 0xffffffffu) == 0xffffffffu
                                        : *lhs == UINT64_MAX)))
        {
            write_constant(lhs_zero || (word && lhs_word_zero) ? 0 : UINT64_MAX);
            return true;
        }
        if (rhs)
        {
            const bool extended = *op == e_op::dsll32 ||
                *op == e_op::dsrl32 || *op == e_op::dsra32;
            const unsigned count = static_cast<unsigned>(*rhs &
                (word || extended ? 31u : 63u)) + (extended ? 32u : 0u);
            if (count == 0)
            {
                move(lhs_reg, word);
                return true;
            }
            const auto result_bits = shift_bits(lhs_bits, count, word, left, arithmetic);
            if (const auto value = result_bits.constant())
            {
                write_constant(*value);
                return true;
            }
            {
                const std::string source = src_lo(lhs_reg);
                const char* opcode = left ? "shl" : arithmetic ? "ashr" : "lshr";
                if (word)
                {
                    const std::string narrow = newtemp();
                    const std::string shifted = newtemp();
                    const std::string result = newtemp();
                    m_out += "  " + narrow + " = trunc i64 " + source + " to i32\n";
                    m_out += "  " + shifted + " = " + opcode + " i32 " + narrow +
                        ", " + std::to_string(count) + "\n";
                    m_out += "  " + result + " = sext i32 " + shifted + " to i64\n";
                    record_bits(result, result_bits);
                    set_gpr_lo64(dest, result);
                }
                else
                {
                    const std::string result = newtemp();
                    m_out += "  " + result + " = " + opcode + " i64 " + source +
                        ", " + std::to_string(count) + "\n";
                    record_bits(result, result_bits);
                    set_gpr_lo64(dest, result);
                }
                return true;
            }
        }
        // Unknown variable count: preserve the width mask unless typed
        // facts prove the value already lies in the legal shift range.
        const std::string source = src_lo(lhs_reg);
        const std::string raw_count = src_lo(rhs_reg);
        const uint64_t mask = word ? 31u : 63u;
        const bool bounded = (rhs_bits.m_zero | mask) == UINT64_MAX;
        const char* operation = left ? "shl" : arithmetic ? "ashr" : "lshr";
        std::string count = raw_count;
        std::string value = source;
        const std::string type = word ? "i32" : "i64";
        if (word)
        {
            count = newtemp();
            value = newtemp();
            m_out += "  " + count + " = trunc i64 " + raw_count + " to i32\n";
            m_out += "  " + value + " = trunc i64 " + source + " to i32\n";
        }
        if (!bounded)
        {
            const std::string masked = newtemp();
            m_out += "  " + masked + " = and " + type + " " + count +
                ", " + std::to_string(mask) + "\n";
            count = masked;
        }
        std::string result = newtemp();
        m_out += "  " + result + " = " + operation + " " + type + " " +
            value + ", " + count + "\n";
        if (word)
        {
            const std::string extended = newtemp();
            m_out += "  " + extended + " = sext i32 " + result + " to i64\n";
            result = extended;
            record_bits(result, word_bits({}));
        }
        set_gpr_lo64(dest, result);
        return true;
    }
    return false;
}

} // namespace llvm
