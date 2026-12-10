#pragma once

namespace llvm
{
    // Exact guest raw ordering, expressed as a signed compare key.
    // Preserve every payload including exponent zero/255 and signed zero.
    // CLIP instead flushes exponent-zero magnitudes, ignores W in the
    // source and compares unsigned magnitudes to absolute destination W.
    // Shared by the standalone comparison and production VU0/VU1 emitters.
    inline constexpr char k_vu_simd_compare_ir[] = R"IR(
define internal <4 x i32> @vu_signed_order4(<4 x i32> %x) alwaysinline {
  %sign = ashr <4 x i32> %x, <i32 31, i32 31, i32 31, i32 31>
  %flip = and <4 x i32> %sign, <i32 2147483647, i32 2147483647, i32 2147483647, i32 2147483647>
  %key = xor <4 x i32> %x, %flip
  ret <4 x i32> %key
}
define internal <4 x i32> @vu_extreme4(<4 x i32> %a, <4 x i32> %b, i1 %max) alwaysinline {
  %ak = call <4 x i32> @vu_signed_order4(<4 x i32> %a)
  %bk = call <4 x i32> @vu_signed_order4(<4 x i32> %b)
  %ge = icmp sge <4 x i32> %ak, %bk
  %le = icmp sle <4 x i32> %ak, %bk
  %choose = select i1 %max, <4 x i1> %ge, <4 x i1> %le
  %r = select <4 x i1> %choose, <4 x i32> %a, <4 x i32> %b
  ret <4 x i32> %r
}
define internal i32 @vu_clip6_simd(<4 x i32> %source, i32 %w) alwaysinline {
  %we = and i32 %w, 2139095040
  %wzero = icmp eq i32 %we, 0
  %wmag = and i32 %w, 2147483647
  %limit = select i1 %wzero, i32 0, i32 %wmag
  %seed = insertelement <4 x i32> poison, i32 %limit, i32 0
  %limits = shufflevector <4 x i32> %seed, <4 x i32> poison, <4 x i32> zeroinitializer
  %exps = and <4 x i32> %source, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %nonzero = icmp ne <4 x i32> %exps, zeroinitializer
  %mags = and <4 x i32> %source, <i32 2147483647, i32 2147483647, i32 2147483647, i32 2147483647>
  %greater = icmp ugt <4 x i32> %mags, %limits
  %outside = and <4 x i1> %greater, %nonzero
  %sign = icmp slt <4 x i32> %source, zeroinitializer
  %positive_sign = xor <4 x i1> %sign, <i1 true, i1 true, i1 true, i1 true>
  %positive = and <4 x i1> %outside, %positive_sign
  %negative = and <4 x i1> %outside, %sign
  %interleaved = shufflevector <4 x i1> %positive, <4 x i1> %negative, <8 x i32> <i32 0, i32 4, i32 1, i32 5, i32 2, i32 6, i32 3, i32 7>
  %packed = bitcast <8 x i1> %interleaved to i8
  %six = and i8 %packed, 63
  %r = zext i8 %six to i32
  ret i32 %r
}
)IR";
}
