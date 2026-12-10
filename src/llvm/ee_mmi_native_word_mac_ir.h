#pragma once

namespace llvm
{
    // Development-only word multiply/accumulate candidates. Use even
    // GPR words, reconstruct two wrapping HI:LO accumulators, and
    // sign extend each output bank word even for unsigned products.
    // No arithmetic flags or overflow assumptions on the accumulator.
    inline constexpr char k_mmi_native_word_mac_ir[] = R"IR(
define internal <2 x i64> @native_pmultw(<4 x i32> %a, <4 x i32> %b, <4 x i64> %banks) alwaysinline {
  %ae = shufflevector <4 x i32> %a, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %be = shufflevector <4 x i32> %b, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %aw = sext <2 x i32> %ae to <2 x i64>
  %bw = sext <2 x i32> %be to <2 x i64>
  %products = mul <2 x i64> %aw, %bw
  ret <2 x i64> %products
}

define internal <2 x i64> @native_pmultuw(<4 x i32> %a, <4 x i32> %b, <4 x i64> %banks) alwaysinline {
  %ae = shufflevector <4 x i32> %a, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %be = shufflevector <4 x i32> %b, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %aw = zext <2 x i32> %ae to <2 x i64>
  %bw = zext <2 x i32> %be to <2 x i64>
  %products = mul <2 x i64> %aw, %bw
  ret <2 x i64> %products
}

define internal <2 x i64> @native_pmaddw(<4 x i32> %a, <4 x i32> %b, <4 x i64> %banks) alwaysinline {
  %ae = shufflevector <4 x i32> %a, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %be = shufflevector <4 x i32> %b, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %aw = sext <2 x i32> %ae to <2 x i64>
  %bw = sext <2 x i32> %be to <2 x i64>
  %products = mul <2 x i64> %aw, %bw
  %old_words = trunc <4 x i64> %banks to <4 x i32>
  %old_bits = bitcast <4 x i32> %old_words to <2 x i64>
  %result = add <2 x i64> %old_bits, %products
  ret <2 x i64> %result
}

define internal <2 x i64> @native_pmadduw(<4 x i32> %a, <4 x i32> %b, <4 x i64> %banks) alwaysinline {
  %ae = shufflevector <4 x i32> %a, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %be = shufflevector <4 x i32> %b, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %aw = zext <2 x i32> %ae to <2 x i64>
  %bw = zext <2 x i32> %be to <2 x i64>
  %products = mul <2 x i64> %aw, %bw
  %old_words = trunc <4 x i64> %banks to <4 x i32>
  %old_bits = bitcast <4 x i32> %old_words to <2 x i64>
  %result = add <2 x i64> %old_bits, %products
  ret <2 x i64> %result
}

define internal <2 x i64> @native_pmsubw(<4 x i32> %a, <4 x i32> %b, <4 x i64> %banks) alwaysinline {
  %ae = shufflevector <4 x i32> %a, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %be = shufflevector <4 x i32> %b, <4 x i32> poison, <2 x i32> <i32 0, i32 2>
  %aw = sext <2 x i32> %ae to <2 x i64>
  %bw = sext <2 x i32> %be to <2 x i64>
  %products = mul <2 x i64> %aw, %bw
  %old_words = trunc <4 x i64> %banks to <4 x i32>
  %old_bits = bitcast <4 x i32> %old_words to <2 x i64>
  %result = sub <2 x i64> %old_bits, %products
  ret <2 x i64> %result
}

define internal <4 x i64> @native_word_mac_banks(<2 x i64> %result) alwaysinline {
  %words = bitcast <2 x i64> %result to <4 x i32>
  %banks = sext <4 x i32> %words to <4 x i64>
  ret <4 x i64> %banks
}
)IR";
}
