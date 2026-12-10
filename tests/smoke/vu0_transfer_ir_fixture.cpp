#include "ee_decoder.h"
#include "ee_instruction.h"
#include "function_analyzer.h"
#include "llvm_context.h"
#include "module_builder.h"
#include "ee_vu0_sync_region.h"
#include "vu0_sync_admission_fixture.h"

#include <initializer_list>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <string>
#include <vector>

namespace
{
constexpr uint32_t ENTRY_PC = 0x00130000u;

uint32_t make_cop2(uint8_t rs, uint8_t rt, uint8_t rd)
{
    return (0x12u << 26) |
           (static_cast<uint32_t>(rs) << 21) |
           (static_cast<uint32_t>(rt) << 16) |
           (static_cast<uint32_t>(rd) << 11);
}

uint32_t make_addiu(uint8_t rs, uint8_t rt, uint16_t immediate)
{
    return (0x09u << 26) |
           (static_cast<uint32_t>(rs) << 21) |
           (static_cast<uint32_t>(rt) << 16) |
           immediate;
}

uint32_t make_beq(uint8_t rs, uint8_t rt, int16_t immediate)
{
    return (0x04u << 26) |
           (static_cast<uint32_t>(rs) << 21) |
           (static_cast<uint32_t>(rt) << 16) |
           static_cast<uint16_t>(immediate);
}

uint32_t make_jr(uint8_t rs)
{
    return (static_cast<uint32_t>(rs) << 21) | 0x08u;
}

uint32_t make_j(uint32_t target)
{
    return (0x02u << 26) | ((target >> 2) & 0x03ffffffu);
}

bool build_words(const std::string& mode, std::vector<uint32_t>& words)
{
    // Synthetic EE load/store fixtures use the same LLVM backend and
    // authentic exception entry helper as the VU0 alignment tests.
    if (mode.rfind("ee_", 0u) == 0u)
    {
        std::string operation = mode.substr(3u);
        if (operation == "sw_trace_context" || operation == "sq_trace_context")
        {
            // Dirty SP before the store; FP is consumed after the cold arm.
            const uint32_t op = operation == "sw_trace_context" ? 0x2bu : 0x1fu;
            const uint32_t store = (op << 26u) | (9u << 21u) | (8u << 16u);
            words = {make_addiu(29u, 29u, -16), store,
                     make_addiu(30u, 10u, 1), make_jr(31u), 0u};
            return true;
        }
        if (operation == "likely_clean_gprs")
        {
            // POR r11,r8,zero commits both halves before BEQL. The
            // taken delay slot reads the already-published SP and
            // changes only r10. Both successor paths return to RA.
            const uint32_t por = (0x1cu << 26u) | (8u << 21u) |
                (11u << 11u) | (0x12u << 6u) | 0x29u;
            const uint32_t beql = (0x14u << 26u) | (9u << 21u) | 3u;
            words = {por, make_addiu(29u, 29u, -16), beql,
                     make_addiu(29u, 10u, 1),
                     make_jr(31u), 0u, make_jr(31u), 0u};
            return true;
        }
        if (operation == "known_aligned" || operation == "known_misaligned" ||
            operation == "partially_aligned")
        {
            // SLL r9,r9,2 (or 1); ADDIU r9,r9,-4; LW r8,4(r9).
            // The value is dynamic, but the alignment can be proven in
            // the first mode. The other modes still use the fault gate.
            const uint32_t sll = (9u << 16u) | (9u << 11u) |
                ((operation == "partially_aligned" ? 1u : 2u) << 6u);
            const uint32_t lw = (0x23u << 26u) | (9u << 21u) | (8u << 16u) |
                (operation == "known_misaligned" ? 5u : 4u);
            words = {sll, make_addiu(9u, 9u, -4), lw};
            return true;
        }
        if (operation == "constant_address" || operation == "constant_misaligned")
        {
            // LUI sign extends; ORI, XORI, ANDI and the signed immediate
            // additions reduce the effective address to a known low word.
            const uint32_t lui = (0x0fu << 26u) | (9u << 16u) | 0xffffu;
            const uint32_t ori = (0x0du << 26u) | (9u << 21u) | (9u << 16u) | 0xfffcu;
            const uint32_t daddiu = (0x19u << 26u) | (9u << 21u) | (9u << 16u) | 0x48u;
            const uint32_t xori = (0x0eu << 26u) | (9u << 21u) | (9u << 16u) | 0x04u;
            const uint32_t andi = (0x0cu << 26u) | (9u << 21u) | (9u << 16u) | 0xffffu;
            const uint32_t lw = (0x23u << 26u) | (9u << 21u) | (8u << 16u) |
                (operation == "constant_misaligned" ? 1u : 0u);
            words = {lui, ori, daddiu, xori, andi, lw};
            return true;
        }
        if (operation == "lw_wrap_positive" || operation == "sw_wrap_negative" ||
            operation == "lw_absolute")
        {
            const bool store = operation == "sw_wrap_negative";
            const uint32_t base = operation == "lw_absolute" ? 0u : 9u;
            const uint16_t offset = store ? 0xfffcu :
                (base == 0u ? 0x40u : 0x44u);
            words = {((store ? 0x2bu : 0x23u) << 26u) |
                     (base << 21u) | (8u << 16u) | offset};
            return true;
        }
        const bool delay = operation.find("_delay") != std::string::npos;
        if (delay)
        {
            operation = operation.substr(0u, operation.find("_delay"));
        }
        static const std::map<std::string, uint32_t> k_load_store_opcodes =
        {
            {"lq", 0x1eu}, {"sq", 0x1fu},
            {"lb", 0x20u}, {"lbu", 0x24u},
            {"lh", 0x21u}, {"lhu", 0x25u}, {"lw", 0x23u},
            {"sb", 0x28u}, {"sh", 0x29u}, {"sw", 0x2bu},
            {"lwc1", 0x31u}, {"ld", 0x37u},
            {"swc1", 0x39u}, {"sd", 0x3fu}
        };
        const bool zero = operation == "lq_zero" || operation == "sq_zero";
        if (zero)
        {
            operation = operation.substr(0u, 2u);
        }
        const auto found = k_load_store_opcodes.find(operation);
        if (found == k_load_store_opcodes.end())
        {
            return false;
        }
        const uint32_t transfer = (found->second << 26u) |
                                  (9u << 21u) | ((zero ? 0u : 8u) << 16u);
        if (delay)
        {
            words = {make_beq(0u, 0u, 1), transfer, make_jr(31u), 0u};
        }
        else
        {
            words = {transfer};
        }
        return true;
    }

    if (mode.rfind("quad_cold_chain_", 0u) == 0u)
    {
        unsigned int count = 0;
        int consumed = 0;
        if (std::sscanf(mode.c_str() + 16u, "%u%n", &count, &consumed) != 1 ||
            mode.size() != 16u + static_cast<size_t>(consumed) ||
            (count != 1u && count != 2u && count != 4u && count != 8u && count != 16u))
        {
            return false;
        }
        for (uint32_t i = 0u; i < count; ++i)
        {
            // SQ r8, offset(r9); alternate with aligned SQC2 VF6.
            const uint32_t opcode = (i & 1u) != 0u ? 0x3eu : 0x1fu;
            const uint32_t source = (i & 1u) != 0u ? 6u : 8u;
            words.push_back((opcode << 26u) | (9u << 21u) | (source << 16u) |
                            (i * 16u));
        }
        return true;
    }

    // The same real LLVM builder emits quadword VU0 memory transfers.
    // Use them to check alignment faults and immutable VF00 end-to-end.
    if (mode.rfind("lqc2_vf", 0u) == 0u ||
        mode.rfind("sqc2_vf", 0u) == 0u)
    {
        const bool load = mode.rfind("lqc2", 0u) == 0u;
        const uint32_t vec = mode.find("_vf0") != std::string::npos
            ? 0u : 6u;
        const uint32_t op = load ? 0x36u : 0x3eu;
        const uint32_t transfer = (op << 26u) | (9u << 21u) |
            (vec << 16u); // base r9, vector vf0/vf6, offset zero
        if (mode.find("_delay") != std::string::npos)
        {
            words = {
                make_beq(0, 0, 1),
                transfer,
                make_jr(31),
                0u
            };
        }
        else
        {
            words = {transfer};
        }
        return true;
    }

    if (mode == "bc2_f_delay" || mode == "bc2_t_delay" ||
        mode == "bc2_fl_annul" || mode == "bc2_tl_delay")
    {
        const uint8_t branch_kind = mode == "bc2_f_delay" ? 0
            : mode == "bc2_t_delay" ? 1
            : mode == "bc2_fl_annul" ? 2 : 3;
        const uint32_t branch =
            (0x12u << 26) | (0x08u << 21) |
            (static_cast<uint32_t>(branch_kind) << 16) | 4u;
        words = {
            branch,
            make_addiu(0, 8, 0xaaaa), // delay slot: visible only when executed
            make_addiu(0, 9, 0x1111), // fallthrough
            make_j(0x00140000u),      // leave the fixture after fallthrough
            0u,
            make_addiu(0, 10, 0x2222), // taken target
            make_jr(31),
            0u
        };
        return true;
    }

    const auto vu_macro = [](uint32_t op, uint32_t mask, uint32_t fs, uint32_t ft, uint32_t fd)
    {
        return 0x4a000000u | (mask << 21u) | (ft << 16u) | (fs << 11u) | (fd << 6u) | op;
    };
    const auto vu_special = [&](uint32_t op, uint32_t mask, uint32_t fs, uint32_t ft)
    {
        return vu_macro(0x3cu | (op & 3u), mask, fs, ft, op >> 2u);
    };
    // Exact comparison fixture: encode a single raw COP2 macro word.
    // The decoder and production emitter still validate the instruction.
    if (mode.rfind("ir_vcmp_", 0u) == 0u)
    {
        unsigned int word = 0;
        int consumed = 0;
        if (std::sscanf(mode.c_str() + 8u, "%8x%n", &word, &consumed) != 1 ||
            consumed != 8 || mode.size() != 16u ||
            (word >> 25u) != (0x4au >> 1u))
        {
            return false;
        }
        words = {static_cast<uint32_t>(word)};
        return true;
    }
    if (mode == "ir_arithmetic_combined")
    {
        const auto cop1 = [](uint32_t op, uint32_t fd)
        {
            return (0x11u << 26u) | (0x10u << 21u) | (2u << 16u) |
                (1u << 11u) | (fd << 6u) | op;
        };
        words = {cop1(0x00u, 3u), cop1(0x01u, 4u), cop1(0x02u, 5u),
            cop1(0x03u, 6u), cop1(0x04u, 7u), cop1(0x16u, 8u),
            cop1(0x1au, 0u), cop1(0x1cu, 9u), cop1(0x1du, 10u),
            vu_macro(0x28u, 15u, 1u, 2u, 3u),
            vu_macro(0x2cu, 10u, 1u, 2u, 4u),
            vu_special(0x2au, 15u, 1u, 2u),
            vu_macro(0x29u, 15u, 1u, 2u, 5u),
            vu_macro(0x2du, 8u, 1u, 2u, 6u),
            vu_special(0x10u, 15u, 1u, 7u),
            vu_special(0x14u, 10u, 7u, 8u),
            make_jr(31u), 0u};
        return true;
    }
    if (mode == "ir_vitof" || mode == "ir_vftoi" || mode == "ir_vclip" ||
        mode == "ir_vabs" || mode == "ir_vmove_mask" || mode == "ir_vmr32_alias")
    {
        const uint32_t op = mode == "ir_vitof" ? 0x10u : mode == "ir_vftoi" ? 0x14u :
                            mode == "ir_vclip" ? 0x1fu : mode == "ir_vabs" ? 0x1du :
                            mode == "ir_vmove_mask" ? 0x30u : 0x31u;
        const uint32_t mask = mode == "ir_vmove_mask" ? 10u : 15u;
        const uint32_t ft = mode == "ir_vmr32_alias" ? 1u : 2u;
        words = {vu_special(op, mask, 1u, ft)};
        return true;
    }
    if (mode == "ir_vmul_x" || mode == "ir_vmul_empty")
    {
        words = {vu_macro(0x2au, mode == "ir_vmul_x" ? 8u : 0u, 1u, 2u, 3u)};
        return true;
    }
    if (mode == "ir_vmul" || mode == "ir_vadd" || mode == "ir_vmula_madd" ||
        mode == "ir_vdiv_wait" || mode == "ir_vsqrt_wait")
    {
        if (mode == "ir_vmul") { words = {vu_macro(0x2au, 15u, 1u, 2u, 3u)}; }
        else if (mode == "ir_vadd") { words = {vu_macro(0x28u, 15u, 1u, 2u, 1u)}; }
        else if (mode == "ir_vmula_madd")
        {
            words = {vu_special(0x2au, 8u, 1u, 2u), vu_macro(0x29u, 8u, 1u, 4u, 3u)};
        }
        else
        {
            words = {vu_special(mode == "ir_vdiv_wait" ? 0x38u : 0x39u, 0u, 1u, 2u),
                     vu_special(0x3bu, 0u, 0u, 0u)};
        }
        return true;
    }

    // Raw transfer encoding: the real decoder still validates every word.
    if (mode.rfind("transfer_", 0u) == 0u)
    {
        unsigned int word = 0;
        int consumed = 0;
        if (std::sscanf(mode.c_str() + 9u, "%8x%n", &word, &consumed) != 1 ||
            consumed != 8 || mode.size() != 17u || (word >> 26u) != 0x12u)
        {
            return false;
        }
        const uint32_t rs = (word >> 21u) & 31u;
        if (rs != 1u && rs != 2u && rs != 5u && rs != 6u)
        {
            return false;
        }
        words = {static_cast<uint32_t>(word)};
        return true;
    }

    if (mode.rfind("sync_fmac_chain_", 0u) == 0u)
    {
        unsigned int count = 0u;
        int consumed = 0;
        if (std::sscanf(mode.c_str() + 16u, "%u%n", &count, &consumed) != 1 ||
            mode.size() != 16u + static_cast<std::size_t>(consumed) ||
            (count != 2u && count != 4u && count != 8u && count != 16u && count != 32u))
        {
            return false;
        }
        for (uint32_t i = 0u; i < count; ++i)
        {
            switch (i % 8u)
            {
            case 0u: words.push_back(vu_macro(0x28u, 15u, 1u, 2u, 3u)); break;
            case 1u: words.push_back(vu_special(0x2au, 10u, 3u, 2u)); break;
            case 2u: words.push_back(vu_macro(0x09u, 15u, 3u, 2u, 3u)); break;
            case 3u: words.push_back(vu_macro(0x2du, 8u, 3u, 1u, 4u)); break;
            case 4u: words.push_back(vu_macro(0x2au, 0u, 4u, 2u, 0u)); break;
            case 5u: words.push_back(vu_macro(0x2cu, 5u, 4u, 3u, 1u)); break;
            case 6u: words.push_back(vu_special(0x28u, 15u, 1u, 4u)); break;
            default: words.push_back(vu_macro(0x18u, 15u, 1u, 4u, 2u)); break;
            }
        }
        return true;
    }

    if (mode == "cold_vu0_mixed")
    {
        // Include two failure edges at one indexed instruction PC and
        // the existing generic control-register helper failure edge.
        words = {make_cop2(1u, 8u, 6u),
                 vu_special(0x34u, 15u, 1u, 3u),
                 make_cop2(6u, 9u, 16u)};
        return true;
    }
    if (mode.rfind("cold_vu0_chain_", 0u) == 0u)
    {
        unsigned int count = 0;
        int consumed = 0;
        if (std::sscanf(mode.c_str() + 15u, "%u%n", &count, &consumed) != 1 ||
            mode.size() != 15u + static_cast<size_t>(consumed) ||
            (count != 1u && count != 2u && count != 4u && count != 8u && count != 16u))
        {
            return false;
        }
        for (uint32_t i = 0u; i < count; ++i)
        {
            switch (i % 4u)
            {
            case 0u: words.push_back(make_cop2(1u, 8u, 6u) | (i & 1u)); break;
            case 1u: words.push_back(make_cop2(5u, 8u, 7u) | (i & 1u)); break;
            case 2u: words.push_back(make_cop2(2u, 9u, 6u) | (i & 1u)); break;
            default: words.push_back(make_cop2(6u, 9u, 7u) | (i & 1u)); break;
            }
        }
        return true;
    }

    uint8_t cop2_rs = 0;
    if (mode.rfind("qmfc2", 0) == 0)
        cop2_rs = 0x01;
    else if (mode.rfind("cfc2", 0) == 0)
        cop2_rs = 0x02;
    else if (mode.rfind("qmtc2", 0) == 0)
        cop2_rs = 0x05;
    else if (mode.rfind("ctc2", 0) == 0)
        cop2_rs = 0x06;
    else
        return false;

    uint8_t vu_index = 6;
    if (mode == "qmfc2_vf0" || mode == "qmtc2_vf0")
        vu_index = 0;
    else if (mode == "cfc2_r" || mode == "ctc2_r")
        vu_index = 20;
    else if (mode == "ctc2_fbrst")
        vu_index = 28;
    else if (mode == "ctc2_cmsar1")
        vu_index = 31;

    const bool interlocked = mode.find("_i") != std::string::npos;
    const uint32_t transfer = make_cop2(cop2_rs, 8, vu_index) |
        (interlocked ? 1u : 0u);
    if (mode == "qmfc2" || mode == "qmtc2" ||
        mode == "cfc2" || mode == "ctc2" ||
        mode == "qmfc2_vf0" || mode == "qmtc2_vf0" ||
        mode == "cfc2_r" || mode == "ctc2_r" ||
        mode == "ctc2_fbrst" || mode == "ctc2_cmsar1" ||
        mode == "qmfc2_i" || mode == "qmtc2_i" ||
        mode == "cfc2_i" || mode == "ctc2_i")
    {
        words = {transfer};
        return true;
    }

    if (mode == "qmfc2_delay" || mode == "qmtc2_delay" ||
        mode == "cfc2_delay" || mode == "ctc2_delay" ||
        mode == "qmfc2_i_delay" || mode == "qmtc2_i_delay" ||
        mode == "cfc2_i_delay" || mode == "ctc2_i_delay")
    {
        words = {
            make_beq(0, 0, 1), // target is the instruction after the delay slot
            transfer,
            make_jr(31),
            0u
        };
        return true;
    }

    if (mode == "qmtc2_after_addiu" || mode == "ctc2_after_addiu")
    {
        words = {
            make_addiu(0, 8, 0x1234),
            transfer
        };
        return true;
    }

    if (mode == "cfc2_then_addiu")
    {
        words = {
            make_cop2(0x02, 9, 6), // CFC2 r9, VI6
            make_addiu(9, 10, 1)  // consumes the value written by the helper
        };
        return true;
    }

    return false;
}
bool qualify_sync_region_candidates()
{
    using llvm::find_vu0_sync_region_candidates;
    using llvm::is_vu0_sync_region_instruction;
    const auto macro = [](uint32_t code)
    {
        return (0x12u << 26u) | (31u << 21u) | (2u << 16u) |
            (3u << 11u) | (4u << 6u) | code;
    };
    const auto check = [](const std::vector<ee::s_ee_instruction>& block,
        std::initializer_list<llvm::s_vu0_sync_region_candidate> expected)
    {
        const auto actual = find_vu0_sync_region_candidates(block);
        if (actual.size() != expected.size())
        {
            return false;
        }
        std::size_t i = 0u;
        for (const auto& region : expected)
        {
            if (actual[i].m_begin != region.m_begin ||
                actual[i].m_end != region.m_end)
            {
                return false;
            }
            ++i;
        }
        return true;
    };
    const auto decode_words = [](std::initializer_list<uint32_t> words)
    {
        std::vector<ee::s_ee_instruction> block;
        for (const uint32_t word : words)
        {
            block.push_back(ee::decode(ENTRY_PC +
                static_cast<uint32_t>(block.size() * 4u), word));
        }
        return block;
    };
    const uint32_t add = macro(0x28u);
    const uint32_t mul = macro(0x2au);
    const uint32_t madd_bc = macro(0x08u);
    const uint32_t add_q = macro(0x20u);
    const uint32_t ctc = make_cop2(6u, 8u, 31u);
    const uint32_t launch = macro(0x38u);
    const uint32_t load = (0x36u << 26u) | (8u << 21u) | (2u << 16u);
    const uint32_t branch = make_beq(8u, 9u, 1);
    bool ok = check({}, {}) &&
        check(decode_words({add}), {}) &&
        check(decode_words({add, mul, madd_bc}), {{0u, 3u}}) &&
        check(decode_words({add, mul, add_q, add, mul}), {{0u, 2u}, {3u, 5u}}) &&
        check(decode_words({add, mul, ctc, add, mul}), {{0u, 2u}, {3u, 5u}}) &&
        check(decode_words({add, mul, launch, add, mul}), {{0u, 2u}, {3u, 5u}}) &&
        check(decode_words({add, mul, load, add, mul}), {{0u, 2u}, {3u, 5u}}) &&
        check(decode_words({add, mul, branch, add}), {{0u, 2u}}) &&
        check(decode_words({add, branch, mul}), {}) &&
        check(decode_words({add, make_jr(31u), mul}), {}) &&
        check(decode_words({add, 0u, mul}), {});
    auto gap = decode_words({add, mul});
    gap[1].pc += 4u;
    ok = ok && check(gap, {});
    gap[1].pc = gap[0].pc;
    ok = ok && check(gap, {});
    gap[0].pc = 0xfffffffcu;
    gap[1].pc = 0u;
    ok = ok && check(gap, {});
    auto invalid = decode_words({add, mul, add});
    invalid[1].valid = ee::e_ee_valid::UNSUPPORTED;
    ok = ok && check(invalid, {});
    invalid = decode_words({add, mul});
    invalid[1].rs = 0u;
    ok = ok && check(invalid, {});
    invalid = decode_words({add, mul});
    invalid[1].annulled = true;
    ok = ok && check(invalid, {});
    // Each separately entered block starts without a predecessor fact.
    ok = ok && check(decode_words({add}), {}) &&
        check(decode_words({mul}), {});
    // Independently enumerate the selected ordinary and secondary FMAC
    // encoding classes. Use the actual decoder validity as an additional
    // prerequisite, not a replacement for the independent opcode set.
    std::size_t checked = 0u;
    std::size_t admitted = 0u;
    for (uint32_t special = 0u; special < 2u; ++special)
    {
        const uint32_t limit = special != 0u ? 128u : 60u;
        for (uint32_t code = 0u; code < limit; ++code)
        {
            const uint32_t word = special != 0u
                ? ((0x12u << 26u) | (31u << 21u) | (2u << 16u) |
                   (3u << 11u) | ((code & 0x7cu) << 4u) |
                   0x3cu | (code & 3u))
                : macro(code);
            const auto ins = ee::decode(ENTRY_PC, word);
            const bool selected = code < 0x10u ||
                (code >= 0x18u && code <= 0x1bu) ||
                code == 0x28u || code == 0x29u || code == 0x2au ||
                code == 0x2cu || code == 0x2du;
            const bool expected = selected &&
                ins.valid == ee::e_ee_valid::VALID &&
                ins.flow == ee::e_ee_flow::FLOW_NONE;
            const bool actual = is_vu0_sync_region_instruction(ins);
            ok = ok && (actual == expected);
            ++checked;
            admitted += actual ? 1u : 0u;
        }
    }
    std::printf("COP2 region discovery: %zu encodings checked, %zu candidates; %s\n",
        checked, admitted, ok ? "passed" : "failed");
    return ok && admitted != 0u;
}

bool qualify_sync_region_cfg()
{
    using t_region = std::pair<uint32_t, uint32_t>;
    const auto macro = [](uint32_t code)
    {
        return (0x12u << 26u) | (31u << 21u) | (2u << 16u) |
            (3u << 11u) | (4u << 6u) | code;
    };
    const uint32_t add = macro(0x28u);
    const uint32_t mul = macro(0x2au);
    const uint32_t madd = macro(0x08u);
    const uint32_t ret = make_jr(31u);
    const auto qualify = [](const char* name,
        std::initializer_list<uint32_t> words,
        std::initializer_list<t_region> expected_indices)
    {
        std::map<uint32_t, ee::s_ee_instruction> insn_map;
        uint32_t pc = ENTRY_PC;
        for (const uint32_t word : words)
        {
            const auto ins = ee::decode(pc, word);
            if (ins.valid != ee::e_ee_valid::VALID)
            {
                std::fprintf(stderr, "%s: invalid instruction at %08x\n", name, pc);
                return false;
            }
            insn_map.emplace(pc, ins);
            pc += 4u;
        }
        ee::function_analyzer analyzer;
        const auto functions = analyzer.analyze(insn_map, {ENTRY_PC});
        if (functions.size() != 1u || functions[0].blocks.empty())
        {
            return false;
        }
        const auto& fn = functions[0];
        std::set<t_region> expected;
        for (const auto& indices : expected_indices)
        {
            expected.emplace(ENTRY_PC + indices.first * 4u,
                             ENTRY_PC + indices.second * 4u);
        }
        std::set<t_region> actual;
        for (const auto& bb : fn.blocks)
        {
            // Match the production CFG builder's actual instruction span,
            // not a manually guessed block split or linear image scan.
            std::vector<ee::s_ee_instruction> block;
            for (uint32_t at = bb.start_pc; at < bb.end_pc; at += 4u)
            {
                const auto it = insn_map.find(at);
                if (it != insn_map.end())
                {
                    block.push_back(it->second);
                }
            }
            for (const auto& region : llvm::find_vu0_sync_region_candidates(block))
            {
                if (region.m_begin >= region.m_end ||
                    region.m_end > block.size() ||
                    !actual.emplace(block[region.m_begin].pc,
                                    block[region.m_end - 1u].pc).second)
                {
                    return false;
                }
            }
        }
        if (actual != expected)
        {
            std::fprintf(stderr, "%s: CFG candidate ranges differ\n", name);
            for (const auto& range : actual)
            {
                std::fprintf(stderr, "  actual %08x..%08x\n",
                             range.first, range.second);
            }
            return false;
        }

        // Raw production IR: every basic block has a host resume switch
        // entry. All selected instructions still call the normal FMAC
        // helper, and every emitted specialization retains its sync.
        llvm::llvm_context context("vu0_sync_cfg");
        llvm::module_builder builder(context);
        builder.emit_function_cfg(fn, insn_map, "guest_vu0_sync_cfg");
        const std::string& ir = context.ir();
        const std::size_t switch_at = ir.find("label %dispatch_unknown [");
        const std::size_t switch_end = ir.find("  ]", switch_at);
        if (switch_at == std::string::npos || switch_end == std::string::npos)
        {
            return false;
        }
        const std::string entries = ir.substr(switch_at, switch_end - switch_at);
        for (const auto& bb : fn.blocks)
        {
            if (entries.find("i32 " + std::to_string(bb.start_pc) + ", label %") ==
                std::string::npos)
            {
                std::fprintf(stderr, "%s: missing resume entry\n", name);
                return false;
            }
        }
        const std::string call = "call i32 @ee_vu0_ir_fmac_s";
        for (const auto& region : actual)
        {
            for (uint32_t at = region.first; at <= region.second; at += 4u)
            {
                const std::string args = "(ptr %cpu, ptr %rt, i32 " +
                    std::to_string(at) + ", i32 ";
                bool found = false;
                for (std::size_t pos = ir.find(call); pos != std::string::npos;
                     pos = ir.find(call, pos + call.size()))
                {
                    const auto end = ir.find('\n', pos);
                    if (ir.substr(pos, end - pos).find(args) != std::string::npos)
                    {
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    std::fprintf(stderr, "%s: missing FMAC call at %08x\n", name, at);
                    return false;
                }
            }
        }
        const std::string definition = "define internal i32 @ee_vu0_ir_fmac_s";
        std::size_t helpers = 0u;
        for (std::size_t pos = ir.find(definition); pos != std::string::npos;
             pos = ir.find(definition, pos + definition.size()))
        {
            const auto end = ir.find("\n}\n", pos);
            if (end == std::string::npos ||
                ir.substr(pos, end - pos).find(
                    "call ptr @ee_vu0_ir_sync(ptr %cpu, ptr %rt, i32 %pc)") ==
                    std::string::npos)
            {
                return false;
            }
            ++helpers;
        }
        std::printf("COP2 CFG %s: %zu blocks, %zu regions, %zu synchronized helpers\n",
                    name, fn.blocks.size(), actual.size(), helpers);
        return helpers != 0u;
    };

    const uint32_t likely = (0x14u << 26u) | (8u << 21u) |
        (9u << 16u) | 2u;
    return qualify("straight", {add, mul, madd, ret, 0u}, {{0u, 2u}}) &&
        qualify("likely_slot", {add, mul, likely, add, mul, add, mul, ret, 0u},
                {{0u, 1u}, {5u, 6u}}) &&
        qualify("backedge", {add, mul, make_beq(8u, 9u, -2), add, ret, 0u}, {}) &&
        qualify("join", {make_beq(8u, 9u, 3), add, add, mul, add, mul, ret, 0u},
                {{2u, 3u}, {4u, 5u}});
}

}

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--qualify-sync-regions") == 0)
    {
        const bool regions = qualify_sync_region_candidates();
        const bool cfg = qualify_sync_region_cfg();
        const bool admission = qualify_vu0_sync_admission();
        return regions && cfg && admission ? 0 : 1;
    }
    if (argc != 3)
    {
        std::fprintf(stderr,
                     "usage: ee_vu0_transfer_ir_fixture output.ll mode\n");
        return 2;
    }

