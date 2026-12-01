#pragma once

#include <array>
#include <cstdint>
#include <cstddef>
#include <span>

namespace ee
{
// Host CPU placement only. Select one allowed logical processor from
// each of two distinct physical cores within a reported L3 cache mask.
// An unavailable topology is not permission to guess SMT siblings.
inline constexpr std::array<uint64_t, 2> ee_select_shared_l3_cores(
    uint64_t allowed, std::span<const uint64_t> cores,
    std::span<const uint64_t> l3_caches)
{
    for (const uint64_t cache : l3_caches)
    {
        for (std::size_t i = 0; i < cores.size(); ++i)
        {
            const uint64_t first = cores[i] & cache & allowed;
            if (first == 0u)
            {
                continue;
            }
            for (std::size_t j = i + 1; j < cores.size(); ++j)
            {
                const uint64_t second = cores[j] & cache & allowed;
                if (second != 0u && (cores[i] & cores[j]) == 0u)
                {
                    return {first & (uint64_t{0} - first),
                            second & (uint64_t{0} - second)};
                }
            }
        }
    }
    return {};
}

namespace host_core_pair_test
{
inline constexpr std::array<uint64_t, 4> cores{3u, 12u, 48u, 192u};
inline constexpr std::array<uint64_t, 2> caches{15u, 240u};
static_assert(ee_select_shared_l3_cores(255u, cores, caches) ==
              std::array<uint64_t, 2>{1u, 4u});
static_assert(ee_select_shared_l3_cores(250u, cores, caches) ==
              std::array<uint64_t, 2>{2u, 8u});
static_assert(ee_select_shared_l3_cores(17u, cores, caches) ==
              std::array<uint64_t, 2>{});
static_assert(ee_select_shared_l3_cores(3u, cores, caches) ==
              std::array<uint64_t, 2>{});
} // namespace host_core_pair_test
} // namespace ee
