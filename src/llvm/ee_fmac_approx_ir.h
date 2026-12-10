#pragma once

#include "ee_cop1_mul_ir.h"
#include "ee_direct_mul_ir.h"
#include "../runtime/ee_vu_fmac4_ir.h"

#include <stdexcept>
#include <string>
#include <string_view>

namespace llvm
{
    // Experimental full-significand multiplication. Keep the PS2 integer
    // exponent, sign, saturation and zero rules; omit the hardware-specific
    // truncated Booth correction. This deliberately changes guest results.
    // Do not add fast-math flags or fuse multiply/accumulate operations.
    inline std::string approximate_fmac_product(std::string_view strict,
        std::string_view old_region, std::string_view new_region)
    {
        std::string result(strict);
        const auto offset = result.find(old_region);
        if (offset == std::string::npos ||
            result.find(old_region, offset + old_region.size()) != std::string::npos)
        {
            throw std::runtime_error("FMAC approximation source pattern differs");
        }
        result.replace(offset, old_region.size(), new_region);
        return result;
    }

    inline std::string approximate_cop1_mul_ir()
    {
        return approximate_fmac_product(k_ee_cop1_mul_ir, R"IR(  ; Subtracting at most 2^15 cannot cross a 2^23 truncation boundary
  ; unless the low 23 bits are strictly below 2^15. Keep the original
  ; asymmetric Booth calculation off the common path.
  %low23 = and i64 %full, 8388607
  %needs_correction = icmp ult i64 %low23, 32768
  br i1 %needs_correction, label %correct, label %normalize
correct:
  %corrected = call i64 @ee_cop1_mul_correct(i32 %ma, i32 %mb, i64 %full)
  br label %normalize
normalize:
  %product = phi i64 [ %full, %multiply ], [ %corrected, %correct ]
)IR",
            R"IR(  %product = or i64 %full, 0
)IR");
    }

    inline std::string approximate_vu_fmac4_ir()
    {
        return approximate_fmac_product(k_vu_fmac4_ir, R"IR(  ; Only product bits 15..22 determine whether subtracting 2^15
  ; could cross the truncation boundary. A packed 32-bit zero test
  ; avoids wide compares and discards no observable product bits.
  %full_low = trunc <4 x i64> %full to <4 x i32>
  %boundary_bits = and <4 x i32> %full_low, <i32 8355840, i32 8355840, i32 8355840, i32 8355840>
  %boundary = icmp eq <4 x i32> %boundary_bits, zeroinitializer
  %nonzero = xor <4 x i1> %zero, <i1 true, i1 true, i1 true, i1 true>
  %needs = and <4 x i1> %boundary, %nonzero
  %mask = bitcast <4 x i1> %needs to i4
  %any = icmp ne i4 %mask, 0
  br i1 %any, label %correct, label %normalize
correct:
  %corrected = call <4 x i64> @vu_mul_correct4(<4 x i32> %ma, <4 x i32> %mb, <4 x i64> %full, <4 x i1> %needs)
  br label %normalize
normalize:
  %product = phi <4 x i64> [ %full, %entry ], [ %corrected, %correct ]
)IR",
            R"IR(  %nonzero = xor <4 x i1> %zero, <i1 true, i1 true, i1 true, i1 true>
  %product = or <4 x i64> %full, zeroinitializer
)IR");
    }

    inline std::string aggressive_cop1_mul_ir()
    {
        return approximate_fmac_product(approximate_cop1_mul_ir(),
            "define internal { i32, i1, i1 } @ee_cop1_mul_bits(i32 %lhs, i32 %rhs) {",
            "define internal { i32, i1, i1 } @ee_v5_mul_bits(i32 %lhs, i32 %rhs) noinline {") +
            k_ee_direct_mul_ir;
    }

    inline std::string aggressive_vu_fmac4_ir()
    {
        return approximate_fmac_product(approximate_vu_fmac4_ir(),
            "define internal { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mul4(<4 x i32> %lhs, <4 x i32> %rhs) alwaysinline {",
            "define internal { <4 x i32>, <4 x i1>, <4 x i1> } @vu_v5_mul4(<4 x i32> %lhs, <4 x i32> %rhs) noinline {") +
            k_vu_direct_mul4_ir;
    }

    inline void append_selected_cop1_mul_ir(std::string& output)
    {
#if defined(EE_AGGRESSIVE_NATIVE_ARITHMETIC)
        output += aggressive_cop1_mul_ir();
#elif defined(EE_APPROXIMATE_FMAC_PRODUCT)
        output += approximate_cop1_mul_ir();
#else
        output += k_ee_cop1_mul_ir;
#endif
    }

    inline void append_selected_vu_fmac4_ir(std::string& output)
    {
#if defined(EE_AGGRESSIVE_NATIVE_ARITHMETIC)
        output += aggressive_vu_fmac4_ir();
#elif defined(EE_APPROXIMATE_FMAC_PRODUCT)
        output += approximate_vu_fmac4_ir();
#else
        output += k_vu_fmac4_ir;
#endif
    }
}
