#pragma once

#include "ee_memory.h"
#include "elf_loader.h"

#include <charconv>
#include <cstdint>
#include <set>
#include <map>
#include <string_view>
#include <vector>

namespace ee
{
// Host-only executable PNACH pilot. The authenticated native pair is supplied
// by the caller. No general dynamic-code invalidation or guest-cycle claim.
class c_ee_patch_vsync
{
public:
    static constexpr size_t k_max_writes = 4096u;
    static constexpr size_t k_max_plan_bytes = 48u * k_max_writes + 128u;

    struct s_word
    {
        uint32_t m_address = 0u;
        uint32_t m_old = 0u;
        uint32_t m_new = 0u;
        uint32_t m_mask = 0xffffffffu;
        uint32_t m_group = 0u;
        bool m_boot = false;
    };

    bool parse(std::string_view text)
    {
        if (enabled() || text.size() > k_max_plan_bytes)
        {
            return false;
        }
        std::string_view line;
        if (!next_line(text, line))
        {
            return false;
        }
        const bool timed = line == "ps2-executable-vsync-v3";
        const bool typed = timed || line == "ps2-executable-vsync-v2";
        if ((!typed && line != "ps2-executable-vsync-v1") || !next_line(text, line))
        {
            return false;
        }
        uint32_t count = 0u;
        if (!parse_number(line, 10, count) || count == 0u || count > k_max_writes)
        {
            return false;
        }
        std::vector<s_word> words;
        words.reserve(count);
        std::set<uint32_t> seen;
        uint32_t guard_end = 0u;
        for (uint32_t index = 0u; index < count; ++index)
        {
            if (!next_line(text, line) || line.size() != (timed ? 37u : typed ? 35u : 26u) ||
                line[8] != ' ' || line[17] != ' ' || (typed && line[26] != ' ') ||
                (timed && (line[35] != ' ' || (line[36] != '0' && line[36] != '1'))))
            {
                return false;
            }
            s_word word{};
            if (!parse_number(line.substr(0u, 8u), 16, word.m_address) ||
                !parse_number(line.substr(9u, 8u), 16, word.m_old) ||
                !parse_number(line.substr(18u, 8u), 16, word.m_new) ||
                (typed && !parse_number(line.substr(27u, 8u), 16, word.m_mask)) ||
                (word.m_address & 3u) != 0u || word.m_address > 0x01fffffcu ||
                !seen.insert(word.m_address).second || !valid_mask(word))
            {
                return false;
            }
            word.m_boot = timed && line[36] == '0';
            words.push_back(word);
            if (word.m_address + 4u > guard_end)
            {
                guard_end = word.m_address + 4u;
            }
        }
        if (!text.empty())
        {
            return false;
        }
        m_words.swap(words);
        m_guard_end = guard_end;
        return true;
    }

    bool enabled() const { return !m_words.empty(); }
    bool active() const { return m_active; }
    bool boot_active() const { return m_boot_active; }
    bool has_boot() const
    {
        for (const s_word& word : m_words)
        {
            if (word.m_boot)
            {
                return true;
            }
        }
        return false;
    }

    bool boot_word(uint32_t pc) const
    {
        for (const s_word& word : m_words)
        {
            if (word.m_address == pc)
            {
                return word.m_boot;
            }
        }
        return false;
    }

    // Only after all sparse replacement owners have been admitted, before
    // guest execution. No VBlank is manufactured or counted.
    bool apply_boot(ee_memory& memory)
    {
        if (m_boot_active || m_active || !has_boot() || !matches(memory))
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            if (word.m_boot && !memory.contains(word.m_address, 4u))
            {
                return false;
            }
        }
        for (const s_word& word : m_words)
        {
            if (word.m_boot)
            {
                for (uint32_t byte = 0u; byte < 4u; ++byte)
                {
                    const uint32_t shift = byte * 8u;
                    if ((word.m_mask & (0xffu << shift)) != 0u)
                    {
                        memory.write8(word.m_address + byte, static_cast<uint8_t>(word.m_new >> shift));
                    }
                }
            }
        }
        m_boot_active = true;
        return true;
    }
    size_t word_count() const { return m_words.size(); }
    uint64_t fields_applied() const { return m_fields_applied; }

