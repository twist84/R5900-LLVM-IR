#pragma once

#include "ee_patch_vsync.h"
#include "ee_memory.h"
#include "elf_loader.h"

#include <charconv>
#include <cstdint>
#include <set>
#include <string_view>
#include <vector>

namespace ee
{
// Explicit RAM-only pilot. Plans are generated from an audited original
// ownership inventory; this class independently refuses file-backed spans.
// Dynamic code is not supported; mixed plans require disjoint validated spans.
class c_ee_data_patch_vsync
{
public:
    static constexpr size_t k_max_writes = 4096u;
    static constexpr size_t k_max_plan_bytes = 32u * k_max_writes + 128u;

    struct s_write
    {
        uint32_t m_address = 0u;
        uint32_t m_width = 0u;
        uint32_t m_value = 0u;
        uint32_t m_group = 0u;
    };

    bool parse(std::string_view text)
    {
        std::string_view line;
        uint32_t count = 0u;
        if (enabled() || text.size() > k_max_plan_bytes ||
            !next_line(text, line) || line != "ps2-data-vsync-v1" ||
            !next_line(text, line) || !parse_number(line, 10, count) ||
            count == 0u || count > k_max_writes)
        {
            return false;
        }
        std::vector<s_write> writes;
        writes.reserve(count);
        std::set<uint32_t> seen;
        for (uint32_t index = 0u; index < count; ++index)
        {
            s_write write{};
            if (!next_line(text, line) || line.size() != 19u ||
                line[8] != ' ' || line[10] != ' ' ||
                !parse_number(line.substr(0u, 8u), 16, write.m_address) ||
                !parse_number(line.substr(9u, 1u), 10, write.m_width) ||
                !parse_number(line.substr(11u, 8u), 16, write.m_value) ||
                (write.m_width != 1u && write.m_width != 2u && write.m_width != 4u) ||
                write.m_address > 0x02000000u - write.m_width ||
                (write.m_width < 4u && write.m_value >= (1u << (8u * write.m_width))))
            {
                return false;
            }
            for (uint32_t byte = 0u; byte < write.m_width; ++byte)
            {
                if (!seen.insert(write.m_address + byte).second)
                {
                    return false;
                }
            }
            writes.push_back(write);
        }
        if (!text.empty())
        {
            return false;
        }
        m_writes.swap(writes);
        return true;
    }

    bool enabled() const { return !m_writes.empty(); }
    size_t write_count() const { return m_writes.size(); }
    uint64_t fields_applied() const { return m_fields_applied; }

    bool validate_initial(const elf_loader& image, ee_memory& memory) const
    {
        if (!enabled() || m_fields_applied != 0u)
        {
            return false;
        }
        for (const s_write& write : m_writes)
        {
            const uint64_t end = uint64_t(write.m_address) + write.m_width;
            size_t owners = 0u;
            if (!memory.contains(write.m_address, write.m_width))
            {
                return false;
            }
            for (const auto& segment : image.segments())
            {
                if (segment.memsz == 0u || end <= segment.vaddr ||
                    write.m_address >= uint64_t(segment.vaddr) + segment.memsz)
                {
                    continue;
                }
                ++owners;
                // Allow only a complete BSS span, never a file-backed byte
                // or a span crossing a segment boundary.
                if (write.m_address < uint64_t(segment.vaddr) + segment.filesz ||
                    end > uint64_t(segment.vaddr) + segment.memsz || owners > 1u)
                {
                    return false;
                }
            }
        }
        return true;
    }

    // Reapply only the selected bytes; guest writes between fields are legal.
    // Check every destination before modifying any RAM.
    bool can_apply_field(ee_memory& memory) const
    {
        if (!enabled() || m_fields_applied == UINT64_MAX)
        {
            return false;
        }
        for (const s_write& write : m_writes)
        {
            if (!memory.contains(write.m_address, write.m_width))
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
        for (const s_write& write : m_writes)
        {
            for (uint32_t byte = 0u; byte < write.m_width; ++byte)
            {
                memory.write8(write.m_address + byte,
                    static_cast<uint8_t>(write.m_value >> (8u * byte)));
            }
        }
        ++m_fields_applied;
        return true;
    }

    bool configure_groups(const std::map<uint32_t, uint32_t>& groups)
    {
        if (m_fields_applied != 0u)
        {
            return false;
        }
        size_t matched = 0u;
        for (s_write& write : m_writes)
        {
            const auto it = groups.find(write.m_address);
            if (it != groups.end())
            {
                write.m_group = it->second;
                ++matched;
            }
        }
        return matched == groups.size();
    }

    bool apply_group_field(ee_memory& memory, uint32_t enabled_groups)
    {
        if (!can_apply_field(memory))
        {
            return false;
        }
        for (const s_write& write : m_writes)
        {
            if (write.m_group != 0u && (enabled_groups & write.m_group) == 0u)
            {
                continue;
            }
            for (uint32_t byte = 0u; byte < write.m_width; ++byte)
            {
                memory.write8(write.m_address + byte,
                    static_cast<uint8_t>(write.m_value >> (8u * byte)));
            }
        }
        ++m_fields_applied;
        return true;
    }

private:
    static bool next_line(std::string_view& text, std::string_view& line)
    {
        const size_t end = text.find('\n');
        if (end == std::string_view::npos)
        {
            return false;
        }
        line = text.substr(0u, end);
        text.remove_prefix(end + 1u);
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

    std::vector<s_write> m_writes;
    uint64_t m_fields_applied = 0u;
};
// Both plans have been validated against the same ELF at startup: executable
// words are entirely file-backed, data spans entirely BSS/unmapped. They
// cannot overlap. Called at the existing quiescent host dispatch boundary.
inline bool apply_patch_vsync_field(c_ee_patch_vsync& executable,
    c_ee_data_patch_vsync& data, ee_memory& memory, bool data_writes_enabled = true)
{
    // Disabling a RAM plan stops future writes only. Guest state is never
    // rolled back; a later enable reapplies the plan at that VBlank.
    const bool apply_data = data.enabled() && data_writes_enabled;
    if ((!executable.enabled() && !data.enabled()) ||
        (executable.enabled() && !executable.can_apply_field(memory)) ||
        (apply_data && !data.can_apply_field(memory)))
    {
        return false;
    }
    // No guest execution or device callback between validation and writes.
    return (!executable.enabled() || executable.apply_field(memory)) &&
        (!apply_data || data.apply_field(memory));
}
} // namespace ee
