#pragma once

#include <cstdint>

namespace ee
{
// The compatibility clock is slots + idle + 300 * HLE boundaries.
// Cache only the non-slot contribution, keyed on BOTH original inputs.
// Never cache device deadlines, guest slots, the published clock or the
// overflow/stale-clock admission result. No invalidation assumption.
class c_ee_event_budget_offset_cache
{
public:
    static constexpr uint64_t k_hle_cost = 300u;

    constexpr bool matches(uint64_t slots, uint64_t idle,
        uint64_t boundaries, uint64_t published)
    {
        if (!m_valid || idle != m_idle || boundaries != m_boundaries)
        {
            m_valid = false;
            if (boundaries > (UINT64_MAX - idle) / k_hle_cost)
            {
                return false;
            }
            m_idle = idle;
            m_boundaries = boundaries;
            m_offset = idle + boundaries * k_hle_cost;
            m_valid = true;
        }
        return slots <= UINT64_MAX - m_offset &&
            slots + m_offset == published;
    }

private:
    bool m_valid = false;
    uint64_t m_idle = 0u;
    uint64_t m_boundaries = 0u;
    uint64_t m_offset = 0u;
};
} // namespace ee