    // The source ELF remains original for the lifetime of the process.
    // Recover the immutable instruction identity of the active native arm.
    bool project_instruction(uint32_t pc, uint32_t& word) const
    {
        for (const s_word& patch : m_words)
        {
            if (patch.m_address == pc)
            {
                if (word != patch.m_old)
                {
                    return false;
                }
                word = word_active(patch) ? patch.m_new : patch.m_old;
                break;
            }
        }
        return true;
    }

    // Preview the authenticated replacement before activation, without
    // changing the live RAM or the current patch state.
    bool project_replacement_instruction(uint32_t pc, uint32_t& word) const
    {
        for (const s_word& patch : m_words)
        {
            if (patch.m_address == pc)
            {
                if (word != patch.m_old)
                {
                    return false;
                }
                word = patch.m_new;
                break;
            }
        }
        return true;
    }

    bool covers_changed_words(const std::set<uint32_t>& covered) const
    {
        for (const s_word& patch : m_words)
        {
            if (patch.m_old != patch.m_new && !covered.contains(patch.m_address))
            {
                return false;
            }
        }
        return !covered.empty();
    }

    bool touches_word(uint32_t pc) const
    {
        for (const s_word& patch : m_words)
        {
            if (patch.m_address == pc)
            {
                return true;
            }
        }
        return false;
    }

    bool validate_initial(const elf_loader& image, ee_memory& memory) const
    {
        for (const s_word& word : m_words)
        {
            uint32_t old = 0u;
            size_t owners = 0u;
            for (const auto& segment : image.segments())
            {
                if (uint64_t(word.m_address) + 4u <= segment.vaddr ||
                    word.m_address >= uint64_t(segment.vaddr) + segment.memsz)
                {
                    continue;
                }
                ++owners;
                if (!segment.executable || word.m_address < segment.vaddr ||
                    uint64_t(word.m_address) + 4u > uint64_t(segment.vaddr) + segment.filesz)
                {
                    return false;
                }
            }
            if (owners != 1u || !image.read32_at(word.m_address, &old) || old != word.m_old)
            {
                return false;
            }
        }
        return !m_active && !m_boot_active && matches(memory);
    }

