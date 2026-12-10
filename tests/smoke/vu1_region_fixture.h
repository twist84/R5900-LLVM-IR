#pragma once

#include "ee_vu1_region_plan.h"
#include "ee_vu1_ir.h"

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
// Actual decoded discovery tests: the diagnostic plan must not affect
// emitted IR or make an unsupported program native.
inline bool qualify_decoded()
{
    using t_code = std::array<uint8_t, c_ee_vu1::k_memory_size>;
    constexpr uint32_t nop_lo = 0x8000033cu;
    constexpr uint32_t nop_hi = 0x000002ffu;
    constexpr uint32_t add = (15u << 21u) | (3u << 16u) |
        (2u << 11u) | (4u << 6u) | 0x28u;
    constexpr uint32_t end = 0x40000000u;
    constexpr uint32_t literal = 0x80000000u;
    constexpr uint32_t status = 0x14u << 25u;
    const auto pair = [](t_code& code, uint32_t pc, uint32_t lo, uint32_t hi)
    {
        for (uint32_t i = 0u; i < 4u; ++i)
        {
            code[pc + i] = static_cast<uint8_t>(lo >> (i * 8u));
            code[pc + 4u + i] = static_cast<uint8_t>(hi >> (i * 8u));
        }
    };
    const auto special = [](uint32_t index)
    {
        return 0x80000000u | ((index >> 2u) << 6u) | 0x3cu | (index & 3u);
    };
    uint32_t checks = 0u;
    bool pass = true;
    const auto inspect = [&](const t_code& code, uint32_t entry,
        bool emitted, bool valid)
    {
        s_ee_vu1_cfg_admission facts{};
        const auto lifted = vu1_lift_program_ir(code, entry, false, 0u, &facts);
        const auto baseline = vu1_lift_program_ir(code, entry);
        ++checks;
        if ((!lifted.m_ir.empty()) != emitted ||
            lifted.m_ir != baseline.m_ir ||
            facts.m_region_plan.m_valid != valid)
        {
            std::fprintf(stderr, "VU1 decoded region case %u failed\n", checks);
            pass = false;
        }
        return facts;
    };
    const auto previous = [&](const s_ee_vu1_cfg_admission& facts,
        uint32_t pc, uint32_t expected)
    {
        pass = (facts.m_region_plan.m_previous[pc >> 3u] == expected) && pass;
    };
    const auto barrier = [&](const s_ee_vu1_cfg_admission& facts,
        uint32_t pc, bool expected)
    {
        pass = (facts.m_region_barriers.test(pc >> 3u) == expected) && pass;
    };

    t_code code{};
    pair(code, 0u, status, nop_hi);
    pair(code, 8u, nop_lo, add);
    pair(code, 16u, nop_lo, add);
    pair(code, 24u, nop_lo, add);
    pair(code, 32u, nop_lo, nop_hi | end);
    pair(code, 40u, nop_lo, nop_hi);
    auto facts = inspect(code, 0u, true, true);
    barrier(facts, 0u, true);
    previous(facts, 8u, k_vu1_region_unknown);
    previous(facts, 16u, 8u);
    previous(facts, 24u, 16u);
    barrier(facts, 32u, true);
    barrier(facts, 40u, true);

    // Branch-looking literal is not a branch or callback.
    pair(code, 16u, 0x24u << 25u, add | literal);
    facts = inspect(code, 0u, true, true);
    barrier(facts, 16u, false);
    previous(facts, 16u, 8u);
    previous(facts, 24u, 16u);

    // Each lower observation or scalar operation splits the region.
    for (const uint32_t lower : {status, 0x15u << 25u,
                                  special(0x3bu), special(0x7bu), special(0x6cu)})
    {
        pair(code, 16u, lower, add);
        facts = inspect(code, 0u, true, true);
        barrier(facts, 16u, true);
        previous(facts, 16u, k_vu1_region_unknown);
        previous(facts, 24u, k_vu1_region_unknown);
    }
    // Upper Q arithmetic is outside the initial vector-only filter.
    pair(code, 16u, nop_lo, (add & ~63u) | 0x20u);
    facts = inspect(code, 0u, true, true);
    barrier(facts, 16u, true);

    // Wrap follows actual execution order, not numeric addresses.
    code = {};
    pair(code, 0x3ff0u, status, nop_hi);
    pair(code, 0x3ff8u, nop_lo, add);
    pair(code, 0u, nop_lo, add);
    pair(code, 8u, nop_lo, nop_hi | end);
    pair(code, 16u, nop_lo, nop_hi);
    facts = inspect(code, 0x3ff0u, true, true);
    previous(facts, 0u, 0x3ff8u);

    // Direct branch has a separate delay pair, even when it is an FMAC.
    code = {};
    pair(code, 0u, (0x20u << 25u) | 3u, nop_hi);
    pair(code, 8u, nop_lo, add);
    pair(code, 32u, nop_lo, add);
    pair(code, 40u, nop_lo, add);
    pair(code, 48u, nop_lo, nop_hi | end);
    pair(code, 56u, nop_lo, nop_hi);
    facts = inspect(code, 0u, true, true);
    barrier(facts, 0u, true);
    barrier(facts, 8u, true);
    previous(facts, 32u, k_vu1_region_unknown);
    previous(facts, 40u, 32u);

    // Conditional delay pair has two incoming delayed NPC values.
    code = {};
    pair(code, 0u, (0x28u << 25u) | (1u << 11u) | 3u, nop_hi);
    pair(code, 8u, nop_lo, add);
    pair(code, 16u, nop_lo, add);
    pair(code, 24u, nop_lo, add);
    pair(code, 32u, nop_lo, add);
    pair(code, 40u, nop_lo, add);
    pair(code, 48u, nop_lo, nop_hi | end);
    pair(code, 56u, nop_lo, nop_hi);
    facts = inspect(code, 0u, true, true);
    pass = facts.m_ambiguous_npc.test(1u) && pass;
    barrier(facts, 8u, true);
    previous(facts, 32u, k_vu1_region_unknown);
    previous(facts, 40u, 32u);

    // Known link continuation does not admit an indirect graph.
    code = {};
    pair(code, 0u, (0x21u << 25u) | (1u << 16u) | 2u, add);
    pair(code, 8u, nop_lo, add);
    pair(code, 16u, nop_lo, nop_hi | end);
    pair(code, 24u, 0x24u << 25u | (1u << 11u), nop_hi);
    pair(code, 32u, nop_lo, nop_hi);
    inspect(code, 0u, true, false);

    // Straight-line and unsupported programs have no dynamic plan.
    code = {};
    pair(code, 0u, nop_lo, add | end);
    pair(code, 8u, nop_lo, nop_hi);
    inspect(code, 0u, true, false);
    pair(code, 0u, status, nop_hi | 0x10000000u | end);
    inspect(code, 0u, false, false);
    std::printf("VU1 decoded region admission: %u cases\n", checks);
    return pass && checks == 14u;
}
} // namespace vu1_region_fixture