    const std::string mode = argv[2];
    std::vector<uint32_t> words;
    if (!build_words(mode, words))
    {
        std::fprintf(stderr, "unknown VU0 transfer mode: %s\n", argv[2]);
        return 2;
    }

    std::map<uint32_t, ee::s_ee_instruction> insn_map;
    for (size_t i = 0; i < words.size(); ++i)
    {
        const uint32_t pc = ENTRY_PC + static_cast<uint32_t>(i * 4);
        const ee::s_ee_instruction ins = ee::decode(pc, words[i]);
        if (ins.valid != ee::e_ee_valid::VALID)
        {
            std::fprintf(stderr,
                         "VU0 fixture instruction at 0x%08x is not VALID: %s\n",
                         pc, ins.mnemonic);
            return 3;
        }
        insn_map.emplace(pc, ins);
    }

    ee::function_analyzer analyzer;
    const auto functions = analyzer.analyze(insn_map, {ENTRY_PC});
    if (functions.size() != 1 || functions[0].blocks.empty())
    {
        std::fprintf(stderr, "VU0 transfer fixture CFG analysis failed\n");
        return 4;
    }

    llvm::llvm_context context("ee_vu0_transfer_test");
    llvm::module_builder builder(context);
    builder.emit_function_cfg(functions[0], insn_map,
                              "guest_vu0_transfer_test");

    if (!context.write_ir_to_file(argv[1]))
    {
        std::fprintf(stderr, "failed to write LLVM fixture to %s\n", argv[1]);
        return 5;
    }

    return 0;
}
