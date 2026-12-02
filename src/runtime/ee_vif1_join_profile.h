#pragma once

#include <array>
#include <cstdint>
#include <cstdio>

namespace ee
{
enum class e_vif1_join_source : uint32_t
{
    direct, background, field, status_read, ordered_read, ordered_write,
    crt, dma_write, path3_launch, vu0_sync, cmsar1, count
};

constexpr uint32_t vif1_join_reasons(bool requested, uint32_t dmac_status,
    uint32_t intc_mask, uint32_t started_channels)
{
    return (requested ? 1u : 0u) |
        ((dmac_status & (1u << 17u)) != 0u ? 2u : 0u) |
        ((dmac_status & (1u << 18u)) != 0u ? 4u : 0u) |
        ((intc_mask & 1u) != 0u ? 8u : 0u) |
        ((intc_mask & (1u << 5u)) != 0u ? 16u : 0u) |
        ((started_channels & (1u << 2u)) != 0u ? 32u : 0u);
}

// EE-thread-owned, diagnostic only. Each pending call has one source and
// one mask; individual mask bits overlap and must not be added as jobs.
struct s_vif1_join_profile
{
    static constexpr uint32_t k_sources = static_cast<uint32_t>(e_vif1_join_source::count);
    uint64_t m_idle_calls = 0u;
    uint64_t m_pending_calls = 0u;
    uint64_t m_requested_waits = 0u;
    uint64_t m_effective_waits = 0u;
    uint64_t m_ready_at_entry = 0u;
    uint64_t m_completed = 0u;
    uint64_t m_rejected = 0u;
    uint64_t m_still_pending = 0u;
    uint64_t m_wait_ns = 0u;
    uint64_t m_cancelled = 0u;
    uint64_t m_cancel_wait_ns = 0u;
    std::array<std::array<uint64_t, 64>, k_sources> m_combinations{};
    std::array<std::array<uint64_t, 64>, k_sources> m_wait_by_combination{};

    constexpr void observe(bool pending, bool ready, bool effective,
        e_vif1_join_source source, uint32_t reasons)
    {
        if (!pending)
        {
            ++m_idle_calls;
            return;
        }
        ++m_pending_calls;
        m_requested_waits += (reasons & 1u) != 0u;
        m_effective_waits += effective;
        m_ready_at_entry += ready;
        ++m_combinations[static_cast<uint32_t>(source)][reasons];
    }

    void write_json(FILE* output) const
    {
        std::fprintf(output,
            "{\"idle_calls\":%llu,\"pending_calls\":%llu,"
            "\"requested_waits\":%llu,\"effective_waits\":%llu,"
            "\"ready_at_entry\":%llu,\"completed\":%llu,\"rejected\":%llu,"
            "\"still_pending\":%llu,\"controller_wait_ns\":%llu,"
            "\"cancelled\":%llu,\"cancel_wait_ns\":%llu,\"combinations\":[",
            static_cast<unsigned long long>(m_idle_calls),
            static_cast<unsigned long long>(m_pending_calls),
            static_cast<unsigned long long>(m_requested_waits),
            static_cast<unsigned long long>(m_effective_waits),
            static_cast<unsigned long long>(m_ready_at_entry),
            static_cast<unsigned long long>(m_completed),
            static_cast<unsigned long long>(m_rejected),
            static_cast<unsigned long long>(m_still_pending),
            static_cast<unsigned long long>(m_wait_ns),
            static_cast<unsigned long long>(m_cancelled),
            static_cast<unsigned long long>(m_cancel_wait_ns));
        bool first = true;
        for (uint32_t source = 0u; source < k_sources; ++source)
        {
            for (uint32_t mask = 0u; mask < 64u; ++mask)
            {
                if (m_combinations[source][mask] == 0u)
                {
                    continue;
                }
                std::fprintf(output, "%s{\"source\":%u,\"mask\":%u,"
                    "\"calls\":%llu,\"controller_wait_ns\":%llu}",
                    first ? "" : ",", source, mask,
                    static_cast<unsigned long long>(m_combinations[source][mask]),
                    static_cast<unsigned long long>(m_wait_by_combination[source][mask]));
                first = false;
            }
        }
        std::fputs("]}", output);
    }
};

// Read-only entry-state classification, not a publication eligibility test.
// The completion still sets CIS1 even if the CPU cannot take an IRQ now.
constexpr uint32_t vif1_dependency_mask(uint32_t d_stat, uint32_t cpu_status,
    bool cpu_bound)
{
    constexpr uint32_t channel1 = 1u << 1u;
    constexpr uint32_t status_gate = (1u << 0u) | (1u << 16u);
    constexpr uint32_t exception_level = (1u << 1u) | (1u << 2u);
    constexpr uint32_t dmac_ip = 1u << 11u;
    const uint32_t pending = (d_stat & 0x03ffu) & ((d_stat >> 16u) & 0x03ffu);
    return ((d_stat & (channel1 << 16u)) != 0u ? 1u : 0u) |
        ((d_stat & channel1) != 0u ? 2u : 0u) |
        (pending != 0u ? 4u : 0u) |
        (cpu_bound && (cpu_status & status_gate) == status_gate &&
            (cpu_status & exception_level) == 0u ? 8u : 0u) |
        (cpu_bound && (cpu_status & dmac_ip) != 0u ? 16u : 0u) |
        (cpu_bound ? 32u : 0u);
}

struct s_vif1_dependency_profile
{
    struct s_bucket
    {
        uint64_t m_calls = 0u;
        uint64_t m_completed = 0u;
        uint64_t m_jobs = 0u;
        uint64_t m_wait_calls = 0u;
        uint64_t m_wait_ns = 0u;
        uint64_t m_max_jobs = 0u;
    };
    std::array<s_bucket, 64> m_buckets{};

