#pragma once

#include "ee_dispatcher.h"
#include <algorithm>
#include <vector>
#include <cstdint>

namespace ee
{
// Exact previously resolved guest edge, valid for the same immutable
// library set as the ordinary target cache. Never skip host services.
class c_native_successor_links
{
public:
    explicit c_native_successor_links(bool enabled)
        : m_links(enabled ? 4096u : 0u)
    {
    }

    template<typename t_lookup>
    t_ee_translated_entry resolve(uint32_t pc, const t_lookup& lookup)
    {
        if (m_links.empty() || pc == 0u || m_previous == 0u)
        {
            m_previous = pc;
            return lookup(pc);
        }
        auto& link = m_links[(m_previous >> 2u) & (m_links.size() - 1u)];
        const uint32_t from = m_previous;
        m_previous = pc;
        if (link.m_from == from && link.m_to == pc && link.m_entry != nullptr)
        {
            ++m_hits;
            return link.m_entry;
        }
        const auto entry = lookup(pc);
        if (entry != nullptr)
        {
            link = {from, pc, entry};
        }
        return entry;
    }

    void clear()
    {
        std::fill(m_links.begin(), m_links.end(), s_link{});
        m_previous = 0u;
    }

    uint64_t hits() const { return m_hits; }

private:
    struct s_link
    {
        uint32_t m_from = 0u;
        uint32_t m_to = 0u;
        t_ee_translated_entry m_entry = nullptr;
    };
    std::vector<s_link> m_links;
    uint32_t m_previous = 0u;
    uint64_t m_hits = 0u;
};
} // namespace ee
