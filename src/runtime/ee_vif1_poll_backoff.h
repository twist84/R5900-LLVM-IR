#pragma once

#include <algorithm>
#include <cstdint>

namespace ee
{
// Only opportunistic background polls are delayed. Explicit guest-visible
// observation and ordering fences must bypass this gate.
class c_ee_vif1_poll_backoff final
{
public:
    void configure(uint32_t limit)
    {
        m_limit = std::clamp(limit, 1u, 64u);
        reset();
    }

    void reset()
    {
        m_stride = 1u;
        m_remaining = 0u;
    }

    bool should_poll(bool force, bool pending)
    {
        if (force || !pending)
        {
            reset();
            return force;
        }
        if (m_remaining != 0u)
        {
            --m_remaining;
            return false;
        }
        return true;
    }

    void observed(bool still_pending)
    {
        if (!still_pending)
        {
            reset();
        }
        else
        {
            m_stride = std::min(m_limit, m_stride * 2u);
            m_remaining = m_stride - 1u;
        }
    }

private:
    uint32_t m_limit = 1u;
    uint32_t m_stride = 1u;
    uint32_t m_remaining = 0u;
};
}
