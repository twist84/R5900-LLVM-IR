#include "ee_runtime.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace
{
using t_guest = uint32_t (*)(ee::s_ee_cpu_state*, ee::s_ee_runtime*, uint32_t);
constexpr uint32_t k_entry_pc = 0x00130000u;

struct s_bench_result
{
    uint64_t m_elapsed_ns;
    uint64_t m_cpu_digest;
    uint64_t m_vu_digest;
    uint64_t m_attempts;
    uint64_t m_slots;
    uint64_t m_calls;
    uint32_t m_pc;
    uint32_t m_exit;
};

static_assert(std::is_standard_layout_v<s_bench_result>);
static_assert(sizeof(s_bench_result) == 56u);

[[gnu::noinline]] uint32_t quiet_sync(void*, ee::s_ee_cpu_state*,
    ee::s_ee_vu0_state*, uint32_t, uint32_t)
{
    return 0u;
}

[[gnu::noinline]] uint32_t counted_sync(void* user, ee::s_ee_cpu_state*,
    ee::s_ee_vu0_state*, uint32_t mode, uint32_t)
{
    if (mode != 1u)
    {
        return 3u;
    }
    ++*static_cast<uint64_t*>(user);
    return 0u;
}

uint64_t next_word(uint64_t& seed)
{
    seed ^= seed << 13u;
    seed ^= seed >> 7u;
    seed ^= seed << 17u;
    return seed;
}

uint64_t digest(const void* data, std::size_t bytes)
{
    const auto* p = static_cast<const unsigned char*>(data);
    uint64_t value = 14695981039346656037ull;
    for (std::size_t i = 0u; i < bytes; ++i)
    {
        value ^= p[i];
        value *= 1099511628211ull;
    }
    return value;
}
}

// Separate native translation unit; the JIT cannot inline the host callback.
// No Python callbacks or Python iteration inside the measured region.
extern "C" uint32_t vu0_sync_bench(t_guest guest, uint32_t length,
    uint32_t offer, uint64_t seed, uint32_t warmup, uint32_t iterations,
    uint32_t count_calls, s_bench_result* out)
{
    if (guest == nullptr || out == nullptr || seed == 0u ||
        length < 2u || length > 32u || iterations == 0u)
    {
        return 1u;
    }

    static_assert(std::is_trivially_copyable_v<ee::s_ee_cpu_state>);
    static_assert(std::is_trivially_copyable_v<ee::s_ee_vu0_state>);
    ee::s_ee_cpu_state cpu{};
    ee::s_ee_vu0_state vu{};
    ee::s_ee_runtime rt{};
    std::memset(&cpu, 0, sizeof(cpu));
    std::memset(&vu, 0, sizeof(vu));

    for (uint32_t i = 1u; i < 32u; ++i)
    {
        cpu.m_gpr[i].m_lo = next_word(seed);
        cpu.m_gpr[i].m_hi = next_word(seed);
        cpu.m_vu0[i].m_lo = next_word(seed);
        cpu.m_vu0[i].m_hi = next_word(seed);
        vu.m_vi[i] = static_cast<uint32_t>(next_word(seed));
    }
    vu.m_acc.m_lo = next_word(seed);
    vu.m_acc.m_hi = next_word(seed);
    vu.m_mac_flags = static_cast<uint32_t>(next_word(seed)) & 0xffffu;
    vu.m_status_flags = static_cast<uint32_t>(next_word(seed)) & 0xfffu;
    vu.m_acc_overflow_mask = static_cast<uint32_t>(next_word(seed)) & 15u;

    uint64_t calls = 0u;
    rt.m_vu0_state = &vu;
    rt.m_vu0_user = count_calls != 0u ? &calls : nullptr;
    rt.m_vu0_sync = count_calls != 0u ? counted_sync : quiet_sync;
    const uint32_t expected_pc = k_entry_pc + length * 4u;
    const auto invoke = [&]()
    {
        cpu.m_pc = k_entry_pc;
        cpu.m_exit_reason = 0u;
        const uint32_t result = guest(&cpu, &rt, offer);
        return result == 3u && cpu.m_exit_reason == 3u &&
            cpu.m_pc == expected_pc;
    };
    for (uint32_t i = 0u; i < warmup; ++i)
    {
        if (!invoke())
        {
            return 2u;
        }
    }
    const auto begin = std::chrono::steady_clock::now();
    for (uint32_t i = 0u; i < iterations; ++i)
    {
        if (!invoke())
        {
            return 3u;
        }
    }
    const auto end = std::chrono::steady_clock::now();

    // State evolves across invocations. Digest outside the timing window.
    out->m_elapsed_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
    out->m_cpu_digest = digest(&cpu, sizeof(cpu));
    out->m_vu_digest = digest(&vu, sizeof(vu));
    out->m_attempts = rt.m_guest_instruction_attempts;
    out->m_slots = rt.m_reference_instruction_slots;
    out->m_calls = calls;
    out->m_pc = cpu.m_pc;
    out->m_exit = cpu.m_exit_reason;
    return 0u;
}
