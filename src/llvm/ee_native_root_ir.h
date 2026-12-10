#pragma once

#include "ee_cop1_rsqrt_ir.h"
#include "ee_estimate_div_ir.h"
#include "ee_fmac_approx_ir.h"

#include <string>
#include <string_view>

namespace llvm
{
    // Qualified normalized binary32 arithmetic. Guest exponent 255 is
    // finite; guest zero/saturation and sign classification are explicit.
    inline constexpr char k_ee_native_root_ir[] = R"IR(
declare float @llvm.sqrt.f32(float)

; The PS2 treats exponent 255 as finite and exponent zero as zero.
; Scale the absolute root input into [1,4); output exponent is restored
; with integer arithmetic, independent of host FTZ/DAZ for these values.
define internal i32 @normalized_root_input(i32 %raw, i32 %exp) alwaysinline {
  %parity = and i32 %exp, 1
  %base = sub i32 128, %parity
  %exponent = shl i32 %base, 23
  %fraction = and i32 %raw, 8388607
  %bits = or i32 %exponent, %fraction
  ret i32 %bits
}
define internal i32 @native_root(i32 %raw) alwaysinline {
  %shift = lshr i32 %raw, 23
  %exp = and i32 %shift, 255
  %zero = icmp eq i32 %exp, 0
  %scaled = call i32 @normalized_root_input(i32 %raw, i32 %exp)
  %input = bitcast i32 %scaled to float
  %root = call float @llvm.sqrt.f32(float %input)
  %bits = bitcast float %root to i32
  %twice = add i32 %exp, 127
  %root_exp = lshr i32 %twice, 1
  %delta = sub i32 %root_exp, 127
  %adjustment = shl i32 %delta, 23
  %restored = add i32 %bits, %adjustment
  %result = select i1 %zero, i32 0, i32 %restored
  ret i32 %result
}

; Pack an intermediate positive normal binary32 magnitude with a
; separately calculated guest exponent adjustment, sign and zero rules.
define internal i32 @pack_quotient(float %value, i32 %delta, i32 %sign,
    i1 %num_zero, i1 %den_zero) alwaysinline {
  %raw = bitcast float %value to i32
  %host_exp = lshr i32 %raw, 23
  %exp = add i32 %host_exp, %delta
  %fraction = and i32 %raw, 8388607
  %exp_bits = shl i32 %exp, 23
  %normal = or i32 %exp_bits, %fraction
  %underflow = icmp slt i32 %exp, 1
  %overflow = icmp sgt i32 %exp, 255
  %flush = or i1 %num_zero, %underflow
  %bounded = select i1 %overflow, i32 2147483647, i32 %normal
  %nonzero = select i1 %flush, i32 0, i32 %bounded
  %absolute = select i1 %den_zero, i32 2147483647, i32 %nonzero
  %result = or i32 %absolute, %sign
  ret i32 %result
}
define internal i32 @native_quotient(i32 %a, i32 %b) alwaysinline {
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %af = and i32 %a, 8388607
  %bf = and i32 %b, 8388607
  %ab = or i32 %af, 1065353216
  %bb = or i32 %bf, 1065353216
  %ax = bitcast i32 %ab to float
  %bx = bitcast i32 %bb to float
  %quotient = fdiv float %ax, %bx
  %delta = sub i32 %ae, %be
  %xor = xor i32 %a, %b
  %sign = and i32 %xor, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta,
    i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
}
define internal i32 @native_rsqrt(i32 %a, i32 %b) alwaysinline {
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %af = and i32 %a, 8388607
  %ab = or i32 %af, 1065353216
  %ax = bitcast i32 %ab to float
  %scaled = call i32 @normalized_root_input(i32 %b, i32 %be)
  %x = bitcast i32 %scaled to float
  %root = call float @llvm.sqrt.f32(float %x)
  %quotient = fdiv float %ax, %root
  %twice = add i32 %be, 127
  %root_exp = lshr i32 %twice, 1
  %delta = sub i32 %ae, %root_exp
  %sign = and i32 %a, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta,
    i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
}

define internal i32 @ee_cop1_radix_root(i32 %raw) alwaysinline {
  %result = call i32 @native_root(i32 %raw)
  ret i32 %result
}
define internal i32 @ee_cop1_radix_quotient(i32 %a, i32 %b) alwaysinline {
  %result = call i32 @native_quotient(i32 %a, i32 %b)
  ret i32 %result
}
define internal i32 @ee_cop1_rsqrt_bits(i32 %a, i32 %b) alwaysinline {
  %result = call i32 @native_rsqrt(i32 %a, i32 %b)
  ret i32 %result
}
)IR";

    inline void append_selected_cop1_root_ir(std::string& output)
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        // EE's common module preamble already declares sqrt; VU1 starts
        // with an empty module. Preserve exactly one declaration in either.
        constexpr std::string_view declaration = "declare float @llvm.sqrt.f32(float)";
#ifdef EE_NATIVE_ESTIMATE_X86_64
        // This explicitly selected policy emits x86-64-only IR.
        // Retain the complete prior native quotient/root for refusal.
        auto selected = approximate_fmac_product(k_ee_native_root_ir,
            "%result = call i32 @native_quotient(i32 %a, i32 %b)",
            "%result = call i32 @estimate_div_bits(i32 %a, i32 %b, i1 true)");
        selected = approximate_fmac_product(selected,
            "%result = call i32 @native_rsqrt(i32 %a, i32 %b)",
            "%result = call i32 @estimate_rsqrt_bits(i32 %a, i32 %b, i1 true)");
        selected += k_ee_estimate_div_ir;
        const std::string_view body(selected);
#else
        const std::string_view body(k_ee_native_root_ir);
#endif
        const auto start = body.find(declaration);
        if (output.find(declaration) != std::string::npos)
        {
            output.append(body.substr(start + declaration.size()));
        }
        else
        {
            output += body;
        }
#else
        output += k_ee_cop1_rsqrt_ir;
#endif
    }
}
