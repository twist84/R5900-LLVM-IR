#pragma once

#include <algorithm>
#include <cstdint>

namespace ee
{
// Host scanout composition/presentation only. Never changes GS writes or
// guest timing. Adaptive mode can skip at most one consecutive field.
class c_ee_present_policy final
{
public:
    void configure(uint32_t interval, bool adaptive)
    {
        m_interval = std::clamp(interval, 1u, 4u);
        m_adaptive = adaptive;
        m_last_field = 0u;
        m_skipped = 0u;
    }

    bool enabled() const
    {
        return m_interval > 1u || m_adaptive;
    }

    bool should_present(uint64_t field, bool behind, bool force)
    {
        const bool discontinuity = m_last_field == 0u || field <= m_last_field ||
            field - m_last_field != 1u;
        m_last_field = field;
        const uint32_t limit = m_adaptive ? (behind ? 1u : 0u) : m_interval - 1u;
        if (force || discontinuity || m_skipped >= limit)
        {
            m_skipped = 0u;
            return true;
        }
        ++m_skipped;
        return false;
    }

private:
    uint64_t m_last_field = 0u;
    uint32_t m_interval = 1u;
    uint32_t m_skipped = 0u;
    bool m_adaptive = false;
};
}
