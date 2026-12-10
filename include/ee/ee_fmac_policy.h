#pragma once

#include <cstdint>

namespace ee
{
    // Semantic identity, independent of compiler version or optimisation.
    // Change the approximate token when its arithmetic contract changes.
#if defined(EE_NATIVE_EFU)
    inline constexpr char k_fmac_arithmetic_policy[] = "native-efu-x86-64-v9r1";
    inline constexpr std::uint32_t k_fmac_vu1_aot_abi = 0x8000001eu;
#elif defined(EE_NATIVE_ESTIMATE_X86_64)
    inline constexpr char k_fmac_arithmetic_policy[] = "native-estimate-x86-64-v8r1";
    inline constexpr std::uint32_t k_fmac_vu1_aot_abi = 0x8000001du;
#elif defined(EE_MIXED_NATIVE_ADD)
    inline constexpr char k_fmac_arithmetic_policy[] = "native-mixed-add-v7";
    inline constexpr std::uint32_t k_fmac_vu1_aot_abi = 0x8000001au;
#elif defined(EE_AGGRESSIVE_NATIVE_ARITHMETIC)
    inline constexpr char k_fmac_arithmetic_policy[] = "native-direct-mul-v6";
    inline constexpr std::uint32_t k_fmac_vu1_aot_abi = 0x80000019u;
#elif defined(EE_APPROXIMATE_FMAC_PRODUCT)
    inline constexpr char k_fmac_arithmetic_policy[] =
        "full-significand-native-root-conversion-add-mac-v5";
    inline constexpr std::uint32_t k_fmac_vu1_aot_abi = 0x80000018u;
#else
    inline constexpr char k_fmac_arithmetic_policy[] = "strict-booth-v1";
    inline constexpr std::uint32_t k_fmac_vu1_aot_abi = 20u;
#endif
}
