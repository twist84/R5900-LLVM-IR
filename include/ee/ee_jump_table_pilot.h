#pragma once
#include "elf_loader.h"
#include "ee_decoder.h"
#include <array>
#include <map>
#include <set>

namespace ee
{
using t_jump_edges = std::map<uint32_t, std::set<uint32_t>>;

// File-backed, unambiguous words only. Table values are hints, not constants.
inline bool pilot_read(const elf_loader& loader, uint32_t pc, bool code, uint32_t& word)
{
    const elf_loader::load_segment* found = nullptr;
    for (const auto& s : loader.segments())
    {
        const uint64_t end = uint64_t(pc) + 4u;
        if (pc < uint64_t(s.vaddr) + s.memsz && end > s.vaddr)
        {
            if (found || pc < s.vaddr || end > uint64_t(s.vaddr) + s.filesz ||
                (code && !s.executable))
            {
                return false;
            }
            found = &s;
        }
    }
    return found && (pc & 3u) == 0u && loader.read32_at(pc, &word);
}

inline std::set<uint32_t> bounded_jump_targets(const elf_loader& loader, uint32_t pc)
{
    std::array<uint32_t, 10> w{};
    if (pc > 0xffffffd8u) return {};
    for (size_t i = 0; i < w.size(); ++i)
    {
        if (!pilot_read(loader, pc + uint32_t(i * 4), true, w[i])) return {};
    }
    const uint32_t index = (w[0] >> 21) & 31u, pred = (w[0] >> 16) & 31u;
    const uint32_t count = w[0] & 0xffffu, base = (w[3] >> 16) & 31u;
    if (w[0] >> 26 != 11u || !count || count > 256u || !index || !pred || !base ||
        index == pred || index == base || pred == base ||
        w[1] >> 16 != (4u << 10 | pred << 5) || w[3] >> 21 != 15u << 5 ||
        w[4] != (index << 16 | index << 11 | 2u << 6) ||
        w[5] >> 16 != (9u << 10 | base << 5 | base) ||
        (w[6] != (base << 21 | index << 16 | index << 11 | 0x21u) &&
         w[6] != (index << 21 | base << 16 | index << 11 | 0x21u)) ||
        w[7] != (35u << 26 | index << 21 | index << 16) ||
        w[8] != (index << 21 | 8u) || w[9]) return {};
    if (w[2])
    {
        const uint32_t rd = (w[2] >> 11) & 31u, op = w[2] & 63u;
        if (w[2] >> 26 || (w[2] & 0x7c0u) ||
            (op != 0x21u && op != 0x25u && op != 0x2du) ||
            !rd || rd == index || rd == pred || rd == base ||
            (((w[2] >> 21) & 31u) && ((w[2] >> 16) & 31u))) return {};
    }
    const auto low = [](uint32_t w) -> int64_t
    {
        return int64_t(w & 0xffffu) - ((w & 0x8000u) ? 65536 : 0);
    };
    const int64_t fallback = int64_t(pc) + 8 + 4 * low(w[1]);
    const int64_t table = int64_t(w[3] & 0xffffu) * 65536 + low(w[5]);
    uint32_t scratch = 0;
    if (fallback < 0 || fallback > 0xfffffffcu || table < 0 ||
        table + 4 * count > 0x100000000ll ||
        !pilot_read(loader, uint32_t(fallback), true, scratch)) return {};
    std::set<uint32_t> targets;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t target = 0;
        if (!pilot_read(loader, uint32_t(table + 4 * i), false, target) ||
            !pilot_read(loader, target, true, scratch) ||
            decode(target, scratch).valid == e_ee_valid::INVALID) return {};
        targets.insert(target);
    }
    return targets;
}

inline std::set<uint32_t> bounded_indexed_offset_jump_targets(
    const elf_loader& loader, uint32_t pc)
{
    std::array<uint32_t, 8> w{};
    if (pc > 0xffffffe0u) return {};
    for (size_t i = 0; i < w.size(); ++i)
    {
        if (!pilot_read(loader, pc + uint32_t(i * 4), true, w[i])) return {};
    }

    const uint32_t index = (w[0] >> 21) & 31u;
    const uint32_t predicate = (w[0] >> 16) & 31u;
    const uint32_t count = w[0] & 0xffffu;
    const uint32_t scaled = (w[2] >> 11) & 31u;
    const uint32_t base = (w[3] >> 16) & 31u;
    const uint32_t target = (w[5] >> 16) & 31u;
    const uint32_t addu_rs = (w[4] >> 21) & 31u;
    const uint32_t addu_rt = (w[4] >> 16) & 31u;

    if (w[0] >> 26 != 11u || !index || !predicate || !count || count > 256u ||
        w[1] >> 26 != 4u || ((w[1] >> 21) & 31u) != predicate ||
        ((w[1] >> 16) & 31u) != 0u ||
        w[2] != (index << 16 | scaled << 11 | 2u << 6) ||
        !scaled || w[3] >> 26 != 15u || ((w[3] >> 21) & 31u) != 0u ||
        !base || base == scaled ||
        w[4] >> 26 != 0u || (w[4] & 0x7c0u) != 0u ||
        (w[4] & 63u) != 0x21u ||
        ((w[4] >> 11) & 31u) != base ||
        !((addu_rs == base && addu_rt == scaled) ||
          (addu_rs == scaled && addu_rt == base)) ||
        w[5] >> 26 != 35u || ((w[5] >> 21) & 31u) != base ||
        !target || w[6] != (target << 21 | 8u) || w[7] != 0u)
    {
        return {};
    }

    const auto low = [](uint32_t word) -> int64_t
    {
        return int64_t(word & 0xffffu) - ((word & 0x8000u) ? 65536 : 0);
    };
    const int64_t fallback = int64_t(pc) + 8 + 4 * low(w[1]);
    const int64_t table = int64_t(w[3] & 0xffffu) * 65536 + low(w[5]);
    uint32_t scratch = 0;
    if (fallback < 0 || fallback > 0xfffffffcu || table < 0 ||
        table + 4 * count > 0x100000000ll ||
        !pilot_read(loader, uint32_t(fallback), true, scratch))
    {
        return {};
    }

    std::set<uint32_t> targets;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t case_target = 0;
        if (!pilot_read(loader, uint32_t(table + 4 * i), false, case_target) ||
            !pilot_read(loader, case_target, true, scratch) ||
            decode(case_target, scratch).valid == e_ee_valid::INVALID)
        {
            return {};
        }
        targets.insert(case_target);
    }
    return targets;
}

