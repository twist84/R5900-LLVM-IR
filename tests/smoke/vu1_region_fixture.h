#pragma once

#include "ee_vu1_region_plan.h"

#include <cstdio>

namespace vu1_region_fixture
{
using namespace ee;

struct s_graph
{
    t_vu1_region_bits m_reached{}, m_terminal{}, m_barriers{};
    t_vu1_region_edges m_direct{}, m_alternate{};
    uint32_t m_entry = 0u;
    bool m_complete = true;

    s_graph()
    {
        m_direct.fill(k_vu1_region_unknown);
        m_alternate.fill(k_vu1_region_unknown);
    }

    void edge(uint32_t from, uint32_t to)
    {
        m_reached.set(from >> 3u);
        m_reached.set(to >> 3u);
        m_direct[from >> 3u] = to;
    }

    void end(uint32_t pc)
    {
        m_reached.set(pc >> 3u);
        m_terminal.set(pc >> 3u);
    }

    s_vu1_region_plan plan() const
    {
        return vu1_make_region_plan(m_entry, m_reached, m_terminal,
            m_barriers, m_direct, m_alternate, m_complete);
    }
};

// Independent backwards oracle: scan all possible incoming arcs for
// each target and walk to a boundary. No chain ordering or incoming
// counts from the candidate are used. Only called for valid graphs.
inline uint32_t predecessor(const s_graph& g, uint32_t pc)
{
    uint32_t found = k_vu1_region_unknown;
    if (pc == g.m_entry || g.m_terminal.test(pc >> 3u) ||
        g.m_barriers.test(pc >> 3u))
    {
        return found;
    }
    for (uint32_t i = 0u; i < k_vu1_region_pairs; ++i)
    {
        if (!g.m_reached.test(i) ||
            (g.m_direct[i] != pc && g.m_alternate[i] != pc))
        {
            continue;
        }
        if (found != k_vu1_region_unknown || i * 8u == pc ||
            g.m_terminal.test(i) || g.m_barriers.test(i) ||
            g.m_direct[i] != pc ||
            (g.m_alternate[i] != k_vu1_region_unknown && g.m_alternate[i] != pc))
        {
            return k_vu1_region_unknown;
        }
        found = i * 8u;
    }
    return found;
}

inline bool compare(const s_graph& graph, bool valid, uint32_t& checks)
{
    const auto actual = graph.plan();
    ++checks;
    bool pass = actual.m_valid == valid;
    for (uint32_t i = 0u; i < k_vu1_region_pairs; ++i)
    {
        uint32_t expected = k_vu1_region_unknown;
        uint32_t depth = 0u;
        if (valid && graph.m_reached.test(i))
        {
            const auto first = predecessor(graph, i * 8u);
            auto pc = first;
            t_vu1_region_bits seen;
            seen.set(i);
            for (; pc != k_vu1_region_unknown; pc = predecessor(graph, pc))
            {
                if (seen.test(pc >> 3u))
                {
                    return false;
                }
                seen.set(pc >> 3u);
                ++depth;
            }
            depth %= k_vu1_region_limit;
            if (depth != 0u)
            {
                expected = first;
            }
        }
        pass = pass && actual.m_previous[i] == expected &&
            actual.m_depth[i] == depth;
    }
    if (!pass)
    {
        std::fprintf(stderr, "VU1 region plan case %u failed\n", checks);
    }
    return pass;
}

inline bool qualify()
{
    uint32_t checks = 0u;
    bool pass = true;
    const auto run = [&](const s_graph& g, bool valid = true)
    {
        pass = compare(g, valid, checks) && pass;
    };

    // Exact eight-pair boundaries, including multiple splits.
    for (uint32_t length = 1u; length <= 24u; ++length)
    {
        s_graph g;
        for (uint32_t i = 1u; i < length; ++i)
        {
            g.edge((i - 1u) * 8u, i * 8u);
        }
        g.end((length - 1u) * 8u);
        run(g);
        if (length > 9u)
        {
            const auto p = g.plan();
            pass = pass && p.m_depth[7u] == 7u &&
                p.m_previous[8u] == k_vu1_region_unknown &&
                p.m_previous[9u] == (length == 10u ? k_vu1_region_unknown : 64u);
        }
    }
    s_graph g;
    g.m_entry = 0x3ff0u;
    g.edge(0x3ff0u, 0x3ff8u);
    g.edge(0x3ff8u, 0u);
    g.edge(0u, 8u);
    g.end(8u);
    run(g);
    pass = pass && g.plan().m_previous[0u] == 0x3ff8u;

    // Diamond and joins, then a loop back to the invocation entry.
    g = {};
    g.edge(0u, 8u);
    g.edge(8u, 24u);
    g.edge(16u, 24u);
    g.m_alternate[0u] = 16u;
    g.edge(24u, 32u);
    g.edge(32u, 40u);
    g.end(40u);
    run(g);
    pass = pass && g.plan().m_previous[3u] == k_vu1_region_unknown &&
        g.plan().m_previous[4u] == 24u;
    g.m_terminal.reset(5u);
    g.edge(40u, 0u);
    run(g);
    g.m_barriers.set(4u);
    run(g);
    g.m_complete = false;
    run(g, false);
    g.m_complete = true;
    g.m_direct[4u] = 3u;
    run(g, false);
    g.m_direct[4u] = 40u;
    g.m_alternate[4u] = 0x4000u;
    run(g, false);
    g.m_alternate[4u] = k_vu1_region_unknown;
    g.edge(80u, 88u);
    g.edge(88u, 80u);
    run(g, false);

    g = {};
    g.edge(0u, 8u);
    g.edge(8u, 8u);
    run(g);
    g.m_alternate[0u] = 8u;
    run(g);
    g.m_terminal.set(1u);
    run(g, false);
    g.m_direct[1u] = k_vu1_region_unknown;
    run(g);
    g.m_entry = 4u;
    run(g, false);

    // Reachable randomized graphs: a mandatory chain guarantees every
    // pair is reachable, while additional edges introduce joins/loops.
    uint32_t seed = 0x59001902u;
    const auto random = [&]()
    {
        seed ^= seed << 13u;
        seed ^= seed >> 17u;
        seed ^= seed << 5u;
        return seed;
    };
    for (uint32_t trial = 0u; trial < 256u; ++trial)
    {
        g = {};
        constexpr uint32_t length = 16u;
        for (uint32_t i = 0u; i + 1u < length; ++i)
        {
            g.edge(i * 8u, (i + 1u) * 8u);
            const auto flags = random();
            if ((flags & 3u) == 0u)
            {
                g.m_alternate[i] = (random() % length) * 8u;
            }
            g.m_barriers.set(i, (flags & 0xcu) == 0xcu);
        }
        if ((random() & 1u) != 0u)
        {
            g.edge((length - 1u) * 8u, (random() % length) * 8u);
        }
        else
        {
            g.end((length - 1u) * 8u);
        }
        run(g);
    }
    std::printf("VU1 bounded region proof: %u graph comparisons\n", checks);
    return pass && checks == 293u;
}
} // namespace vu1_region_fixture
