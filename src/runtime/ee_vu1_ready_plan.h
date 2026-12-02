#pragma once

#include "ee_vu1_dependency.h"
#include <bitset>
#include <utility>
#include <vector>

namespace ee
{
// Relative readiness is measured from the previous pair's final cycle.
// A write becomes ready four cycles after issue; a subsequent Q/P wait
// can only shorten that remaining time. All times are in [0,4].
struct s_vu1_ready_interval
{
    std::array<uint8_t, 144> m_low{}, m_high{};
    bool m_reached = false;
};

inline std::pair<uint8_t, uint8_t> vu1_issue_interval(
    const s_vu1_ready_interval& state, const s_ee_vu1_use& use)
{
    uint8_t low = 1u, high = 1u;
    const auto read = [&](uint32_t index)
    {
        low = std::max(low, state.m_low[index]);
        high = std::max(high, state.m_high[index]);
    };
    for (uint32_t i = 0u; i < use.m_read_lane_count; ++i)
    {
        read(use.m_read_lanes[i]);
    }
    for (uint32_t i = 0u; i < use.m_vi_index_count; ++i)
    {
        read(128u + use.m_vi_indices[i]);
    }
    return {low, high};
}

inline s_vu1_ready_interval vu1_ready_successor(
    const s_vu1_ready_interval& state, const s_ee_vu1_use& use,
    bool scalar_wait_possible)
{
    const auto [low, high] = vu1_issue_interval(state, use);
    s_vu1_ready_interval next{};
    next.m_reached = true;
    for (uint32_t i = 0u; i < next.m_low.size(); ++i)
    {
        next.m_low[i] = scalar_wait_possible ? uint8_t{0} :
            static_cast<uint8_t>(std::max(0, int(state.m_low[i]) - int(high)));
        next.m_high[i] = static_cast<uint8_t>(std::max(0, int(state.m_high[i]) - int(low)));
    }
    const auto write = [&](uint32_t index)
    {
        next.m_low[index] = scalar_wait_possible ? uint8_t{0} : uint8_t{4};
        next.m_high[index] = 4u;
    };
    for (uint32_t i = 0u; i < use.m_write_lane_count; ++i)
    {
        write(use.m_write_lanes[i]);
    }
    if (use.m_vi_load != 0u)
    {
        write(128u + use.m_vi_load);
    }
    return next;
}

inline bool vu1_join_ready(s_vu1_ready_interval& into,
    const s_vu1_ready_interval& from)
{
    if (!into.m_reached)
    {
        into = from;
        return true;
    }
    bool changed = false;
    for (uint32_t i = 0u; i < into.m_low.size(); ++i)
    {
        const auto low = std::min(into.m_low[i], from.m_low[i]);
        const auto high = std::max(into.m_high[i], from.m_high[i]);
        changed |= low != into.m_low[i] || high != into.m_high[i];
        into.m_low[i] = low;
        into.m_high[i] = high;
    }
    return changed;
}

struct s_vu1_ready_plan
{
    std::bitset<144> m_checks{};
    uint8_t m_fixed_issue = 0u; // zero means the original runtime max
};

inline s_vu1_ready_plan vu1_make_ready_plan(
    const s_vu1_ready_interval& state, const s_ee_vu1_use& use,
    bool prune, bool fixed)
{
    s_vu1_ready_plan plan{};
    const auto [low, high] = vu1_issue_interval(state, use);
    if (fixed && state.m_reached && low == high)
    {
        plan.m_fixed_issue = low;
        return plan;
    }
    const auto read = [&](uint32_t i)
    {
        if (!prune || !state.m_reached || state.m_high[i] > 1u)
        {
            plan.m_checks.set(i);
        }
    };
    for (uint32_t i = 0u; i < use.m_read_lane_count; ++i)
    {
        read(use.m_read_lanes[i]);
    }
    for (uint32_t i = 0u; i < use.m_vi_index_count; ++i)
    {
        read(128u + use.m_vi_indices[i]);
    }
    return plan;
}
// Enumerate exact relative lane states. An unknown scalar wait is
// conservatively represented by every distinct reduction from 0 to 4.
using t_vu1_ready_state = std::array<uint8_t, 144>;
inline t_vu1_ready_state vu1_concrete_ready_successor(
    const t_vu1_ready_state& state, const s_ee_vu1_use& use, uint32_t wait)
{
    s_vu1_ready_interval exact{};
    exact.m_reached = true;
    exact.m_low = exact.m_high = state;
    const auto next = vu1_ready_successor(exact, use, false);
    auto result = next.m_low;
    for (auto& lane : result)
    {
        lane = static_cast<uint8_t>(std::max(0, int(lane) - int(wait)));
    }
    return result;
}

inline s_vu1_ready_plan vu1_make_state_ready_plan(
    const std::vector<t_vu1_ready_state>& states, const s_ee_vu1_use& use, bool prune)
{
    s_vu1_ready_interval bounds{};
    uint8_t minimum = 4u, maximum = 1u;
    for (const auto& state : states)
    {
        s_vu1_ready_interval exact{};
        exact.m_reached = true;
        exact.m_low = exact.m_high = state;
        const auto issue = vu1_issue_interval(exact, use).first;
        minimum = std::min(minimum, issue);
        maximum = std::max(maximum, issue);
        vu1_join_ready(bounds, exact);
    }
    auto plan = vu1_make_ready_plan(bounds, use, prune, false);
    if (!states.empty() && minimum == maximum)
    {
        plan.m_checks.reset();
        plan.m_fixed_issue = minimum;
    }
    return plan;
}

// All successors must satisfy a proof. A missing direct edge or a
// nonemitted target cannot establish anything about a subsequent pair.
inline bool vu1_all_successors(const std::array<uint32_t, 2048>& direct,
    const std::array<uint32_t, 2048>& alternate, uint32_t index,
    const std::bitset<2048>& proven)
{
    const auto a = direct[index], b = alternate[index];
    return a < 16384u && proven.test(a >> 3u) &&
        (b == 0xffffffffu || (b < 16384u && proven.test(b >> 3u)));
}

// Least fixed point: a producer is dead only if EVERY path overwrites
// it before exit or observation. With MAC readers, require eight further
// publications so its ring slot cannot be selected even by a delayed read.
inline std::bitset<2048> vu1_dead_mac_plan(
    const std::bitset<2048>& reached, const std::bitset<2048>& ending,
    const std::bitset<2048>& producers, const std::bitset<2048>& observers,
    const std::array<uint32_t, 2048>& direct,
    const std::array<uint32_t, 2048>& alternate, bool history)
{
    std::vector<std::vector<uint32_t>> predecessors(reached.size());
    for (uint32_t i = 0u; i < reached.size(); ++i)
    {
        if (reached.test(i))
        {
            for (const auto pc : {direct[i], alternate[i]})
            {
                if (pc < 16384u && reached.test(pc >> 3u))
                {
                    predecessors[pc >> 3u].push_back(i);
                }
            }
        }
    }
    std::bitset<2048> previous;
    const uint32_t count = history ? 8u : 1u;
    for (uint32_t n = 1u; n <= count; ++n)
    {
        std::bitset<2048> good;
        std::vector<uint32_t> work;
        for (uint32_t i = 0u; i < reached.size(); ++i)
        {
            if (reached.test(i) && producers.test(i) && !observers.test(i) &&
                (n == 1u || (!ending.test(i) &&
                    vu1_all_successors(direct, alternate, i, previous))))
            {
                good.set(i);
                work.push_back(i);
            }
        }
        while (!work.empty())
        {
            const auto i = work.back();
            work.pop_back();
            for (const auto pred : predecessors[i])
            {
                if (!good.test(pred) && !producers.test(pred) &&
                    !observers.test(pred) && !ending.test(pred) &&
                    vu1_all_successors(direct, alternate, pred, good))
                {
                    good.set(pred);
                    work.push_back(pred);
                }
            }
        }
        previous = good;
    }
    std::bitset<2048> dead;
    for (uint32_t i = 0u; i < reached.size(); ++i)
    {
        if (reached.test(i) && producers.test(i) && !observers.test(i) &&
            !ending.test(i) && vu1_all_successors(direct, alternate, i, previous))
        {
            dead.set(i);
        }
    }
    return dead;
}
} // namespace ee
