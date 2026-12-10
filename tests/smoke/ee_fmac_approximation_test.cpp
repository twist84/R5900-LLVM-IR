#include "ee_fmac_approx_ir.h"
#include "ee_native_root_ir.h"
#include "ee_native_conversion_ir.h"
#include "ee_native_add_ir.h"
#include "ee_vu0_macro_ir.h"
#include "ee_vu_fmac_fp.h"
#include "ee_vu1_aot.h"
#include "ee_fmac_policy.h"
#include "ee_fma_target.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace
{
    using ee::vu_fmac_fp::s_fmac_result;

    void require(bool value, const char* message)
    {
        if (!value)
        {
            throw std::runtime_error(message);
        }
    }

    s_fmac_result approximate(std::uint32_t a, std::uint32_t b)
    {
        const int ea = static_cast<int>((a >> 23u) & 255u);
        const int eb = static_cast<int>((b >> 23u) & 255u);
        const auto sign = (a ^ b) & 0x80000000u;
        if (ea == 0 || eb == 0)
        {
            return {sign, false, false};
        }
        const auto ma = (a & 0x7fffffu) | 0x800000u;
        const auto mb = (b & 0x7fffffu) | 0x800000u;
        const auto product = static_cast<std::uint64_t>(ma) * mb;
        const bool wide = (product >> 47u) != 0;
        const int exponent = ea + eb - 127 + static_cast<int>(wide);
        if (exponent > 255)
        {
            return {sign | 0x7fffffffu, true, false};
        }
        if (exponent <= 0)
        {
            return {sign, false, true};
        }
        const auto fraction = static_cast<std::uint32_t>(product >> (wide ? 24u : 23u)) & 0x7fffffu;
        return {sign | (static_cast<std::uint32_t>(exponent) << 23u) | fraction, false, false};
    }

    std::uint32_t next(std::uint32_t& seed)
    {
        seed ^= seed << 13u;
        seed ^= seed >> 17u;
        seed ^= seed << 5u;
        return seed;
    }

    const std::uint32_t* opposite_metadata()
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        static constexpr std::uint32_t opposite = 20u;
#else
        static constexpr std::uint32_t opposite = 0x80000018u;
#endif
        return &opposite;
    }

    const std::uint8_t* unexpected_code()
    {
        throw std::runtime_error("opposite policy code was read");
    }

    void test_fma_target_contract()
    {
        // Exercise every subset of the required CPUID bits and every
        // low XCR0 state, including SSE-only and AVX-only refusal.
        constexpr std::uint32_t flags[] = {
            ee::k_fma_cpuid, ee::k_xsave_cpuid, ee::k_osxsave_cpuid, ee::k_avx_cpuid
        };
        for (std::uint32_t subset = 0u; subset < 16u; ++subset)
        {
            std::uint32_t ecx = 0u;
            for (std::uint32_t bit = 0u; bit < 4u; ++bit)
            {
                if ((subset & (1u << bit)) != 0u)
                {
                    ecx |= flags[bit];
                }
            }
            require(ee::fma_xsave_admitted(ecx) == (subset == 15u), "FMA CPUID admission differs");
            for (std::uint64_t xcr0 = 0u; xcr0 < 16u; ++xcr0)
            {
                const bool expected = subset == 15u && (xcr0 & 6u) == 6u;
                require(ee::fma_host_admitted(ecx, xcr0) == expected, "FMA host admission differs");
                require(!ee::fused_target_admitted(ee::e_fma_target::generic, expected),
                    "generic target admitted FMA");
                require(ee::fused_target_admitted(ee::e_fma_target::x86_avx_fma, expected) == expected,
                    "explicit FMA target admission differs");
            }
        }
        const bool host_fma = ee::host_has_fma();
        require(!ee::fused_target_admitted(ee::e_fma_target::generic, host_fma),
            "generic target admitted actual host FMA");
    }

    void test_policy_admission()
    {
#if defined(EE_NATIVE_EFU)
        require(ee::k_vu1_aot_abi == 0x8000001eu, "native EFU ABI differs");
        require(std::string_view(ee::k_fmac_arithmetic_policy) ==
            "native-efu-x86-64-v9r1", "native EFU policy differs");
#elif defined(EE_NATIVE_ESTIMATE_X86_64)
        require(ee::k_vu1_aot_abi == 0x8000001du, "estimate ABI differs");
        require(std::string_view(ee::k_fmac_arithmetic_policy) ==
            "native-estimate-x86-64-v8r1", "estimate policy differs");
#elif defined(EE_MIXED_NATIVE_ADD)
        require(ee::k_vu1_aot_abi == 0x8000001au, "mixed-add ABI differs");
        require(std::string_view(ee::k_fmac_arithmetic_policy) ==
            "native-mixed-add-v7", "mixed-add policy differs");
#elif defined(EE_AGGRESSIVE_NATIVE_ARITHMETIC)
        require(ee::k_vu1_aot_abi == 0x80000019u, "aggressive ABI differs");
        require(std::string_view(ee::k_fmac_arithmetic_policy) ==
            "native-direct-mul-v6", "aggressive policy differs");
#elif defined(EE_APPROXIMATE_FMAC_PRODUCT)
        require(ee::k_vu1_aot_abi == 0x80000018u, "approximate ABI differs");
        require(std::string_view(ee::k_fmac_arithmetic_policy) ==
            "full-significand-native-root-conversion-add-mac-v5", "approximate policy differs");
#else
        require(ee::k_vu1_aot_abi == 20u, "strict ABI changed");
        require(std::string_view(ee::k_fmac_arithmetic_policy) ==
            "strict-booth-v1", "strict policy differs");
#endif
        const ee::t_vu1_aot_entry unexpected_entry =
            [](auto...) -> std::uint32_t
            {
                throw std::runtime_error("opposite policy entry was invoked");
            };
        const ee::s_vu1_aot_exports exports{
            opposite_metadata, unexpected_code, unexpected_entry, nullptr
        };
        const ee::s_vu1_aot_table table{ee::k_vu1_aot_table_version, 1u, &exports};
        ee::c_ee_vu1_aot backend;
        std::string error;
        require(!backend.register_table(&table, &error), "opposite policy admitted");
        require(error == "VU1 AOT ABI mismatch", "wrong admission rejection");
        require(backend.program_count() == 0u, "opposite policy published");
        const ee::s_vu1_aot_exports add_exports{
            []() -> const std::uint32_t*
            {
                static constexpr std::uint32_t previous = 0x80000017u;
                return &previous;
            }, unexpected_code, unexpected_entry, nullptr
        };
        const ee::s_vu1_aot_table add_table{ee::k_vu1_aot_table_version, 1u, &add_exports};
        require(!backend.register_table(&add_table, &error) &&
            error == "VU1 AOT ABI mismatch" && backend.program_count() == 0u,
            "previous ADD/SUB ABI admitted");
        const ee::s_vu1_aot_exports conversion_exports{
            []() -> const std::uint32_t*
            {
                static constexpr std::uint32_t previous = 0x80000016u;
                return &previous;
            }, unexpected_code, unexpected_entry, nullptr
        };
        const ee::s_vu1_aot_table conversion_table{ee::k_vu1_aot_table_version, 1u, &conversion_exports};
        require(!backend.register_table(&conversion_table, &error) &&
            error == "VU1 AOT ABI mismatch" && backend.program_count() == 0u,
            "previous conversion ABI admitted");
        const ee::s_vu1_aot_exports root_exports{
            []() -> const std::uint32_t*
            {
                static constexpr std::uint32_t previous = 0x80000015u;
                return &previous;
            }, unexpected_code, unexpected_entry, nullptr
        };
        const ee::s_vu1_aot_table root_table{ee::k_vu1_aot_table_version, 1u, &root_exports};
        require(!backend.register_table(&root_table, &error) &&
            error == "VU1 AOT ABI mismatch" && backend.program_count() == 0u,
            "previous root ABI admitted");
        const ee::s_vu1_aot_exports previous_exports{
            []() -> const std::uint32_t*
            {
                static constexpr std::uint32_t previous = 0x80000014u;
                return &previous;
            }, unexpected_code, unexpected_entry, nullptr
        };
        const ee::s_vu1_aot_table previous_table{ee::k_vu1_aot_table_version, 1u, &previous_exports};
        require(!backend.register_table(&previous_table, &error) &&
            error == "VU1 AOT ABI mismatch" && backend.program_count() == 0u,
            "previous approximate ABI admitted");
    }

    void test()
    {
        test_policy_admission();
        const auto scalar = llvm::approximate_cop1_mul_ir();
        const auto packed = llvm::approximate_vu_fmac4_ir();
        require(scalar.find("call i64 @ee_cop1_mul_correct(") == scalar.npos &&
            packed.find("call <4 x i64> @vu_mul_correct4(") == packed.npos &&
            scalar.find("%product = or i64 %full, 0") != scalar.npos &&
            packed.find("%product = or <4 x i64> %full, zeroinitializer") != packed.npos,
            "approximate IR retains the correction branch");
        std::string selected;
        llvm::append_selected_cop1_mul_ir(selected);
#if defined(EE_AGGRESSIVE_NATIVE_ARITHMETIC)
        require(selected == llvm::aggressive_cop1_mul_ir(), "aggressive scalar mode not selected");
#elif defined(EE_APPROXIMATE_FMAC_PRODUCT)
        require(selected == scalar, "approximate mode not selected");
#else
        require(selected == llvm::k_ee_cop1_mul_ir, "strict default changed");
#endif
        selected.clear();
        llvm::append_selected_vu_fmac4_ir(selected);
#if defined(EE_AGGRESSIVE_NATIVE_ARITHMETIC)
        require(selected == llvm::aggressive_vu_fmac4_ir(), "aggressive packed mode not selected");
#elif defined(EE_APPROXIMATE_FMAC_PRODUCT)
        require(selected == packed, "approximate packed mode not selected");
#else
        require(selected == llvm::k_vu_fmac4_ir, "strict packed default changed");
#endif
        selected.clear();
        llvm::append_selected_cop1_root_ir(selected);
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
#ifdef EE_NATIVE_ESTIMATE_X86_64
        require(selected.find("call i32 @estimate_div_bits(i32 %a, i32 %b, i1 true)") != selected.npos &&
            selected.find("call i32 @estimate_rsqrt_bits(i32 %a, i32 %b, i1 true)") != selected.npos &&
            selected.find("@llvm.x86.sse.rcp.ss(") != selected.npos &&
            selected.find("@llvm.x86.sse.rsqrt.ss(") != selected.npos,
            "refined estimate policy not selected");
#else
        require(selected == llvm::k_ee_native_root_ir, "prior root policy changed");
#endif
        require(selected.find("@llvm.sqrt.f32") != selected.npos &&
            selected.find("fdiv float") != selected.npos &&
            selected.find("@ee_cop1_radix_step") == selected.npos,
            "native root policy not selected");
        std::string ee_preamble = "declare float @llvm.sqrt.f32(float)\n";
        llvm::append_selected_cop1_root_ir(ee_preamble);
        require(ee_preamble.find("declare float @llvm.sqrt.f32(float)", 1u) == ee_preamble.npos &&
            ee_preamble.find("define internal i32 @native_root(") != ee_preamble.npos,
            "EE native root declaration duplicated or helper missing");
#else
        require(selected == llvm::k_ee_cop1_rsqrt_ir, "strict root default changed");
#endif
        selected.clear();
        llvm::append_selected_native_conversion_ir(selected);
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        require(selected == llvm::k_ee_native_conversion_ir &&
            selected.find("fptosi <4 x float>") != selected.npos &&
            selected.find("sitofp <4 x i32>") != selected.npos,
            "native conversion policy not selected");
#else
        require(selected.empty(), "strict conversion default changed");
#endif
        const auto vu0 = llvm::make_vu0_macro_ir();
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        require(vu0.find("call <4 x i32> @native_vu_from_fixed4(") != vu0.npos &&
            vu0.find("call <4 x i32> @native_vu_to_fixed4(") != vu0.npos,
            "VU0 native conversion calls missing");
#else
        require(vu0.find("call <4 x i32> @ee_vu0_ir_from_fixed4(") != vu0.npos &&
            vu0.find("call <4 x i32> @ee_vu0_ir_to_fixed4(") != vu0.npos &&
            vu0.find("@native_vu_") == vu0.npos, "strict VU0 conversion changed");
#endif
        selected.clear();
        llvm::append_selected_cop1_add_ir(selected);
        std::string selected_scalar, selected_packed;
        llvm::append_selected_vu_fmac_ir(selected_scalar);
        llvm::append_selected_vu_fmac4_with_add_ir(selected_packed);
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        require(std::string_view(llvm::selected_cop1_add_name()) == "ee_native_add_bits" &&
            selected.find("fadd float") != selected.npos &&
            selected.find("fsub float") != selected.npos &&
            selected_scalar.find("%sum = call { i32, i1, i1 } @ee_native_add_bits(") != selected_scalar.npos &&
            selected_scalar.find("%acc_sum = call { i32, i1, i1 } @ee_cop1_add_bits(") != selected_scalar.npos &&
            selected_packed.find("fadd <4 x float>") != selected_packed.npos &&
            selected_packed.find("%acc_sum = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_add4(") != selected_packed.npos &&
            vu0.find("%inactive_value = select i1 %plain_add") != vu0.npos,
            "native ADD/SUB selection or strict MAC differs");
#ifdef EE_MIXED_NATIVE_ADD
        require(selected_packed.find("%sum = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mixed_add4(") != selected_packed.npos &&
            selected_packed.find("@vu_native_add4(") == selected_packed.npos,
            "mixed packed ADD/SUB selection differs");
#else
        require(selected_packed.find("@vu_mixed_add4(") == selected_packed.npos,
            "mixed packed ADD/SUB unexpectedly selected");
#endif
#else
        require(std::string_view(llvm::selected_cop1_add_name()) == "ee_cop1_add_bits" &&
            selected == llvm::k_ee_cop1_add_ir && selected_scalar == llvm::k_vu_fmac_ir &&
            selected_packed == llvm::k_vu_fmac4_ir &&
            vu0.find("%inactive_value") == vu0.npos, "strict ADD/SUB default changed");
#endif
        std::string selected_mac;
        llvm::append_selected_cop1_mac_ir(selected_mac);
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        require(selected.find("call") != selected.npos &&
            selected.find("fmul float") != selected.npos &&
            selected.find("%cancel") != selected.npos &&
            selected.find("%biased = add i32 %delta, 8388608") != selected.npos &&
            selected.find("%near = icmp ule i32 %biased, 16777216") != selected.npos &&
            selected_packed.find("%biased = add <4 x i32> %delta") != selected_packed.npos &&
            selected_packed.find("%near = icmp ule <4 x i32> %biased") != selected_packed.npos &&
            selected_scalar.find("@vu_fmac_prior(") != selected_scalar.npos &&
            selected_packed.find("@vu_fmac4_prior(") != selected_packed.npos &&
            selected_packed.find("fmul <4 x float>") != selected_packed.npos &&
            selected_mac.find("@ee_cop1_mac_bits_prior(") != selected_mac.npos &&
            selected_mac.find("i1 %acc_overflow)") != selected_mac.npos,
            "native MAC selection or fallback missing");
#else
        require(selected_mac == llvm::k_ee_cop1_mac_ir, "strict COP1 MAC changed");
#endif
        std::uint64_t differences = 0;
        std::uint64_t range_differences = 0;
        std::uint64_t tested = 0;
        const auto compare = [&](std::uint32_t a, std::uint32_t b)
        {
            const auto exact = ee::vu_fmac_fp::mul(a, b);
            const auto fast = approximate(a, b);
            ++tested;
            require(((exact.m_bits ^ fast.m_bits) & 0x80000000u) == 0u, "product sign differs");
            if (exact.m_bits != fast.m_bits)
            {
                ++differences;
            }
            if (exact.m_overflow != fast.m_overflow || exact.m_underflow != fast.m_underflow)
            {
                ++range_differences;
                // Only a normalization-boundary rounding difference may
                // alter the range classification; report, never hide it.
                const int ea = static_cast<int>((a >> 23u) & 255u);
                const int eb = static_cast<int>((b >> 23u) & 255u);
                require(ea + eb == 127 || ea + eb == 382, "unexpected range difference");
            }
            else if (!exact.m_overflow && !exact.m_underflow)
            {
                const auto left = exact.m_bits & 0x7fffffffu;
                const auto right = fast.m_bits & 0x7fffffffu;
                require(right >= left && right - left <= 1u, "product differs by more than one encoding step");
            }
        };
        const std::array<std::uint32_t, 12> edges{0u, 1u, 0x80000000u, 0x007fffffu,
            0x00800000u, 0x00800001u, 0x3f800000u, 0x3f800001u, 0x7f7fffffu,
            0x7f800000u, 0x7fffffffu, 0xffffffffu};
        for (const auto a : edges)
        {
            for (const auto b : edges)
            {
                compare(a, b);
            }
        }
        std::uint32_t seed = 5900u;
        for (std::size_t i = 0; i < 1000000u; ++i)
        {
            const auto a = next(seed);
            const auto b = next(seed);
            compare(a, b);
            compare((a & 0x807fffffu) | 0x3f800000u, (b & 0x807fffffu) | 0x3f800000u);
        }
        // Deliberately exercise normalization thresholds at both range
        // boundaries, rather than expecting uniform random inputs to hit them.
        for (std::uint32_t ma = 0x800001u; ma < 0x1000000u; ma += 127u)
        {
            const auto mb = static_cast<std::uint32_t>((1ull << 47u) / ma);
            if (mb >= 0x800000u && mb < 0xffffffu)
            {
                for (const std::uint32_t delta : {0u, 1u})
                {
                    compare((63u << 23u) | (ma & 0x7fffffu),
                        (64u << 23u) | ((mb + delta) & 0x7fffffu));
                    compare((191u << 23u) | (ma & 0x7fffffu),
                        (191u << 23u) | ((mb + delta) & 0x7fffffu));
                }
            }
        }
        require(differences > 0u, "test did not exercise approximation");
        std::cout << "FMAC product observation: tested=" << tested << " changed=" << differences
            << " range_changed=" << range_differences << '\n';
    }
}

int main()
{
    try
    {
        test_fma_target_contract();
        test();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
