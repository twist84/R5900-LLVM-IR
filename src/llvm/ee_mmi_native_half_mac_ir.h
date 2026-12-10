#pragma once

namespace llvm
{
    // Development-only exact MMI2 halfword candidates. Bank order is
    // LO0, HI0, LO1, HI1, each with two independent wrapping i32 words.
    // PHMADH/PHMSBH preserve the existing model's odd words.
    // Guest rd contains the four even accumulator words.
    inline constexpr char k_mmi_native_half_mac_ir[] = R"IR(
define internal <8 x i32> @native_pmaddh(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior) alwaysinline {
  %aw = sext <8 x i16> %a to <8 x i32>
  %bw = sext <8 x i16> %b to <8 x i32>
  %products = mul <8 x i32> %aw, %bw
  %result = add <8 x i32> %prior, %products
  ret <8 x i32> %result
}

define internal <8 x i32> @native_pmsubh(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior) alwaysinline {
  %aw = sext <8 x i16> %a to <8 x i32>
  %bw = sext <8 x i16> %b to <8 x i32>
  %products = mul <8 x i32> %aw, %bw
  %result = sub <8 x i32> %prior, %products
  ret <8 x i32> %result
}

define internal <8 x i32> @native_phmadh(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior) alwaysinline {
  %aw = sext <8 x i16> %a to <8 x i32>
  %bw = sext <8 x i16> %b to <8 x i32>
  %products = mul <8 x i32> %aw, %bw
  %even = shufflevector <8 x i32> %products, <8 x i32> poison, <4 x i32> <i32 0, i32 2, i32 4, i32 6>
  %odd = shufflevector <8 x i32> %products, <8 x i32> poison, <4 x i32> <i32 1, i32 3, i32 5, i32 7>
  %low = add <4 x i32> %even, %odd
  %result = shufflevector <4 x i32> %low, <4 x i32> %odd, <8 x i32> <i32 0, i32 4, i32 1, i32 5, i32 2, i32 6, i32 3, i32 7>
  ret <8 x i32> %result
}

define internal <8 x i32> @native_phmsbh(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior) alwaysinline {
  %aw = sext <8 x i16> %a to <8 x i32>
  %bw = sext <8 x i16> %b to <8 x i32>
  %products = mul <8 x i32> %aw, %bw
  %even = shufflevector <8 x i32> %products, <8 x i32> poison, <4 x i32> <i32 0, i32 2, i32 4, i32 6>
  %odd = shufflevector <8 x i32> %products, <8 x i32> poison, <4 x i32> <i32 1, i32 3, i32 5, i32 7>
  %low = sub <4 x i32> %odd, %even
  %high = xor <4 x i32> %odd, <i32 -1, i32 -1, i32 -1, i32 -1>
  %result = shufflevector <4 x i32> %low, <4 x i32> %high, <8 x i32> <i32 0, i32 4, i32 1, i32 5, i32 2, i32 6, i32 3, i32 7>
  ret <8 x i32> %result
}

define internal <8 x i32> @native_pmulth(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior) alwaysinline {
  %aw = sext <8 x i16> %a to <8 x i32>
  %bw = sext <8 x i16> %b to <8 x i32>
  %products = mul <8 x i32> %aw, %bw
  ret <8 x i32> %products
}
)IR";
}
