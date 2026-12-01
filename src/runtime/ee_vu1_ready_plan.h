#pragma once

#include "ee_vu1_dependency.h"
#include <bitset>
#include <utility>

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
} // namespace ee