    bool matches(ee_memory& memory) const
    {
        if (!enabled())
        {
            return true;
        }
        // Every plan address is an aligned, low physical EE RAM word.
        // Check the complete backing range once per dispatch, then compare
        // every selected word directly. No cached pointer, write-generation
        // assumption, or skipped comparison: DMA and fastmem writes remain
        // visible at exactly the same observation boundaries.
        const uint8_t* ram = memory.read_span(0u, m_guard_end);
        if (ram == nullptr)
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            const uint8_t* bytes = ram + word.m_address;
            const uint32_t live = uint32_t(bytes[0]) |
                (uint32_t(bytes[1]) << 8u) |
                (uint32_t(bytes[2]) << 16u) |
                (uint32_t(bytes[3]) << 24u);
            if (live != (word_active(word) ? word.m_new : word.m_old))
            {
                return false;
            }
        }
        return true;
    }

    // The reversible pilot deliberately excludes control-flow changes and
    // new code ownership. The supervisor additionally certifies identical
    // original and projected CFGs and complete AOT replacement ownership.
    bool reversible_immediates() const
    {
        if (!enabled() || has_boot())
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            if (word.m_old == word.m_new)
            {
                continue;
            }
            const uint32_t opcode = word.m_old >> 26u;
            if ((word.m_old >> 16u) != (word.m_new >> 16u) ||
                (opcode != 9u && opcode != 13u && opcode != 15u))
            {
                return false;
            }
        }
        return true;
    }

    // Disable only an exactly matching active generation. Never overwrite
    // a guest-modified instruction or restore unrelated bytes.
    bool restore_original(ee_memory& memory)
    {
        if (!m_active || !reversible_immediates() || !matches(memory))
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            for (uint32_t byte = 0u; byte < 4u; ++byte)
            {
                const uint32_t shift = byte * 8u;
                if ((word.m_mask & (0xffu << shift)) != 0u)
                {
                    memory.write8(word.m_address + byte, static_cast<uint8_t>(word.m_old >> shift));
                }
            }
        }
        m_active = false;
        return true;
    }

    // Called only at a delivered guest VBlank-start edge outside native code.
    // Validate the entire transaction before changing any byte; a partial
    // word may not restore unrelated bytes to the compiled ELF's contents.
    bool can_apply_field(ee_memory& memory) const
    {
        if (!enabled() || m_fields_applied == UINT64_MAX ||
            (has_boot() && !m_boot_active) || (!m_active && !matches(memory)))
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            if (!memory.contains(word.m_address, 4u))
            {
                return false;
            }
            const uint32_t live = memory.read32(word.m_address);
            if ((word.m_boot && live != word.m_new) ||
                ((live & ~word.m_mask) | (word.m_new & word.m_mask)) != word.m_new)
            {
                return false;
            }
        }
        return true;
    }

    bool apply_field(ee_memory& memory)
    {
        if (!can_apply_field(memory))
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            if (word.m_boot)
            {
                continue;
            }
            for (uint32_t byte = 0u; byte < 4u; ++byte)
            {
                const uint32_t shift = byte * 8u;
                if ((word.m_mask & (0xffu << shift)) != 0u)
                {
                    memory.write8(word.m_address + byte, static_cast<uint8_t>(word.m_new >> shift));
                }
            }
        }
        m_active = true;
        ++m_fields_applied;
        return true;
    }

    bool configure_groups(const std::map<uint32_t, uint32_t>& groups)
    {
        if (m_active)
        {
            return false;
        }
        size_t matched = 0u;
        for (s_word& word : m_words)
        {
            const auto it = groups.find(word.m_address);
            if (it == groups.end())
            {
                continue;
            }
            const uint32_t opcode = word.m_old >> 26u;
            if (word.m_boot || word.m_old == word.m_new || (word.m_old >> 16u) != (word.m_new >> 16u) ||
                (opcode != 9u && opcode != 13u && opcode != 15u))
            {
                return false;
            }
            word.m_group = it->second;
            ++matched;
        }
        return matched == groups.size();
    }

    uint32_t group_for_word(uint32_t pc) const
    {
        for (const s_word& word : m_words)
        {
            if (word.m_address == pc)
            {
                return word.m_group;
            }
        }
        return 0u;
    }

    bool can_apply_group_field(ee_memory& memory) const
    {
        if (!enabled() || m_fields_applied == UINT64_MAX ||
            (has_boot() && !m_boot_active) || !matches(memory))
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            if (!memory.contains(word.m_address, 4u))
            {
                return false;
            }
        }
        return true;
    }

    bool apply_group_field(ee_memory& memory, uint32_t enabled_groups)
    {
        if (!can_apply_group_field(memory))
        {
            return false;
        }
        for (const s_word& word : m_words)
        {
            if (word.m_boot)
            {
                continue;
            }
            const uint32_t value = (word.m_group == 0u || (enabled_groups & word.m_group) != 0u) ?
                word.m_new : word.m_old;
            for (uint32_t byte = 0u; byte < 4u; ++byte)
            {
                const uint32_t shift = byte * 8u;
                if ((word.m_mask & (0xffu << shift)) != 0u)
                {
                    memory.write8(word.m_address + byte, static_cast<uint8_t>(value >> shift));
                }
            }
        }
        m_enabled_groups = enabled_groups;
        m_active = true;
        ++m_fields_applied;
        return true;
    }

private:
    bool word_active(const s_word& word) const
    {
        return word.m_boot ? m_boot_active :
            (m_active && (word.m_group == 0u || (m_enabled_groups & word.m_group) != 0u));
    }

    static bool next_line(std::string_view& text, std::string_view& line)
    {
        const size_t end = text.find('\n');
        if (end == std::string_view::npos)
        {
            return false;
        }
        line = text.substr(0u, end);
        text.remove_prefix(end + 1u);
        // Python emits LF even on Windows. Accept CRLF for manually copied plans.
        if (!line.empty() && line.back() == '\r')
        {
            line.remove_suffix(1u);
        }
        return true;
    }

    static bool parse_number(std::string_view text, int base, uint32_t& value)
    {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value, base);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size();
    }

    static bool valid_mask(const s_word& word)
    {
        if (word.m_mask == 0u || ((word.m_old ^ word.m_new) & ~word.m_mask) != 0u)
        {
            return false;
        }
        for (uint32_t shift = 0u; shift < 32u; shift += 8u)
        {
            const uint32_t lane = (word.m_mask >> shift) & 0xffu;
            if (lane != 0u && lane != 0xffu)
            {
                return false;
            }
        }
        return true;
    }

    std::vector<s_word> m_words;
    uint32_t m_guard_end = 0u;
    uint32_t m_enabled_groups = 0u;
    bool m_active = false;
    bool m_boot_active = false;
    uint64_t m_fields_applied = 0u;
};
} // namespace ee
