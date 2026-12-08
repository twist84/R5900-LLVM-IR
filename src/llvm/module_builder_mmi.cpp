#include "module_builder.h"
#include "module_builder_detail.h"
#include "ee_opcode.h"

#include <string>
#include <utility>

namespace llvm
{
using module_builder_detail::u32hex;

// ---- MMI instruction emission (vector types) ----

void module_builder::emit_mmi_insn(const ee::s_ee_instruction& ins)
{
    // R5900 MMI class in funct: 0x08=MMI0, 0x28=MMI1,
    // 0x09=MMI2, 0x29=MMI3. The sub-op is in sa.
    // Use the block-local register cache so earlier writes in this block are
    // visible to MTHI1/MTLO1 and packed operations that read the same GPR.
    auto load_gpr = [&](uint8_t r) -> std::pair<std::string,std::string> {
        return {src_lo(r), src_hi(r)};
    };
    auto store_gpr = [&](uint8_t r, const std::string& lo, const std::string& hi) {
        set_gpr_temp(r, lo, hi);
    };
    auto build2i64 = [&](const std::string& lo, const std::string& hi) -> std::string {
        if (lo == "0" && hi == "0")
        {
            return "zeroinitializer";
        }
        const auto key = std::make_pair(lo, hi);
        const auto found = m_mmi_vectors.find(key);
        if (found != m_mmi_vectors.end())
        {
            return found->second;
        }
        std::string v = newtemp();
        m_out += "  " + v + " = insertelement <2 x i64> undef, i64 " + lo + ", i32 0\n";
        std::string v2 = newtemp();
        m_out += "  " + v2 + " = insertelement <2 x i64> " + v + ", i64 " + hi + ", i32 1\n";
        m_mmi_vectors.emplace(key, v2);
        return v2;
    };
    auto extract2i64 = [&](const std::string& v) {
        std::string lo = newtemp(), hi = newtemp();
        m_out += "  " + lo + " = extractelement <2 x i64> " + v + ", i32 0\n";
        m_out += "  " + hi + " = extractelement <2 x i64> " + v + ", i32 1\n";
        const auto key = std::make_pair(lo, hi);
        m_mmi_vectors.emplace(key, v);
        return key;
    };
    auto build4i32 = [&](const std::string& lo, const std::string& hi) {
        // bitcast 2xi64 → 4xi32
        std::string v2 = build2i64(lo, hi);
        std::string v4 = newtemp();
        m_out += "  " + v4 + " = bitcast <2 x i64> " + v2 + " to <4 x i32>\n";
        return v4;
    };
    auto extract4i32 = [&](const std::string& v4) {
        std::string v2 = newtemp();
        m_out += "  " + v2 + " = bitcast <4 x i32> " + v4 + " to <2 x i64>\n";
        return extract2i64(v2);
    };
    auto build8i16 = [&](const std::string& lo, const std::string& hi) {
        std::string v2 = build2i64(lo, hi);
        std::string v8 = newtemp();
        m_out += "  " + v8 + " = bitcast <2 x i64> " + v2 + " to <8 x i16>\n";
        return v8;
    };
    auto extract8i16 = [&](const std::string& v8) {
        std::string v2 = newtemp();
        m_out += "  " + v2 + " = bitcast <8 x i16> " + v8 + " to <2 x i64>\n";
        return extract2i64(v2);
    };
    auto build16i8 = [&](const std::string& lo, const std::string& hi) {
        std::string v2 = build2i64(lo, hi);
        std::string v16 = newtemp();
        m_out += "  " + v16 + " = bitcast <2 x i64> " + v2 + " to <16 x i8>\n";
        return v16;
    };
    auto extract16i8 = [&](const std::string& v16) {
        std::string v2 = newtemp();
        m_out += "  " + v2 + " = bitcast <16 x i8> " + v16 + " to <2 x i64>\n";
        return extract2i64(v2);
    };

    auto a = load_gpr(ins.rs);
    auto b = load_gpr(ins.rt);

    auto store_vec2i64 = [&](const std::string& vr) {
        auto r = extract2i64(vr);
        store_gpr(ins.rd, r.first, r.second);
    };
    auto store_vec4i32 = [&](const std::string& vr) {
        auto r = extract4i32(vr);
        store_gpr(ins.rd, r.first, r.second);
    };
    auto store_vec8i16 = [&](const std::string& vr) {
        auto r = extract8i16(vr);
        store_gpr(ins.rd, r.first, r.second);
    };
    auto store_vec16i8 = [&](const std::string& vr) {
        auto r = extract16i8(vr);
        store_gpr(ins.rd, r.first, r.second);
    };

    const uint8_t fn = ins.funct;
    const uint8_t sa = ins.sa & 31;

    // Primary MMI packed shifts operate on all lanes of rt (not rs).
    // The hardware masks halfword shifts to four bits, word shifts to five.
    if (fn == 0x34 || fn == 0x36 || fn == 0x37 ||
        fn == 0x3c || fn == 0x3e || fn == 0x3f)
    {
        const bool halfword = fn == 0x34 || fn == 0x36 || fn == 0x37;
        const char* operation = (fn == 0x34 || fn == 0x3c) ? "shl" :
                                (fn == 0x36 || fn == 0x3e) ? "lshr" : "ashr";
        const std::string result = newtemp();
        const std::string input = halfword
            ? build8i16(b.first, b.second) : build4i32(b.first, b.second);
        const std::string type = halfword ? "<8 x i16>" : "<4 x i32>";
        const std::string scalar_type = halfword ? "i16" : "i32";
        const uint32_t lanes = halfword ? 8u : 4u;
        const uint32_t shift = sa & (halfword ? 15u : 31u);
        std::string amounts = "<";
        for (uint32_t lane = 0u; lane < lanes; ++lane)
        {
            if (lane != 0u)
            {
                amounts += ", ";
            }
            amounts += scalar_type + " " + std::to_string(shift);
        }
        amounts += ">";
        m_out += "  " + result + " = " + operation + " " + type +
                 " " + input + ", " + amounts + "\n";
        if (halfword)
        {
            store_vec8i16(result);
        }
        else
        {
            store_vec4i32(result);
        }
        return;
    }

    if (fn == 0x04) // PLZCW: count leading sign bits except the sign bit.
    {
        // The R5900 writes only rd words 0 and 1, preserving words 2/3.
        const std::string source = build4i32(a.first, a.second);
        std::string halves[2];
        for (uint32_t lane = 0u; lane < 2u; ++lane)
        {
            const std::string word = newtemp();
            const std::string sign = newtemp();
            const std::string normalized = newtemp();
            const std::string leading = newtemp();
            const std::string count = newtemp();
            const std::string extended = newtemp();
            m_out += "  " + word + " = extractelement <4 x i32> " +
                     source + ", i32 " + std::to_string(lane) + "\n";
            m_out += "  " + sign + " = ashr i32 " + word + ", 31\n";
            m_out += "  " + normalized + " = xor i32 " + word + ", " +
                     sign + "\n";
            m_out += "  " + leading + " = call i32 @llvm.ctlz.i32(i32 " +
                     normalized + ", i1 false)\n";
            m_out += "  " + count + " = sub i32 " + leading + ", 1\n";
            m_out += "  " + extended + " = zext i32 " + count + " to i64\n";
            halves[lane] = extended;
        }
        const std::string upper = newtemp();
        const std::string result = newtemp();
        m_out += "  " + upper + " = shl i64 " + halves[1] + ", 32\n";
        m_out += "  " + result + " = or i64 " + halves[0] + ", " + upper + "\n";
        set_gpr_lo64(ins.rd, result);
        return;
    }

    // PMFHL reads both 128-bit HI and LO register banks. The EE state
    // exposes each bank as two i64 fields: HI (1), LO (2), HI1 (3), LO1 (4).
    // The five submodes reproduce PCSX2's MMI interpreter word layout.
    if (fn == 0x30)
    {
        const std::string hi0 = newtemp();
        const std::string lo0 = newtemp();
        const std::string hi1 = newtemp();
        const std::string lo1 = newtemp();
        m_out += "  " + hi0 + " = load i64, ptr " + state_field(1) + "\n";
        m_out += "  " + lo0 + " = load i64, ptr " + state_field(2) + "\n";
        m_out += "  " + hi1 + " = load i64, ptr " + state_field(3) + "\n";
        m_out += "  " + lo1 + " = load i64, ptr " + state_field(4) + "\n";
        const std::string halves[2][2] = {{lo0, hi0}, {lo1, hi1}};

        if (sa == 0 || sa == 1) // PMFHL.LW / PMFHL.UW
        {
            std::string vector = "undef";
            for (uint32_t lane = 0; lane < 4; ++lane)
            {
                const std::string& source = halves[lane / 2][lane % 2];
                std::string word_source = source;
                if (sa == 1)
                {
                    const std::string shifted = newtemp();
                    m_out += "  " + shifted + " = lshr i64 " + source + ", 32\n";
                    word_source = shifted;
                }
                const std::string word = newtemp();
                const std::string updated = newtemp();
                m_out += "  " + word + " = trunc i64 " + word_source + " to i32\n";
                m_out += "  " + updated + " = insertelement <4 x i32> " +
                         vector + ", i32 " + word + ", i32 " +
                         std::to_string(lane) + "\n";
                vector = updated;
            }
            store_vec4i32(vector);
            return;
        }

        if (sa == 2) // PMFHL.SLW: signed 64-bit pair -> saturated 32-bit
        {
            std::string outputs[2];
            for (uint32_t index = 0; index < 2; ++index)
            {
                const std::string low_word = newtemp();
                const std::string high_word = newtemp();
                const std::string high_shifted = newtemp();
                const std::string pair = newtemp();
                const std::string too_high = newtemp();
                const std::string too_low = newtemp();
                const std::string upper_clamp = newtemp();
                const std::string lower_clamp = newtemp();

                m_out += "  " + low_word + " = and i64 " + halves[index][0] +
                         ", 4294967295\n";
                m_out += "  " + high_word + " = and i64 " + halves[index][1] +
                         ", 4294967295\n";
                m_out += "  " + high_shifted + " = shl i64 " + high_word +
                         ", 32\n";
                m_out += "  " + pair + " = or i64 " + high_shifted +
                         ", " + low_word + "\n";
                m_out += "  " + too_high + " = icmp sgt i64 " + pair +
                         ", 2147483647\n";
                m_out += "  " + too_low + " = icmp slt i64 " + pair +
                         ", -2147483648\n";
                m_out += "  " + upper_clamp + " = select i1 " + too_high +
                         ", i64 2147483647, i64 " + pair + "\n";
                m_out += "  " + lower_clamp + " = select i1 " + too_low +
                         ", i64 -2147483648, i64 " + upper_clamp + "\n";
                outputs[index] = lower_clamp;
            }
            store_gpr(ins.rd, outputs[0], outputs[1]);
            return;
        }

        if (sa == 3 || sa == 4) // PMFHL.LH / PMFHL.SH
        {
            std::string vector = "undef";
            for (uint32_t lane = 0; lane < 8; ++lane)
            {
                const uint32_t bank = lane / 4;
                const uint32_t word = lane % 4;
                const std::string& source = halves[bank][word / 2];
                std::string source_word = source;
                if ((word & 1u) != 0)
                {
                    const std::string shifted = newtemp();
                    m_out += "  " + shifted + " = lshr i64 " + source + ", 32\n";
                    source_word = shifted;
                }

                std::string value;
                if (sa == 3)
                {
                    value = newtemp();
                    m_out += "  " + value + " = trunc i64 " + source_word +
                             " to i16\n";
                }
                else
                {
                    // PMFHL.SH saturates each signed 32-bit source word
                    // independently, without touching any HI/LO field.
                    const std::string word32 = newtemp();
                    const std::string word64 = newtemp();
                    const std::string too_high = newtemp();
                    const std::string too_low = newtemp();
                    const std::string high_clamp = newtemp();
                    const std::string low_clamp = newtemp();
                    value = newtemp();
                    m_out += "  " + word32 + " = trunc i64 " +
                             source_word + " to i32\n";
                    m_out += "  " + word64 + " = sext i32 " + word32 +
                             " to i64\n";
                    m_out += "  " + too_high + " = icmp sgt i64 " +
                             word64 + ", 32767\n";
                    m_out += "  " + too_low + " = icmp slt i64 " +
                             word64 + ", -32768\n";
                    m_out += "  " + high_clamp + " = select i1 " +
                             too_high + ", i64 32767, i64 " + word64 + "\n";
                    m_out += "  " + low_clamp + " = select i1 " +
                             too_low + ", i64 -32768, i64 " + high_clamp + "\n";
                    m_out += "  " + value + " = trunc i64 " + low_clamp +
                             " to i16\n";
                }

                const std::string next = newtemp();
                m_out += "  " + next + " = insertelement <8 x i16> " +
                         vector + ", i16 " + value + ", i32 " +
                         std::to_string(lane) + "\n";
                vector = next;
            }
            store_vec8i16(vector);
            return;
        }
    }

    if (fn == 0x31) // PMTHL.LW: write low words, preserve upper 32 bits
    {
        const std::string sources[4] = {a.first, a.first, a.second, a.second};
        const int field_indices[4] = {2, 1, 4, 3}; // LO0, HI0, LO1, HI1
        for (uint32_t lane = 0; lane < 4; ++lane)
        {
            std::string source = sources[lane];
            if ((lane & 1u) != 0)
            {
                const std::string shifted = newtemp();
                m_out += "  " + shifted + " = lshr i64 " + source + ", 32\n";
                source = shifted;
            }
            const std::string low_word = newtemp();
            const std::string previous = newtemp();
            const std::string retained = newtemp();
            const std::string result = newtemp();
            m_out += "  " + low_word + " = and i64 " + source +
                     ", 4294967295\n";
            m_out += "  " + previous + " = load i64, ptr " +
                     state_field(field_indices[lane]) + "\n";
            m_out += "  " + retained + " = and i64 " + previous +
                     ", -4294967296\n";
            m_out += "  " + result + " = or i64 " + retained +
                     ", " + low_word + "\n";
            m_out += "  store i64 " + result + ", ptr " +
                     state_field(field_indices[lane]) + "\n";
        }
        return;
    }

    // PSLLVW / PSRLVW / PSRAVW: two 32-bit shifts, one per doubleword.
    // Each low 32-bit source word comes from rt[31:0] or rt[95:64];
    // the corresponding low word of rs supplies a masked five-bit count.
    // The shifted i32 result is SIGN-extended to the complete i64 rd lane.
    // PSRLVW shifts logically, PSRAVW shifts arithmetically; every
    // final i32-to-i64 extension is signed, including PSRLVW.
    // No HI/LO bank is read or modified, and rd=$zero discards the result.
    if ((fn == 0x09 && (sa == 0x02 || sa == 0x03)) ||
        (fn == 0x29 && sa == 0x03))
    {
        std::string results[2];
        for (uint32_t lane = 0u; lane < 2u; ++lane)
        {
            const std::string& count_source = lane == 0u ? a.first : a.second;
            const std::string& value_source = lane == 0u ? b.first : b.second;
            const std::string count32 = newtemp();
            const std::string count = newtemp();
            const std::string value32 = newtemp();
            const std::string shifted32 = newtemp();
            const std::string extended64 = newtemp();
            m_out += "  " + count32 + " = trunc i64 " + count_source +
                     " to i32\n";
            m_out += "  " + count + " = and i32 " + count32 + ", 31\n";
            m_out += "  " + value32 + " = trunc i64 " + value_source +
                     " to i32\n";
            m_out += "  " + shifted32 + " = " +
                     (fn == 0x29 ? "ashr" : sa == 0x02 ? "shl" : "lshr") +
                     " i32 " +
                     value32 + ", " + count + "\n";
            m_out += "  " + extended64 + " = sext i32 " +
                     shifted32 + " to i64\n";
            results[lane] = extended64;
        }
        store_gpr(ins.rd, results[0], results[1]);
        return;
    }

    // MMI2 / MMI3 share one architectural 128-bit HI/LO register pair.
    // MMI lanes 0 and 1 map to HI0:LO0 and HI1:LO1 respectively; each
    // accumulator half contains a sign-extended 32-bit word for PMULT/PDIV.
    if ((fn == 0x09 || fn == 0x29) &&
        (sa == 0x08 || sa == 0x09)) // PMFHI, PMFLO, PMTHI, PMTLO
    {
        const bool hi_bank = sa == 0x08;
        const uint32_t lower_field = hi_bank ? 1u : 2u;
        const uint32_t upper_field = hi_bank ? 3u : 4u;
        const std::string ptr_lo = state_field(lower_field);
        const std::string ptr_hi = state_field(upper_field);
        if (fn == 0x09) // PMFHI / PMFLO: full 128-bit GPR result
        {
            const std::string result_lo = newtemp();
            const std::string result_hi = newtemp();
            m_out += "  " + result_lo + " = load i64, ptr " + ptr_lo + "\n";
            m_out += "  " + result_hi + " = load i64, ptr " + ptr_hi + "\n";
            store_gpr(ins.rd, result_lo, result_hi);
        }
        else // PMTHI / PMTLO: source GPR -> full 128-bit accumulator
        {
            m_out += "  store i64 " + a.first + ", ptr " + ptr_lo + "\n";
            m_out += "  store i64 " + a.second + ", ptr " + ptr_hi + "\n";
        }
        return;
    }

    // PDIVBW (MMI2 sa=0x1d): four signed i32 numerators from rs are
    // divided independently by ONE signed i16 denominator from rt[15:0].
    // Each 32-bit quotient replaces a word of the 128-bit LO bank; each
    // corresponding remainder replaces the same word of HI. rd is unused.
    // PCSX2 specifies deterministic zero-divisor results, although the
    // EE hardware manuals do not define divide-by-zero behaviour.
    // Perform division in i64 to make INT_MIN/-1 well-defined in LLVM.
    if (fn == 0x09 && sa == 0x1d)
    {
        const std::string numerators = build4i32(a.first, a.second);
        const std::string divisor16 = newtemp();
        const std::string divisor64 = newtemp();
        const std::string divisor_zero = newtemp();
        const std::string safe_divisor = newtemp();
        m_out += "  " + divisor16 + " = trunc i64 " + b.first + " to i16\n";
        m_out += "  " + divisor64 + " = sext i16 " +
                 divisor16 + " to i64\n";
        m_out += "  " + divisor_zero + " = icmp eq i16 " +
                 divisor16 + ", 0\n";
        m_out += "  " + safe_divisor + " = select i1 " +
                 divisor_zero + ", i64 1, i64 " + divisor64 + "\n";

        std::string packed_quotients = "undef";
        std::string packed_remainders = "undef";
        for (uint32_t lane = 0u; lane < 4u; ++lane)
        {
            const std::string numerator32 = newtemp();
            const std::string numerator64 = newtemp();
            const std::string quotient64 = newtemp();
            const std::string remainder64 = newtemp();
            const std::string quotient32 = newtemp();
            const std::string remainder32 = newtemp();
            const std::string numerator_negative = newtemp();
            const std::string zero_quotient = newtemp();
            const std::string selected_quotient = newtemp();
            const std::string selected_remainder = newtemp();
            const std::string next_quotients = newtemp();
            const std::string next_remainders = newtemp();

            m_out += "  " + numerator32 + " = extractelement <4 x i32> " +
                     numerators + ", i32 " + std::to_string(lane) + "\n";
            m_out += "  " + numerator64 + " = sext i32 " +
                     numerator32 + " to i64\n";
            m_out += "  " + quotient64 + " = sdiv i64 " +
                     numerator64 + ", " + safe_divisor + "\n";
            m_out += "  " + remainder64 + " = srem i64 " +
                     numerator64 + ", " + safe_divisor + "\n";
            m_out += "  " + quotient32 + " = trunc i64 " +
                     quotient64 + " to i32\n";
            m_out += "  " + remainder32 + " = trunc i64 " +
                     remainder64 + " to i32\n";
            m_out += "  " + numerator_negative + " = icmp slt i32 " +
                     numerator32 + ", 0\n";
            m_out += "  " + zero_quotient + " = select i1 " +
                     numerator_negative + ", i32 1, i32 -1\n";
            m_out += "  " + selected_quotient + " = select i1 " +
                     divisor_zero + ", i32 " + zero_quotient +
                     ", i32 " + quotient32 + "\n";
            m_out += "  " + selected_remainder + " = select i1 " +
                     divisor_zero + ", i32 " + numerator32 +
                     ", i32 " + remainder32 + "\n";
            m_out += "  " + next_quotients + " = insertelement <4 x i32> " +
                     packed_quotients + ", i32 " + selected_quotient +
                     ", i32 " + std::to_string(lane) + "\n";
            m_out += "  " + next_remainders + " = insertelement <4 x i32> " +
                     packed_remainders + ", i32 " + selected_remainder +
                     ", i32 " + std::to_string(lane) + "\n";
            packed_quotients = next_quotients;
            packed_remainders = next_remainders;
        }

        // Bitcast preserves all four 32-bit words including upper 32-bit
        // halves of each 64-bit bank. Unlike PDIVW, sign extension of
        // individual HI/LO words to 64 bits would lose two result lanes.
        const std::string quotient_banks = newtemp();
        const std::string remainder_banks = newtemp();
        m_out += "  " + quotient_banks + " = bitcast <4 x i32> " +
                 packed_quotients + " to <2 x i64>\n";
        m_out += "  " + remainder_banks + " = bitcast <4 x i32> " +
                 packed_remainders + " to <2 x i64>\n";
        for (uint32_t bank = 0u; bank < 2u; ++bank)
        {
            const std::string quotient_bank = newtemp();
            const std::string remainder_bank = newtemp();
            m_out += "  " + quotient_bank + " = extractelement <2 x i64> " +
                     quotient_banks + ", i32 " + std::to_string(bank) + "\n";
            m_out += "  " + remainder_bank + " = extractelement <2 x i64> " +
                     remainder_banks + ", i32 " + std::to_string(bank) + "\n";
            m_out += "  store i64 " + quotient_bank + ", ptr " +
                     state_field(bank == 0u ? 2u : 4u) + "\n";
            m_out += "  store i64 " + remainder_bank + ", ptr " +
                     state_field(bank == 0u ? 1u : 3u) + "\n";
        }
        return;
    }

    // Halfword MMI2 multiplies eight signed i16 lanes into eight i32
    // accumulator words (LO0[0:1], HI0[0:1], LO1[0:1], HI1[0:1]).
    // PMADDH/PMSUBH wrap independently per 32-bit word and read prior
    // accumulators. PMULTH, PHMADH and PHMSBH replace all eight words.
    // PHMADH/PHMSBH upper words follow the PCSX2 interpreter and x86
    // recompiler's deterministic model; hardware marks them undocumented.
    if (fn == 0x09 &&
        (sa == 0x10 || sa == 0x11 || sa == 0x14 ||
         sa == 0x15 || sa == 0x1c))
    {
        const std::string lhs_vec = build8i16(a.first, a.second);
        const std::string rhs_vec = build8i16(b.first, b.second);
        const uint32_t field_indices[4] = {2u, 1u, 4u, 3u};
        std::string even_results[4];

        for (uint32_t bank = 0u; bank < 4u; ++bank)
        {
            std::string products[2];
            for (uint32_t half = 0u; half < 2u; ++half)
            {
                const uint32_t index = bank * 2u + half;
                const std::string lhs16 = newtemp();
                const std::string rhs16 = newtemp();
                const std::string lhs32 = newtemp();
                const std::string rhs32 = newtemp();
                const std::string product = newtemp();

                m_out += "  " + lhs16 + " = extractelement <8 x i16> " +
                         lhs_vec + ", i32 " + std::to_string(index) + "\n";
                m_out += "  " + rhs16 + " = extractelement <8 x i16> " +
                         rhs_vec + ", i32 " + std::to_string(index) + "\n";
                m_out += "  " + lhs32 + " = sext i16 " + lhs16 + " to i32\n";
                m_out += "  " + rhs32 + " = sext i16 " + rhs16 + " to i32\n";
                m_out += "  " + product + " = mul i32 " + lhs32 +
                         ", " + rhs32 + "\n";
                products[half] = product;
            }

            std::string lower_word;
            std::string upper_word;
            if (sa == 0x10 || sa == 0x14) // PMADDH / PMSUBH
            {
                const std::string prior = newtemp();
                const std::string prior_upper_shifted = newtemp();
                const std::string prior_lower = newtemp();
                const std::string prior_upper = newtemp();
                lower_word = newtemp();
                upper_word = newtemp();
                m_out += "  " + prior + " = load i64, ptr " +
                         state_field(field_indices[bank]) + "\n";
                m_out += "  " + prior_lower + " = trunc i64 " +
                         prior + " to i32\n";
                m_out += "  " + prior_upper_shifted + " = lshr i64 " +
                         prior + ", 32\n";
                m_out += "  " + prior_upper + " = trunc i64 " +
                         prior_upper_shifted + " to i32\n";
                const char* arithmetic = sa == 0x10 ? "add" : "sub";
                m_out += "  " + lower_word + " = " + arithmetic +
                         " i32 " + prior_lower + ", " + products[0] + "\n";
                m_out += "  " + upper_word + " = " + arithmetic +
                         " i32 " + prior_upper + ", " + products[1] + "\n";
            }
            else if (sa == 0x11) // PHMADH
            {
                lower_word = newtemp();
                m_out += "  " + lower_word + " = add i32 " + products[0] +
                         ", " + products[1] + "\n";
                upper_word = products[1];
            }
            else if (sa == 0x15) // PHMSBH
            {
                lower_word = newtemp();
                upper_word = newtemp();
                m_out += "  " + lower_word + " = sub i32 " + products[1] +
                         ", " + products[0] + "\n";
                m_out += "  " + upper_word + " = xor i32 " + products[1] +
                         ", -1\n";
            }
            else // PMULTH
            {
                lower_word = products[0];
                upper_word = products[1];
            }

            const std::string lower_bits = newtemp();
            const std::string upper_bits = newtemp();
            const std::string upper_shifted = newtemp();
            const std::string combined = newtemp();
            m_out += "  " + lower_bits + " = zext i32 " + lower_word +
                     " to i64\n";
            m_out += "  " + upper_bits + " = zext i32 " + upper_word +
                     " to i64\n";
            m_out += "  " + upper_shifted + " = shl i64 " + upper_bits +
                     ", 32\n";
            m_out += "  " + combined + " = or i64 " + upper_shifted +
                     ", " + lower_bits + "\n";
            m_out += "  store i64 " + combined + ", ptr " +
                     state_field(field_indices[bank]) + "\n";
            even_results[bank] = lower_word;
        }

        // GPR rd contains only the even accumulator words, interleaved
        // LO0[0], HI0[0], LO1[0], HI1[0] in four packed 32-bit lanes.
        std::string destination = "undef";
        for (uint32_t word = 0u; word < 4u; ++word)
        {
            const std::string next = newtemp();
            m_out += "  " + next + " = insertelement <4 x i32> " +
                     destination + ", i32 " + even_results[word] +
                     ", i32 " + std::to_string(word) + "\n";
            destination = next;
        }
        store_vec4i32(destination);
        return;
    }

    // PMADDW, PMSUBW and PMADDUW reconstruct two 64-bit HI:LO
    // accumulators from the low words of each sign-extended bank.
    // PCSX2's x86 recompiler uses wrapping 64-bit arithmetic; its older
    // interpreter contains unexplained signed MAC correction heuristics.
    // This is the independently testable recompiler model, not a claim
    // of bit-exact hardware multiply behaviour.
    if ((fn == 0x09 && (sa == 0x00 || sa == 0x04)) ||
        (fn == 0x29 && sa == 0x00))
    {
        const bool unsigned_product = fn == 0x29;
        const bool subtract = sa == 0x04;
        const char* extension = unsigned_product ? "zext" : "sext";
        std::string results[2];
        for (uint32_t lane = 0u; lane < 2u; ++lane)
        {
            const std::string& lhs = lane == 0u ? a.first : a.second;
            const std::string& rhs = lane == 0u ? b.first : b.second;
            const std::string lo_ptr = state_field(lane == 0u ? 2u : 4u);
            const std::string hi_ptr = state_field(lane == 0u ? 1u : 3u);
            const std::string lhs32 = newtemp(), rhs32 = newtemp();
            const std::string lhs64 = newtemp(), rhs64 = newtemp();
            const std::string lo_before = newtemp(), hi_before = newtemp();
            const std::string lo32_before = newtemp(), hi32_before = newtemp();
            const std::string lo_bits = newtemp(), hi_bits = newtemp();
            const std::string hi_shifted = newtemp(), accum = newtemp();
            const std::string product = newtemp(), updated = newtemp();
            const std::string lo32_after = newtemp(), hi_shifted_after = newtemp();
            const std::string hi32_after = newtemp();
            const std::string lo_after = newtemp(), hi_after = newtemp();

            m_out += "  " + lhs32 + " = trunc i64 " + lhs + " to i32\n";
            m_out += "  " + rhs32 + " = trunc i64 " + rhs + " to i32\n";
            m_out += "  " + lhs64 + " = " + extension + " i32 " + lhs32 + " to i64\n";
            m_out += "  " + rhs64 + " = " + extension + " i32 " + rhs32 + " to i64\n";
            m_out += "  " + lo_before + " = load i64, ptr " + lo_ptr + "\n";
            m_out += "  " + hi_before + " = load i64, ptr " + hi_ptr + "\n";
            m_out += "  " + lo32_before + " = trunc i64 " + lo_before + " to i32\n";
            m_out += "  " + hi32_before + " = trunc i64 " + hi_before + " to i32\n";
            m_out += "  " + lo_bits + " = zext i32 " + lo32_before + " to i64\n";
            m_out += "  " + hi_bits + " = zext i32 " + hi32_before + " to i64\n";
            m_out += "  " + hi_shifted + " = shl i64 " + hi_bits + ", 32\n";
            m_out += "  " + accum + " = or i64 " + hi_shifted + ", " + lo_bits + "\n";
            m_out += "  " + product + " = mul i64 " + lhs64 + ", " + rhs64 + "\n";
            // No LLVM nsw/nuw: two's-complement arithmetic wraps modulo 2^64.
            m_out += "  " + updated + " = " + (subtract ? "sub" : "add") +
                     " i64 " + accum + ", " + product + "\n";
            m_out += "  " + lo32_after + " = trunc i64 " + updated + " to i32\n";
            m_out += "  " + hi_shifted_after + " = lshr i64 " + updated + ", 32\n";
            m_out += "  " + hi32_after + " = trunc i64 " + hi_shifted_after + " to i32\n";
            m_out += "  " + lo_after + " = sext i32 " + lo32_after + " to i64\n";
            m_out += "  " + hi_after + " = sext i32 " + hi32_after + " to i64\n";
            m_out += "  store i64 " + lo_after + ", ptr " + lo_ptr + "\n";
            m_out += "  store i64 " + hi_after + ", ptr " + hi_ptr + "\n";
            results[lane] = updated;
        }
        store_gpr(ins.rd, results[0], results[1]);
        return;
    }

    if ((fn == 0x09 || fn == 0x29) &&
        (sa == 0x0c || sa == 0x0d)) // PMULTW/UW and PDIVW/UW
    {
        const bool is_unsigned = fn == 0x29;
        const bool multiply = sa == 0x0c;
        const char* extension = is_unsigned ? "zext" : "sext";
        std::string full_results[2];
        for (uint32_t lane = 0u; lane < 2u; ++lane)
        {
            const std::string& lhs = lane == 0u ? a.first : a.second;
            const std::string& rhs = lane == 0u ? b.first : b.second;
            const std::string lhs32 = newtemp();
            const std::string rhs32 = newtemp();
            const std::string lhs64 = newtemp();
            const std::string rhs64 = newtemp();
            m_out += "  " + lhs32 + " = trunc i64 " + lhs + " to i32\n";
            m_out += "  " + rhs32 + " = trunc i64 " + rhs + " to i32\n";
            m_out += "  " + lhs64 + " = " + extension + " i32 " +
                     lhs32 + " to i64\n";
            m_out += "  " + rhs64 + " = " + extension + " i32 " +
                     rhs32 + " to i64\n";

            std::string lo32;
            std::string hi32;
            if (multiply)
            {
                const std::string product = newtemp();
                const std::string high_shift = newtemp();
                lo32 = newtemp();
                hi32 = newtemp();
                m_out += "  " + product + " = mul i64 " + lhs64 +
                         ", " + rhs64 + "\n";
                m_out += "  " + lo32 + " = trunc i64 " + product + " to i32\n";
                m_out += "  " + high_shift + " = lshr i64 " + product + ", 32\n";
                m_out += "  " + hi32 + " = trunc i64 " + high_shift +
                         " to i32\n";
                full_results[lane] = product;
            }
            else
            {
                // All hardware division-by-zero results are undefined.
                // Follow PCSX2's explicit deterministic values rather than
                // generate LLVM's undefined sdiv/udiv on a zero divisor.
                // Signed INT_MIN/-1 is evaluated in i64, then narrowed.
                const std::string zero = newtemp();
                const std::string safe_rhs = newtemp();
                const std::string quotient = newtemp();
                const std::string remainder = newtemp();
                const std::string quotient32 = newtemp();
                const std::string remainder32 = newtemp();
                const std::string fallback_q = newtemp();
                lo32 = newtemp();
                hi32 = newtemp();
                m_out += "  " + zero + " = icmp eq i32 " + rhs32 + ", 0\n";
                m_out += "  " + safe_rhs + " = select i1 " + zero +
                         ", i64 1, i64 " + rhs64 + "\n";
                m_out += "  " + quotient + " = " +
                         (is_unsigned ? "udiv" : "sdiv") +
                         " i64 " + lhs64 + ", " + safe_rhs + "\n";
                m_out += "  " + remainder + " = " +
                         (is_unsigned ? "urem" : "srem") +
                         " i64 " + lhs64 + ", " + safe_rhs + "\n";
                m_out += "  " + quotient32 + " = trunc i64 " +
                         quotient + " to i32\n";
                m_out += "  " + remainder32 + " = trunc i64 " +
                         remainder + " to i32\n";
                if (is_unsigned)
                {
                    m_out += "  " + fallback_q + " = or i32 0, -1\n";
                }
                else
                {
                    const std::string negative = newtemp();
                    m_out += "  " + negative + " = icmp slt i32 " +
                             lhs32 + ", 0\n";
                    m_out += "  " + fallback_q + " = select i1 " +
                             negative + ", i32 1, i32 -1\n";
                }
                m_out += "  " + lo32 + " = select i1 " + zero +
                         ", i32 " + fallback_q + ", i32 " +
                         quotient32 + "\n";
                m_out += "  " + hi32 + " = select i1 " + zero +
                         ", i32 " + lhs32 + ", i32 " +
                         remainder32 + "\n";
            }

            const std::string lo64 = newtemp();
            const std::string hi64 = newtemp();
            m_out += "  " + lo64 + " = sext i32 " + lo32 + " to i64\n";
            m_out += "  " + hi64 + " = sext i32 " + hi32 + " to i64\n";
            m_out += "  store i64 " + lo64 + ", ptr " +
                     state_field(lane == 0u ? 2u : 4u) + "\n";
            m_out += "  store i64 " + hi64 + ", ptr " +
                     state_field(lane == 0u ? 1u : 3u) + "\n";
        }
        if (multiply) // PDIVW/UW has no GPR destination.
        {
            store_gpr(ins.rd, full_results[0], full_results[1]);
        }
        return;
    }

    // Top-level MMI (not class)
    if (fn == 0x18 || fn == 0x19)
    {
        // MULT1/MULTU1 write the 64-bit product to the upper HI1:LO1
        // accumulator pair and the sign-extended low word to rd.
        const bool is_unsigned = fn == 0x19;
        std::string lhs32 = newtemp();
        std::string rhs32 = newtemp();
        std::string lhs64 = newtemp();
        std::string rhs64 = newtemp();
        std::string product = newtemp();
        std::string lo32 = newtemp();
        std::string hi_shifted = newtemp();
        std::string hi32 = newtemp();
        std::string lo64 = newtemp();
        std::string hi64 = newtemp();
        std::string hi_ptr = state_field(3);
        std::string lo_ptr = state_field(4);

        m_out += "  " + lhs32 + " = trunc i64 " + a.first + " to i32\n";
        m_out += "  " + rhs32 + " = trunc i64 " + b.first + " to i32\n";
        const char* extend = is_unsigned ? "zext" : "sext";
        m_out += "  " + lhs64 + " = " + extend + " i32 " + lhs32 + " to i64\n";
        m_out += "  " + rhs64 + " = " + extend + " i32 " + rhs32 + " to i64\n";
        m_out += "  " + product + " = mul i64 " + lhs64 + ", " + rhs64 + "\n";
        m_out += "  " + lo32 + " = trunc i64 " + product + " to i32\n";
        m_out += "  " + hi_shifted + " = lshr i64 " + product + ", 32\n";
        m_out += "  " + hi32 + " = trunc i64 " + hi_shifted + " to i32\n";
        m_out += "  " + lo64 + " = sext i32 " + lo32 + " to i64\n";
        m_out += "  " + hi64 + " = sext i32 " + hi32 + " to i64\n";
        m_out += "  store i64 " + hi64 + ", ptr " + hi_ptr + "\n";
        m_out += "  store i64 " + lo64 + ", ptr " + lo_ptr + "\n";
        set_gpr_lo64(ins.rd, lo64);
        return;
    }
    if (fn == 0x1a || fn == 0x1b)
    {
        // DIV1/DIVU1 write HI1=rem and LO1=quotient from low 32-bit operands.
        // Match the hardware-observed zero-divisor results of DIV/DIVU,
        // preserving the independent HI/LO bank and avoiding LLVM poison.
        // Signed INT_MIN/-1 is defined by the EE as INT_MIN with remainder 0.
        const bool is_unsigned = fn == 0x1b;
        std::string lhs32 = newtemp(), rhs32 = newtemp(), div_zero = newtemp();
        std::string safe_rhs = newtemp(), quotient_raw = newtemp(), remainder_raw = newtemp();
        std::string quotient = newtemp(), remainder = newtemp();
        std::string hi_ptr = state_field(3), lo_ptr = state_field(4);
        m_out += "  " + lhs32 + " = trunc i64 " + a.first + " to i32\n";
        m_out += "  " + rhs32 + " = trunc i64 " + b.first + " to i32\n";
        m_out += "  " + div_zero + " = icmp eq i32 " + rhs32 + ", 0\n";
        m_out += "  " + safe_rhs + " = select i1 " + div_zero + ", i32 1, i32 " + rhs32 + "\n";
        if (is_unsigned)
        {
            m_out += "  " + quotient_raw + " = udiv i32 " + lhs32 + ", " + safe_rhs + "\n";
            m_out += "  " + remainder_raw + " = urem i32 " + lhs32 + ", " + safe_rhs + "\n";
            m_out += "  " + quotient + " = select i1 " + div_zero + ", i32 -1, i32 " + quotient_raw + "\n";
            m_out += "  " + remainder + " = select i1 " + div_zero + ", i32 " + lhs32 + ", i32 " + remainder_raw + "\n";
        }
        else
        {
            std::string is_min = newtemp(), is_neg_one = newtemp(), overflow = newtemp();
            std::string safe_lhs = newtemp(), safe_signed_rhs = newtemp();
            std::string quotient_select = newtemp(), remainder_select = newtemp();
            m_out += "  " + is_min + " = icmp eq i32 " + lhs32 + ", -2147483648\n";
            m_out += "  " + is_neg_one + " = icmp eq i32 " + rhs32 + ", -1\n";
            m_out += "  " + overflow + " = and i1 " + is_min + ", " + is_neg_one + "\n";
            m_out += "  " + safe_lhs + " = select i1 " + overflow + ", i32 0, i32 " + lhs32 + "\n";
            m_out += "  " + safe_signed_rhs + " = select i1 " + overflow + ", i32 1, i32 " + safe_rhs + "\n";
            m_out += "  " + quotient_raw + " = sdiv i32 " + safe_lhs + ", " + safe_signed_rhs + "\n";
            m_out += "  " + remainder_raw + " = srem i32 " + safe_lhs + ", " + safe_signed_rhs + "\n";
            m_out += "  " + quotient_select + " = select i1 " + overflow + ", i32 -2147483648, i32 " + quotient_raw + "\n";
            m_out += "  " + remainder_select + " = select i1 " + overflow + ", i32 0, i32 " + remainder_raw + "\n";
            const std::string negative = newtemp(), fallback = newtemp();
            m_out += "  " + negative + " = icmp slt i32 " + lhs32 + ", 0\n";
            m_out += "  " + fallback + " = select i1 " + negative + ", i32 1, i32 -1\n";
            m_out += "  " + quotient + " = select i1 " + div_zero + ", i32 " + fallback + ", i32 " + quotient_select + "\n";
            m_out += "  " + remainder + " = select i1 " + div_zero + ", i32 " + lhs32 + ", i32 " + remainder_select + "\n";
        }
        std::string quotient64 = newtemp(), remainder64 = newtemp();
        m_out += "  " + quotient64 + " = sext i32 " + quotient + " to i64\n";
        m_out += "  " + remainder64 + " = sext i32 " + remainder + " to i64\n";
        m_out += "  store i64 " + remainder64 + ", ptr " + hi_ptr + "\n";
        m_out += "  store i64 " + quotient64 + ", ptr " + lo_ptr + "\n";
        return;
    }
    if (fn == 0x00 || fn == 0x01 || fn == 0x20 || fn == 0x21)
    {
        // MADD/MADDU accumulate into the low 64-bit HI:LO pair. MADD1/
        // MADDU1 use the upper pair HI1:LO1. The accumulator is formed from
        // the low 32 bits of each special register; each resulting word is
        // sign-extended back to the 64-bit architectural register.
        const bool pipeline1 = fn == 0x20 || fn == 0x21;
        const bool is_unsigned = fn == 0x01 || fn == 0x21;
        const int hi_index = pipeline1 ? 3 : 1;
        const int lo_index = pipeline1 ? 4 : 2;

        std::string lhs32 = newtemp();
        std::string rhs32 = newtemp();
        std::string lhs64 = newtemp();
        std::string rhs64 = newtemp();
        std::string product = newtemp();
        std::string hi_ptr = state_field(hi_index);
        std::string lo_ptr = state_field(lo_index);
        std::string old_hi64 = newtemp();
        std::string old_lo64 = newtemp();
        std::string old_hi32 = newtemp();
        std::string old_lo32 = newtemp();
        std::string hi_part = newtemp();
        std::string lo_part = newtemp();
        std::string hi_shifted = newtemp();
        std::string accumulator = newtemp();
        std::string result = newtemp();
        std::string result_lo32 = newtemp();
        std::string result_hi_shifted = newtemp();
        std::string result_hi32 = newtemp();
        std::string result_lo64 = newtemp();
        std::string result_hi64 = newtemp();

        m_out += "  " + lhs32 + " = trunc i64 " + a.first + " to i32\n";
        m_out += "  " + rhs32 + " = trunc i64 " + b.first + " to i32\n";
        const char* extend = is_unsigned ? "zext" : "sext";
        m_out += "  " + lhs64 + " = " + extend + " i32 " + lhs32 + " to i64\n";
        m_out += "  " + rhs64 + " = " + extend + " i32 " + rhs32 + " to i64\n";
        m_out += "  " + product + " = mul i64 " + lhs64 + ", " + rhs64 + "\n";

        m_out += "  " + old_hi64 + " = load i64, ptr " + hi_ptr + "\n";
        m_out += "  " + old_lo64 + " = load i64, ptr " + lo_ptr + "\n";
        m_out += "  " + old_hi32 + " = trunc i64 " + old_hi64 + " to i32\n";
        m_out += "  " + old_lo32 + " = trunc i64 " + old_lo64 + " to i32\n";
        m_out += "  " + hi_part + " = zext i32 " + old_hi32 + " to i64\n";
        m_out += "  " + lo_part + " = zext i32 " + old_lo32 + " to i64\n";
        m_out += "  " + hi_shifted + " = shl i64 " + hi_part + ", 32\n";
        m_out += "  " + accumulator + " = or i64 " + hi_shifted + ", " + lo_part + "\n";
        m_out += "  " + result + " = add i64 " + accumulator + ", " + product + "\n";

        m_out += "  " + result_lo32 + " = trunc i64 " + result + " to i32\n";
        m_out += "  " + result_hi_shifted + " = lshr i64 " + result + ", 32\n";
        m_out += "  " + result_hi32 + " = trunc i64 " + result_hi_shifted + " to i32\n";
        m_out += "  " + result_lo64 + " = sext i32 " + result_lo32 + " to i64\n";
        m_out += "  " + result_hi64 + " = sext i32 " + result_hi32 + " to i64\n";
        m_out += "  store i64 " + result_hi64 + ", ptr " + hi_ptr + "\n";
        m_out += "  store i64 " + result_lo64 + ", ptr " + lo_ptr + "\n";
        set_gpr_lo64(ins.rd, result_lo64);
        return;
    }
    if (fn == 0x10) { // MFHI1
        std::string v = newtemp();
        m_out += "  " + v + " = load i64, ptr " + state_field(3) + "\n";
        set_gpr_lo64(ins.rd, v);
        return;
    }
    if (fn == 0x12) { // MFLO1
        std::string v = newtemp();
        m_out += "  " + v + " = load i64, ptr " + state_field(4) + "\n";
        set_gpr_lo64(ins.rd, v);
        return;
    }
    if (fn == 0x11) { // MTHI1
        m_out += "  store i64 " + a.first + ", ptr " + state_field(3) + "\n";
        return;
    }
    if (fn == 0x13) { // MTLO1
        m_out += "  store i64 " + a.first + ", ptr " + state_field(4) + "\n";
        return;
    }

    // Class-based MMI0/1/2/3
    if (fn == 0x08 || fn == 0x09 || fn == 0x28 || fn == 0x29) {
        std::string va4 = build4i32(a.first, a.second);
        std::string vb4 = build4i32(b.first, b.second);
        std::string va2 = build2i64(a.first, a.second);
        std::string vb2 = build2i64(b.first, b.second);
        std::string va8 = build8i16(a.first, a.second);
        std::string vb8 = build8i16(b.first, b.second);
        std::string va16 = build16i8(a.first, a.second);
        std::string vb16 = build16i8(b.first, b.second);
        std::string vr = newtemp();

        // Unary MMI2/MMI3 lane permutations use rt exclusively. The
        // complete source is captured before writing rd, including rd==rt.
        if ((fn == 0x09 &&
             (sa == 0x1a || sa == 0x1b || sa == 0x1e || sa == 0x1f)) ||
            (fn == 0x29 && (sa == 0x1a || sa == 0x1e)))
        {
            const bool halfword = sa == 0x1a || sa == 0x1b;
            const char* mask = fn == 0x29
                ? (halfword
                    ? "<i32 0, i32 2, i32 1, i32 3, i32 4, i32 6, i32 5, i32 7>"
                    : "<i32 0, i32 2, i32 1, i32 3>")
                : sa == 0x1a
                ? "<i32 2, i32 1, i32 0, i32 3, i32 6, i32 5, i32 4, i32 7>"
                : sa == 0x1b
                ? "<i32 3, i32 2, i32 1, i32 0, i32 7, i32 6, i32 5, i32 4>"
                : sa == 0x1e
                ? "<i32 2, i32 1, i32 0, i32 3>"
                : "<i32 1, i32 2, i32 0, i32 3>";
            const std::string type = halfword ? "<8 x i16>" : "<4 x i32>";
            const std::string& input = halfword ? vb8 : vb4;
            const std::string result = newtemp();
            m_out += "  " + result + " = shufflevector " + type + " " +
                     input + ", " + type + " " + input + ", " +
                     (halfword ? "<8 x i32> " : "<4 x i32> ") +
                     mask + "\n";
            if (halfword)
            {
                store_vec8i16(result);
            }
            else
            {
                store_vec4i32(result);
            }
            return;
        }

        // MMI2 PINTH and MMI3 PINTEH use distinct full-128-bit
        // halfword interleaves. Element indexes 0..7 refer to rs;
        // indexes 8..15 refer to rt. Snapshot both sources before
        // writing rd so aliases with rs/rt remain exact.
        if ((fn == 0x09 || fn == 0x29) && sa == 0x0a)
        {
            const std::string result = newtemp();
            const char* mask = fn == 0x09
                ? "<i32 8, i32 4, i32 9, i32 5, i32 10, i32 6, i32 11, i32 7>"
                : "<i32 8, i32 0, i32 10, i32 2, i32 12, i32 4, i32 14, i32 6>";
            m_out += "  " + result + " = shufflevector <8 x i16> " +
                     va8 + ", <8 x i16> " + vb8 + ", <8 x i32> " +
                     mask + "\n";
            store_vec8i16(result);
            return;
        }

        // MMI0 (0x08): independent packed lanes. Saturating operations
        // widen before arithmetic so LLVM never sees overflow/poison.
        if (fn == 0x08) {
            const auto splat = [](const std::string& scalar, uint32_t lanes,
                                  int64_t value) -> std::string
            {
                std::string result = "<";
                for (uint32_t lane = 0u; lane < lanes; ++lane)
                {
                    if (lane != 0u)
                    {
                        result += ", ";
                    }
                    result += std::string(scalar) + " " + std::to_string(value);
                }
                return result + ">";
            };
            // Target-neutral saturating intrinsics map to PADDS*/PSUBS*
            // on x86 and SQADD/SQSUB on AArch64, without widened lanes.
            const auto emit_signed_saturation =
                [&](const std::string& lhs, const std::string& rhs,
                    const std::string& narrow_type, const char* suffix,
                    bool addition) -> std::string
            {
                const std::string result = newtemp();
                const std::string intrinsic = std::string("@llvm.s") +
                    (addition ? "add" : "sub") + ".sat." + suffix;
                m_out += "  " + result + " = call " + narrow_type + " " +
                    intrinsic + "(" + narrow_type + " " + lhs + ", " +
                    narrow_type + " " + rhs + ")\n";
                return result;
            };
            switch (sa) {
            case 0: // PADDW
                m_out += "  " + vr + " = add <4 x i32> " + va4 + ", " + vb4 + "\n";
                store_vec4i32(vr); return;
            case 1: // PSUBW
                m_out += "  " + vr + " = sub <4 x i32> " + va4 + ", " + vb4 + "\n";
                store_vec4i32(vr); return;
            case 2: // PCGTW (signed greater-than; true lanes all ones)
            {
                const std::string predicate = newtemp();
                const std::string result = newtemp();
                m_out += "  " + predicate + " = icmp sgt <4 x i32> " +
                         va4 + ", " + vb4 + "\n";
                m_out += "  " + result + " = sext <4 x i1> " +
                         predicate + " to <4 x i32>\n";
                store_vec4i32(result);
                return;
            }
            case 3: // PMAXW (signed)
                m_out += "  " + vr + " = call <4 x i32> @llvm.smax.v4i32(<4 x i32> " + va4 + ", <4 x i32> " + vb4 + ")\n";
                store_vec4i32(vr); return;
            case 4: // PADDH
                m_out += "  " + vr + " = add <8 x i16> " + va8 + ", " + vb8 + "\n";
                store_vec8i16(vr); return;
            case 5: // PSUBH
                m_out += "  " + vr + " = sub <8 x i16> " + va8 + ", " + vb8 + "\n";
                store_vec8i16(vr); return;
            case 6: // PCGTH
            {
                const std::string predicate = newtemp();
                const std::string result = newtemp();
                m_out += "  " + predicate + " = icmp sgt <8 x i16> " +
                         va8 + ", " + vb8 + "\n";
                m_out += "  " + result + " = sext <8 x i1> " +
                         predicate + " to <8 x i16>\n";
                store_vec8i16(result);
                return;
            }
            case 7: // PMAXH
                m_out += "  " + vr + " = call <8 x i16> @llvm.smax.v8i16(<8 x i16> " + va8 + ", <8 x i16> " + vb8 + ")\n";
                store_vec8i16(vr); return;
            case 8: // PADDB
                m_out += "  " + vr + " = add <16 x i8> " + va16 + ", " + vb16 + "\n";
                store_vec16i8(vr); return;
            case 9: // PSUBB
                m_out += "  " + vr + " = sub <16 x i8> " + va16 + ", " + vb16 + "\n";
                store_vec16i8(vr); return;
            case 10: // PCGTB
            {
                const std::string predicate = newtemp();
                const std::string result = newtemp();
                m_out += "  " + predicate + " = icmp sgt <16 x i8> " +
                         va16 + ", " + vb16 + "\n";
                m_out += "  " + result + " = sext <16 x i1> " +
                         predicate + " to <16 x i8>\n";
                store_vec16i8(result);
                return;
            }
            case 16: case 17: // PADDSW/PSUBSW
                store_vec4i32(emit_signed_saturation(
                    va4, vb4, "<4 x i32>", "v4i32", sa == 16u));
                return;
            case 18: // PEXTLW: low-word interleave rt0,rs0,rt1,rs1
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <4 x i32> " +
                         va4 + ", <4 x i32> " + vb4 +
                         ", <4 x i32> <i32 4, i32 0, i32 5, i32 1>\n";
                store_vec4i32(result);
                return;
            }
            case 19: // PPACW: rt even words, then rs even words
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <4 x i32> " +
                         va4 + ", <4 x i32> " + vb4 +
                         ", <4 x i32> <i32 4, i32 6, i32 0, i32 2>\n";
                store_vec4i32(result);
                return;
            }
            case 20: case 21: // PADDSH/PSUBSH
                store_vec8i16(emit_signed_saturation(
                    va8, vb8, "<8 x i16>", "v8i16", sa == 20u));
                return;
            case 22: // PEXTLH: low-halfword interleave
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <8 x i16> " +
                         va8 + ", <8 x i16> " + vb8 +
                         ", <8 x i32> <i32 8, i32 0, i32 9, i32 1, i32 10, i32 2, i32 11, i32 3>\n";
                store_vec8i16(result);
                return;
            }
            case 23: // PPACH: packed even halfwords
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <8 x i16> " +
                         va8 + ", <8 x i16> " + vb8 +
                         ", <8 x i32> <i32 8, i32 10, i32 12, i32 14, i32 0, i32 2, i32 4, i32 6>\n";
                store_vec8i16(result);
                return;
            }
            case 24: case 25: // PADDSB/PSUBSB
                store_vec16i8(emit_signed_saturation(
                    va16, vb16, "<16 x i8>", "v16i8", sa == 24u));
                return;
            case 26: // PEXTLB: low-byte interleave
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <16 x i8> " +
                         va16 + ", <16 x i8> " + vb16 +
                         ", <16 x i32> <i32 16, i32 0, i32 17, i32 1, i32 18, i32 2, i32 19, i32 3, i32 20, i32 4, i32 21, i32 5, i32 22, i32 6, i32 23, i32 7>\n";
                store_vec16i8(result);
                return;
            }
            case 27: // PPACB: rt even bytes, then rs even bytes
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <16 x i8> " +
                         va16 + ", <16 x i8> " + vb16 +
                         ", <16 x i32> <i32 16, i32 18, i32 20, i32 22, i32 24, i32 26, i32 28, i32 30, i32 0, i32 2, i32 4, i32 6, i32 8, i32 10, i32 12, i32 14>\n";
                store_vec16i8(result);
                return;
            }
            case 30: case 31: // PEXT5 / PPAC5, unary pixel conversion
            {
                const bool pack = sa == 31u;
                const uint32_t masks[] = {0x1fu, 0x3e0u, 0x7c00u, 0x8000u};
                const uint32_t shifts[] = {3u, 6u, 9u, 16u};
                std::string combined;
                for (uint32_t component = 0u; component < 4u; ++component)
                {
                    const std::string intermediate = newtemp();
                    const std::string next = newtemp();
                    const std::string shifted = newtemp();
                    const std::string lane_mask = splat("i32", 4u, masks[component]);
                    const std::string lane_shift = splat("i32", 4u, shifts[component]);
                    if (pack)
                    {
                        m_out += "  " + shifted + " = lshr <4 x i32> " + vb4 +
                                 ", " + lane_shift + "\n";
                        m_out += "  " + intermediate + " = and <4 x i32> " +
                                 shifted + ", " + lane_mask + "\n";
                    }
                    else
                    {
                        m_out += "  " + shifted + " = and <4 x i32> " + vb4 +
                                 ", " + lane_mask + "\n";
                        m_out += "  " + intermediate + " = shl <4 x i32> " +
                                 shifted + ", " + lane_shift + "\n";
                    }
                    if (component == 0u)
                    {
                        combined = intermediate;
                    }
                    else
                    {
                        m_out += "  " + next + " = or <4 x i32> " + combined +
                                 ", " + intermediate + "\n";
                        combined = next;
                    }
                }
                store_vec4i32(combined);
                return;
            }
            default:
                // Generic: 32-bit parallel add as fallback
                m_out += "  " + vr + " = add <4 x i32> " + va4 + ", " + vb4 + "\n";
                store_vec4i32(vr); return;
            }
        }
        // MMI2 (0x09): PCPYLD / PAND / PXOR
        if (fn == 0x09) {
            switch (sa) {
            case 0x0e: // PCPYLD: rd[63:0]=rt[63:0], rd[127:64]=rs[63:0]
                store_gpr(ins.rd, b.first, a.first);
                return;
            case 0x12: // PAND
                m_out += "  " + vr + " = and <2 x i64> " + va2 + ", " + vb2 + "\n";
                store_vec2i64(vr); return;
            case 0x13: // PXOR (MMI2 has xor at different place; treat)
                m_out += "  " + vr + " = xor <2 x i64> " + va2 + ", " + vb2 + "\n";
                store_vec2i64(vr); return;
            case 0x14: // spare
                m_out += "  " + vr + " = or <2 x i64> " + va2 + ", " + vb2 + "\n";
                store_vec2i64(vr); return;
            default:
                m_out += "  " + vr + " = and <2 x i64> " + va2 + ", " + vb2 + "\n";
                store_vec2i64(vr); return;
            }
        }
        // MMI1 (0x28): only operations with exact lane semantics are
        // enabled in the decoder. PADDU*/PSUBU* use widened lane arithmetic
        // so saturation is explicit and independent for every element.
        if (fn == 0x28)
        {
            const auto emit_unsigned_sat = [&](const std::string& lhs,
                                               const std::string& rhs,
                                               const char* narrow_type,
                                               const char* suffix,
                                               bool is_add) -> std::string
            {
                const std::string result = newtemp();
                const std::string type = narrow_type;
                const std::string intrinsic = std::string("@llvm.u") +
                    (is_add ? "add" : "sub") + ".sat." + suffix;
                m_out += "  " + result + " = call " + type + " " +
                    intrinsic + "(" + type + " " + lhs + ", " +
                    type + " " + rhs + ")\n";
                return result;
            };

            switch (sa)
            {
            case 0x01: // PABSW: unary rt -> rd; clamp INT_MIN to INT_MAX
            {
                const std::string negative = newtemp();
                const std::string negated = newtemp();
                const std::string absolute = newtemp();
                const std::string is_min = newtemp();
                const std::string result = newtemp();
                m_out += "  " + negative + " = icmp slt <4 x i32> " + vb4 +
                         ", zeroinitializer\n";
                m_out += "  " + negated + " = sub <4 x i32> zeroinitializer, " +
                         vb4 + "\n";
                m_out += "  " + absolute + " = select <4 x i1> " + negative +
                         ", <4 x i32> " + negated + ", <4 x i32> " + vb4 + "\n";
                m_out += "  " + is_min + " = icmp eq <4 x i32> " + vb4 +
                         ", <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>\n";
                m_out += "  " + result + " = select <4 x i1> " + is_min +
                         ", <4 x i32> <i32 2147483647, i32 2147483647, i32 2147483647, i32 2147483647>, <4 x i32> " +
                         absolute + "\n";
                store_vec4i32(result);
                return;
            }
            case 0x05: // PABSH: unary rt -> rd; clamp INT_MIN to INT_MAX
            {
                const std::string wide = newtemp();
                const std::string negative = newtemp();
                const std::string negated = newtemp();
                const std::string absolute = newtemp();
                const std::string is_min = newtemp();
                const std::string saturated = newtemp();
                const std::string result = newtemp();
                m_out += "  " + wide + " = sext <8 x i16> " + vb8 + " to <8 x i32>\n";
                m_out += "  " + negative + " = icmp slt <8 x i32> " + wide +
                         ", zeroinitializer\n";
                m_out += "  " + negated + " = sub <8 x i32> zeroinitializer, " +
                         wide + "\n";
                m_out += "  " + absolute + " = select <8 x i1> " + negative +
                         ", <8 x i32> " + negated + ", <8 x i32> " + wide + "\n";
                m_out += "  " + is_min + " = icmp eq <8 x i32> " + wide +
                         ", <i32 -32768, i32 -32768, i32 -32768, i32 -32768, i32 -32768, i32 -32768, i32 -32768, i32 -32768>\n";
                m_out += "  " + saturated + " = select <8 x i1> " + is_min +
                         ", <8 x i32> <i32 32767, i32 32767, i32 32767, i32 32767, i32 32767, i32 32767, i32 32767, i32 32767>, <8 x i32> " +
                         absolute + "\n";
                m_out += "  " + result + " = trunc <8 x i32> " + saturated +
                         " to <8 x i16>\n";
                store_vec8i16(result);
                return;
            }
            case 0x02: // PCEQW
                m_out += "  " + vr + " = icmp eq <4 x i32> " + va4 + ", " + vb4 + "\n";
                {
                    const std::string result = newtemp();
                    m_out += "  " + result + " = sext <4 x i1> " + vr + " to <4 x i32>\n";
                    store_vec4i32(result);
                }
                return;
            case 0x03: // PMINW (signed)
                {
                    const std::string cmp = newtemp();
                    m_out += "  " + cmp + " = icmp slt <4 x i32> " + va4 + ", " + vb4 + "\n";
                    m_out += "  " + vr + " = select <4 x i1> " + cmp +
                             ", <4 x i32> " + va4 + ", <4 x i32> " + vb4 + "\n";
                    store_vec4i32(vr);
                }
                return;
            case 0x06: // PCEQH
                {
                    const std::string cmp = newtemp();
                    m_out += "  " + cmp + " = icmp eq <8 x i16> " + va8 + ", " + vb8 + "\n";
                    const std::string result = newtemp();
                    m_out += "  " + result + " = sext <8 x i1> " + cmp + " to <8 x i16>\n";
                    store_vec8i16(result);
                }
                return;
            case 0x07: // PMINH (signed)
                {
                    const std::string cmp = newtemp();
                    m_out += "  " + cmp + " = icmp slt <8 x i16> " + va8 + ", " + vb8 + "\n";
                    m_out += "  " + vr + " = select <8 x i1> " + cmp +
                             ", <8 x i16> " + va8 + ", <8 x i16> " + vb8 + "\n";
                    store_vec8i16(vr);
                }
                return;
            case 0x0a: // PCEQB
                {
                    const std::string cmp = newtemp();
                    m_out += "  " + cmp + " = icmp eq <16 x i8> " + va16 + ", " + vb16 + "\n";
                    const std::string result = newtemp();
                    m_out += "  " + result + " = sext <16 x i1> " + cmp + " to <16 x i8>\n";
                    store_vec16i8(result);
                }
                return;
            case 0x04: // PADSBH: subtract low halfwords and add high halfwords.
            {
                const std::string diff = newtemp();
                const std::string sum = newtemp();
                const std::string result = newtemp();
                m_out += "  " + diff + " = sub <8 x i16> " + va8 + ", " + vb8 + "\n";
                m_out += "  " + sum + " = add <8 x i16> " + va8 + ", " + vb8 + "\n";
                m_out += "  " + result + " = shufflevector <8 x i16> " + diff +
                         ", <8 x i16> " + sum +
                         ", <8 x i32> <i32 0, i32 1, i32 2, i32 3, i32 12, i32 13, i32 14, i32 15>\n";
                store_vec8i16(result);
                return;
            }
            case 0x12: // PEXTUW: interleave upper two words from rs and rt.
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <4 x i32> " + va4 +
                         ", <4 x i32> " + vb4 +
                         ", <4 x i32> <i32 6, i32 2, i32 7, i32 3>\n";
                store_vec4i32(result);
                return;
            }
            case 0x16: // PEXTUH: interleave upper four halfwords from rs and rt.
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <8 x i16> " + va8 +
                         ", <8 x i16> " + vb8 +
                         ", <8 x i32> <i32 12, i32 4, i32 13, i32 5, i32 14, i32 6, i32 15, i32 7>\n";
                store_vec8i16(result);
                return;
            }
            case 0x1a: // PEXTUB: interleave upper eight bytes from rs and rt.
            {
                const std::string result = newtemp();
                m_out += "  " + result + " = shufflevector <16 x i8> " + va16 +
                         ", <16 x i8> " + vb16 +
                         ", <16 x i32> <i32 24, i32 8, i32 25, i32 9, i32 26, i32 10, i32 27, i32 11, i32 28, i32 12, i32 29, i32 13, i32 30, i32 14, i32 31, i32 15>\n";
                store_vec16i8(result);
                return;
            }
            case 0x1b: // QFSRV: right funnel shift of {rs,rt} by the SA register.
            {
                const std::string a_vec = build2i64(a.first, a.second);
                const std::string b_vec = build2i64(b.first, b.second);
                const std::string source_a = newtemp();
                const std::string source_b = newtemp();
                const std::string sa_raw = newtemp();
                const std::string sa_masked = newtemp();
                const std::string is_zero = newtemp();
                const std::string sa_safe = newtemp();
                const std::string sa128 = newtemp();
                const std::string inverse = newtemp();
                const std::string upper = newtemp();
                const std::string lower = newtemp();
                const std::string combined = newtemp();
                const std::string result = newtemp();
                const std::string result_lo = newtemp();
                const std::string result_hi_shifted = newtemp();
                const std::string result_hi = newtemp();
                const std::string sa_ptr = state_field(5);

                m_out += "  " + source_a + " = bitcast <2 x i64> " + a_vec + " to i128\n";
                m_out += "  " + source_b + " = bitcast <2 x i64> " + b_vec + " to i128\n";
                m_out += "  " + sa_raw + " = load i32, ptr " + sa_ptr + "\n";
                // MTSAB/MTSAH generate aligned bit counts in 0..120. Keep
                // malformed saved state from producing an out-of-range IR shift.
                m_out += "  " + sa_masked + " = and i32 " + sa_raw + ", 127\n";
                m_out += "  " + is_zero + " = icmp eq i32 " + sa_masked + ", 0\n";
                m_out += "  " + sa_safe + " = select i1 " + is_zero + ", i32 1, i32 " + sa_masked + "\n";
                m_out += "  " + sa128 + " = zext i32 " + sa_safe + " to i128\n";
                m_out += "  " + inverse + " = sub i128 128, " + sa128 + "\n";
                m_out += "  " + upper + " = shl i128 " + source_a + ", " + inverse + "\n";
                m_out += "  " + lower + " = lshr i128 " + source_b + ", " + sa128 + "\n";
                m_out += "  " + combined + " = or i128 " + upper + ", " + lower + "\n";
                m_out += "  " + result + " = select i1 " + is_zero + ", i128 " + source_b + ", i128 " + combined + "\n";
                m_out += "  " + result_lo + " = trunc i128 " + result + " to i64\n";
                m_out += "  " + result_hi_shifted + " = lshr i128 " + result + ", 64\n";
                m_out += "  " + result_hi + " = trunc i128 " + result_hi_shifted + " to i64\n";
                store_gpr(ins.rd, result_lo, result_hi);
                return;
            }
            case 0x10: // PADDUW
                store_vec4i32(emit_unsigned_sat(va4, vb4, "<4 x i32>", "v4i32", true));
                return;
            case 0x11: // PSUBUW
                store_vec4i32(emit_unsigned_sat(va4, vb4, "<4 x i32>", "v4i32", false));
                return;
            case 0x14: // PADDUH
                store_vec8i16(emit_unsigned_sat(va8, vb8, "<8 x i16>", "v8i16", true));
                return;
            case 0x15: // PSUBUH
                store_vec8i16(emit_unsigned_sat(va8, vb8, "<8 x i16>", "v8i16", false));
                return;
            case 0x18: // PADDUB
                store_vec16i8(emit_unsigned_sat(va16, vb16, "<16 x i8>", "v16i8", true));
                return;
            case 0x19: // PSUBUB
                store_vec16i8(emit_unsigned_sat(va16, vb16, "<16 x i8>", "v16i8", false));
                return;
            default:
                // The decoder leaves every other MMI1 sub-op unsupported.
                m_out += "  ; unsupported MMI1 sub-op " + std::to_string(sa) + "\n";
                return;
            }
        }
        // MMI3 (0x29)
        if (fn == 0x29) {
            switch (sa) {
            case 0x0e: // PCPYUD: low64=rs.upper64, high64=rt.upper64
                // Capture both source halves before writing rd, including
                // cases where the destination aliases rs or rt.
                store_gpr(ins.rd, a.second, b.second);
                return;
            case 0x12: // POR
                m_out += "  " + vr + " = or <2 x i64> " + va2 + ", " + vb2 + "\n";
                store_vec2i64(vr); return;
            case 0x13: // PNOR
                {
                    std::string vo = newtemp();
                    m_out += "  " + vo + " = or <2 x i64> " + va2 + ", " + vb2 + "\n";
                    m_out += "  " + vr + " = xor <2 x i64> " + vo + ", <i64 -1, i64 -1>\n";
                }
                store_vec2i64(vr); return;
            case 0x1b: // PCPYH: each doubleword broadcasts its own low halfword
            {
                const std::string low_halfword = newtemp();
                const std::string high_halfword = newtemp();
                const std::string result_lo = newtemp();
                const std::string result_hi = newtemp();
                m_out += "  " + low_halfword + " = and i64 " + b.first + ", 65535\n";
                m_out += "  " + high_halfword + " = and i64 " + b.second + ", 65535\n";
                m_out += "  " + result_lo + " = mul i64 " + low_halfword +
                         ", 281479271743489\n"; // 0x0001000100010001
                m_out += "  " + result_hi + " = mul i64 " + high_halfword +
                         ", 281479271743489\n";
                store_gpr(ins.rd, result_lo, result_hi);
                return;
            }
            default:
                m_out += "  " + vr + " = or <2 x i64> " + va2 + ", " + vb2 + "\n";
                store_vec2i64(vr); return;
            }
        }
    }

    // Legacy enum-based paths (old FUNCT_MMI_* values) + generic fallback
    switch (static_cast<ee::e_ee_opcode>(fn)) {
    case ee::e_ee_opcode::FUNCT_MMI_AND: {
        std::string vr = newtemp();
        m_out += "  " + vr + " = and <2 x i64> " + build2i64(a.first,a.second) + ", " + build2i64(b.first,b.second) + "\n";
        store_vec2i64(vr); break;
    }
    case ee::e_ee_opcode::FUNCT_MMI_OR: {
        std::string vr = newtemp();
        m_out += "  " + vr + " = or <2 x i64> " + build2i64(a.first,a.second) + ", " + build2i64(b.first,b.second) + "\n";
        store_vec2i64(vr); break;
    }
    case ee::e_ee_opcode::FUNCT_MMI_XOR: {
        std::string vr = newtemp();
        m_out += "  " + vr + " = xor <2 x i64> " + build2i64(a.first,a.second) + ", " + build2i64(b.first,b.second) + "\n";
        store_vec2i64(vr); break;
    }
    default: {
        // Safe fallback: copy rs → rd (keeps 128-bit shape)
        store_gpr(ins.rd, a.first, a.second);
        m_out += "  ; mmi funct=0x" + u32hex(fn) + " sa=" + std::to_string(sa) + " fallback move\n";
        break;
    }
    }
}

} // namespace llvm
