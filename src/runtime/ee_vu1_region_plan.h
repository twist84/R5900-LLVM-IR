#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace ee
{
inline constexpr uint32_t k_vu1_region_pairs = 2048u;
inline constexpr uint32_t k_vu1_region_unknown = 0xffffffffu;
inline constexpr uint32_t k_vu1_region_limit = 8u;

using t_vu1_region_edges = std::array<uint32_t, k_vu1_region_pairs>;
using t_vu1_region_bits = std::bitset<k_vu1_region_pairs>;

struct s_vu1_region_plan
{
    // Byte PC of the immediate SSA predecessor, or unknown at a
    // region boundary. Depth counts edges from that region's head.
    t_vu1_region_edges m_previous{};
    std::array<uint8_t, k_vu1_region_pairs> m_depth{};
    bool m_valid = false;

    s_vu1_region_plan()
    {
        m_previous.fill(k_vu1_region_unknown);
    }
};

// Planning only. The caller must prove complete direct PC/NPC/E
// discovery with no indirect or hidden entries. Terminal-only pairs
// have no outgoing edges; ambiguous state and observation barriers are
// excluded by the caller. This does not classify decoded instructions.
inline s_vu1_region_plan vu1_make_region_plan(
    uint32_t entry, const t_vu1_region_bits& reached,
    const t_vu1_region_bits& terminal, const t_vu1_region_bits& barriers,
    const t_vu1_region_edges& direct, const t_vu1_region_edges& alternate,
    bool complete)
{
    s_vu1_region_plan result;
    const auto valid_pc = [&](uint32_t pc)
    {
        return pc < k_vu1_region_pairs * 8u && (pc & 7u) == 0u &&
            reached.test(pc >> 3u);
    };
    if (!complete || !valid_pc(entry))
    {
        return result;
    }

    // Count all distinct incoming edges, not just those eligible for
    // forwarding. The invocation entry contributes a synthetic edge.
    std::array<uint16_t, k_vu1_region_pairs> incoming{};
    incoming[entry >> 3u] = 1u;
    for (uint32_t i = 0u; i < k_vu1_region_pairs; ++i)
    {
        if (!reached.test(i))
        {
            continue;
        }
        const auto a = direct[i], b = alternate[i];
        if (terminal.test(i))
        {
            if (a != k_vu1_region_unknown || b != k_vu1_region_unknown)
            {
                return result;
            }
            continue;
        }
        if (!valid_pc(a) || (b != k_vu1_region_unknown && !valid_pc(b)))
        {
            return result;
        }
        ++incoming[a >> 3u];
        if (b != k_vu1_region_unknown && b != a)
        {
            ++incoming[b >> 3u];
        }
    }

    // Every emitted pair must be reachable from the one invocation
    // entry. In particular, refuse disconnected cycles and extra roots.
    t_vu1_region_bits seen;
    std::vector<uint32_t> work{entry >> 3u};
    seen.set(entry >> 3u);
    for (std::size_t n = 0u; n < work.size(); ++n)
    {
        const auto i = work[n];
        for (const auto pc : {direct[i], alternate[i]})
        {
            if (pc != k_vu1_region_unknown && !seen.test(pc >> 3u))
            {
                seen.set(pc >> 3u);
                work.push_back(pc >> 3u);
            }
        }
    }
    if (seen != reached)
    {
        return result;
    }

    t_vu1_region_edges next;
    next.fill(k_vu1_region_unknown);
    t_vu1_region_bits linked;
    const auto excluded = barriers | terminal;
    for (uint32_t i = 0u; i < k_vu1_region_pairs; ++i)
    {
        if (!reached.test(i) || excluded.test(i))
        {
            continue;
        }
        const auto a = direct[i], b = alternate[i];
        if (a == k_vu1_region_unknown ||
            (b != k_vu1_region_unknown && b != a))
        {
            continue;
        }
        const auto target = a >> 3u;
        if (a != entry && !excluded.test(target) && incoming[target] == 1u &&
            target != i)
        {
            next[i] = a;
            linked.set(target);
        }
    }

    // Walk each chain in execution order, not numeric PC order.
    // Split at eight pairs; no cross-region SSA predecessor is retained.
    t_vu1_region_bits visited;
    for (uint32_t head = 0u; head < k_vu1_region_pairs; ++head)
    {
        if (!reached.test(head) || linked.test(head))
        {
            continue;
        }
        uint32_t i = head;
        uint32_t depth = 0u;
        for (;;)
        {
            if (visited.test(i))
            {
                return s_vu1_region_plan{};
            }
            visited.set(i);
            if (next[i] == k_vu1_region_unknown)
            {
                break;
            }
            const auto target = next[i] >> 3u;
            ++depth;
            if (depth == k_vu1_region_limit)
            {
                depth = 0u;
            }
            else
            {
                result.m_previous[target] = i * 8u;
                result.m_depth[target] = static_cast<uint8_t>(depth);
            }
            i = target;
        }
    }
    if (visited != reached)
    {
        return s_vu1_region_plan{};
    }
    result.m_valid = true;
    return result;
}
} // namespace ee
