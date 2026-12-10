#pragma once

#include <cstdint>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#endif

namespace ee
{
    // A future fused policy must bind the native compiler target to
    // the execution host. An emitter's CPU alone is not that contract.
    enum class e_fma_target : std::uint8_t
    {
        generic,
        x86_avx_fma
    };

    inline constexpr std::uint32_t k_fma_cpuid = 1u << 12u;
    inline constexpr std::uint32_t k_xsave_cpuid = 1u << 26u;
    inline constexpr std::uint32_t k_osxsave_cpuid = 1u << 27u;
    inline constexpr std::uint32_t k_avx_cpuid = 1u << 28u;
    inline constexpr std::uint32_t k_fma_cpuid_mask =
        k_fma_cpuid | k_xsave_cpuid | k_osxsave_cpuid | k_avx_cpuid;

    inline constexpr bool fma_xsave_admitted(std::uint32_t ecx)
    {
        return (ecx & k_fma_cpuid_mask) == k_fma_cpuid_mask;
    }

    inline constexpr bool fma_host_admitted(std::uint32_t ecx, std::uint64_t xcr0)
    {
        return fma_xsave_admitted(ecx) && (xcr0 & 6u) == 6u;
    }

    inline constexpr bool fused_target_admitted(e_fma_target target,
        bool host_fma)
    {
        return target == e_fma_target::x86_avx_fma && host_fma;
    }

    // This checks FMA3 and usable XMM/YMM OS state, not all of x86-64-v3.
    // XGETBV is never executed before checking XSAVE and OSXSAVE.
    inline bool host_has_fma()
    {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        int registers[4]{};
        __cpuid(registers, 0);
        if (registers[0] < 1)
        {
            return false;
        }
        __cpuid(registers, 1);
        const auto ecx = static_cast<std::uint32_t>(registers[2]);
        if (!fma_xsave_admitted(ecx))
        {
            return false;
        }
        return fma_host_admitted(ecx, _xgetbv(0));
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
        unsigned int eax{}, ebx{}, ecx{}, edx{};
        if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx) || !fma_xsave_admitted(ecx))
        {
            return false;
        }
        std::uint32_t low{}, high{};
        __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0u));
        const auto xcr0 = (static_cast<std::uint64_t>(high) << 32u) | low;
        return fma_host_admitted(ecx, xcr0);
#else
        return false;
#endif
    }
}