    constexpr void record(uint32_t mask, bool completed, uint64_t jobs,
        uint64_t waits, uint64_t wait_ns)
    {
        auto& bucket = m_buckets[mask];
        ++bucket.m_calls;
        bucket.m_completed += completed;
        bucket.m_jobs += jobs;
        bucket.m_wait_calls += waits;
        bucket.m_wait_ns += wait_ns;
        if (jobs > bucket.m_max_jobs)
        {
            bucket.m_max_jobs = jobs;
        }
    }

    void write_json(FILE* output) const
    {
        std::fputs("{\"buckets\":[", output);
        bool first = true;
        for (uint32_t mask = 0u; mask < 64u; ++mask)
        {
            const auto& bucket = m_buckets[mask];
            if (bucket.m_calls == 0u)
            {
                continue;
            }
            std::fprintf(output, "%s{\"mask\":%u,\"calls\":%llu,"
                "\"completed\":%llu,\"collected_jobs\":%llu,"
                "\"wait_calls\":%llu,\"wait_ns\":%llu,\"max_jobs\":%llu}",
                first ? "" : ",", mask,
                static_cast<unsigned long long>(bucket.m_calls),
                static_cast<unsigned long long>(bucket.m_completed),
                static_cast<unsigned long long>(bucket.m_jobs),
                static_cast<unsigned long long>(bucket.m_wait_calls),
                static_cast<unsigned long long>(bucket.m_wait_ns),
                static_cast<unsigned long long>(bucket.m_max_jobs));
            first = false;
        }
        std::fputs("]}", output);
    }
};

static_assert(vif1_dependency_mask(1u << 17u, 0x10801u, true) == 57u);
static_assert(vif1_dependency_mask((1u << 17u) | 2u, 0x10803u, true) == 55u);
static_assert(vif1_dependency_mask(2u, 0u, false) == 2u);
static_assert([]()
{
    s_vif1_dependency_profile profile{};
    profile.record(57u, true, 400u, 400u, 12u);
    profile.record(57u, true, 100u, 100u, 4u);
    const auto& bucket = profile.m_buckets[57];
    return bucket.m_calls == 2u && bucket.m_completed == 2u &&
        bucket.m_jobs == 500u && bucket.m_max_jobs == 400u &&
        bucket.m_wait_calls == 500u && bucket.m_wait_ns == 16u;
}());

static_assert(vif1_join_reasons(true, 3u << 17u, 0x21u, 4u) == 63u);
static_assert(vif1_join_reasons(false, 1u << 18u, 1u, 0u) == 12u);
static_assert(vif1_join_reasons(false, 3u, 0u, 0u) == 0u);
static_assert([]()
{
    s_vif1_join_profile profile{};
    profile.observe(false, true, true, e_vif1_join_source::field, 63u);
    profile.observe(true, false, true, e_vif1_join_source::background, 12u);
    profile.observe(true, true, true, e_vif1_join_source::field, 63u);
    profile.observe(true, false, false, e_vif1_join_source::background, 0u);
    return profile.m_idle_calls == 1u && profile.m_pending_calls == 3u &&
        profile.m_requested_waits == 1u && profile.m_effective_waits == 2u &&
        profile.m_ready_at_entry == 1u && profile.m_combinations[1][12] == 1u &&
        profile.m_combinations[2][63] == 1u && profile.m_combinations[1][0] == 1u;
}());
} // namespace ee