inline bool pilot_delay_slot_preserves_index(uint32_t word, uint32_t index)
{
    if (word == 0u)
    {
        return true;
    }

    const uint32_t opcode = word >> 26;
    if (opcode == 1u || (opcode >= 2u && opcode <= 7u) ||
        (opcode >= 20u && opcode <= 23u))
    {
        return false;
    }

    if (opcode == 0u)
    {
        const uint32_t funct = word & 63u;
        switch (funct)
        {
        case 0x00u: case 0x02u: case 0x03u: case 0x04u: case 0x06u:
        case 0x07u: case 0x0au: case 0x0bu: case 0x20u: case 0x21u:
        case 0x22u: case 0x23u: case 0x24u: case 0x25u: case 0x26u:
        case 0x27u: case 0x2au: case 0x2bu: case 0x2cu: case 0x2du:
        case 0x2eu: case 0x2fu:
            return ((word >> 11) & 31u) != index;
        default:
            return false;
        }
    }

    if ((opcode >= 8u && opcode <= 15u) ||
        (opcode >= 32u && opcode <= 38u) ||
        (opcode >= 48u && opcode <= 55u))
    {
        return ((word >> 16) & 31u) != index;
    }

    if (opcode >= 40u && opcode <= 47u)
    {
        return true;
    }

    if (opcode >= 16u && opcode <= 18u)
    {
        const uint32_t cop_rs = (word >> 21) & 31u;
        if (cop_rs == 8u)
        {
            return false;
        }
        if (cop_rs == 0u || cop_rs == 2u)
        {
            return ((word >> 16) & 31u) != index;
        }
        return true;
    }

    return false;
}

inline std::set<uint32_t> bounded_post_delay_indexed_offset_jump_targets(
    const elf_loader& loader, uint32_t pc)
{
    std::array<uint32_t, 9> w{};
    if (pc > 0xffffffdcu) return {};
    for (size_t i = 0; i < w.size(); ++i)
    {
        if (!pilot_read(loader, pc + uint32_t(i * 4), true, w[i])) return {};
    }

    const uint32_t index = (w[0] >> 21) & 31u;
    const uint32_t predicate = (w[0] >> 16) & 31u;
    const uint32_t count = w[0] & 0xffffu;
    const uint32_t scaled = (w[3] >> 11) & 31u;
    const uint32_t base = (w[4] >> 16) & 31u;
    const uint32_t address = (w[5] >> 11) & 31u;
    const uint32_t target = (w[6] >> 16) & 31u;
    const uint32_t add_rs = (w[5] >> 21) & 31u;
    const uint32_t add_rt = (w[5] >> 16) & 31u;
    const uint32_t branch_opcode = w[1] >> 26;

    if (w[0] >> 26 != 11u || !index || !predicate || index == predicate ||
        !count || count > 256u ||
        (branch_opcode != 4u && branch_opcode != 20u) ||
        ((w[1] >> 21) & 31u) != predicate ||
        ((w[1] >> 16) & 31u) != 0u ||
        !pilot_delay_slot_preserves_index(w[2], index) ||
        w[3] >> 26 != 0u || ((w[3] >> 21) & 31u) != 0u ||
        ((w[3] >> 16) & 31u) != index || ((w[3] >> 6) & 31u) != 2u ||
        (w[3] & 63u) != 0u || !scaled ||
        w[4] >> 26 != 15u || ((w[4] >> 21) & 31u) != 0u || !base ||
        base == index || base == scaled ||
        w[5] >> 26 != 0u || (w[5] & 0x7c0u) != 0u ||
        (w[5] & 63u) != 0x21u || !address ||
        !((add_rs == base && add_rt == scaled) ||
          (add_rs == scaled && add_rt == base)) ||
        w[6] >> 26 != 35u || ((w[6] >> 21) & 31u) != address || !target ||
        w[7] != (target << 21 | 8u) || w[8] != 0u)
    {
        return {};
    }

    const auto low = [](uint32_t word) -> int64_t
    {
        return int64_t(word & 0xffffu) - ((word & 0x8000u) ? 65536 : 0);
    };
    const int64_t fallback = int64_t(pc) + 8 + 4 * low(w[1]);
    const int64_t table = int64_t(w[4] & 0xffffu) * 65536 + low(w[6]);
    uint32_t scratch = 0;
    if (fallback < 0 || fallback > 0xfffffffcu || table < 0 ||
        table + 4 * count > 0x100000000ll ||
        !pilot_read(loader, uint32_t(fallback), true, scratch))
    {
        return {};
    }

    std::set<uint32_t> targets;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t case_target = 0;
        if (!pilot_read(loader, uint32_t(table + 4 * i), false, case_target) ||
            !pilot_read(loader, case_target, true, scratch) ||
            decode(case_target, scratch).valid == e_ee_valid::INVALID)
        {
            return {};
        }
        targets.insert(case_target);
    }
    return targets;
}

} // namespace ee
