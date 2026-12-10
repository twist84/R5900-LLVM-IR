#pragma once

namespace llvm
{
    // Ordinary exponents 64..189 keep nonzero products normal and finite.
    // Flush guest exponent-zero inputs to signed zero; sanitize exceptional
    // lanes before FP, then merge V5 results. V5 is separately outlined.
    inline constexpr char k_ee_direct_mul_ir[] = R"IR(
define internal { i32, i1, i1 } @ee_cop1_mul_bits(i32 %lhs, i32 %rhs) alwaysinline {
entry:
  %ae = and i32 %lhs, 2139095040
  %adelta = sub i32 %ae, 536870912
  %anormal = icmp ule i32 %adelta, 1048576000
  %azero = icmp eq i32 %ae, zeroinitializer
  %aok = or i1 %anormal, %azero
  %asign = and i32 %lhs, -2147483648
  %abits = select i1 %azero, i32 %asign, i32 %lhs
  %be = and i32 %rhs, 2139095040
  %bdelta = sub i32 %be, 536870912
  %bnormal = icmp ule i32 %bdelta, 1048576000
  %bzero = icmp eq i32 %be, zeroinitializer
  %bok = or i1 %bnormal, %bzero
  %bsign = and i32 %rhs, -2147483648
  %bbits = select i1 %bzero, i32 %bsign, i32 %rhs
  %eligible = and i1 %aok, %bok
  %safe_a = select i1 %eligible, i32 %abits, i32 zeroinitializer
  %safe_b = select i1 %eligible, i32 %bbits, i32 zeroinitializer
  %af = bitcast i32 %safe_a to float
  %bf = bitcast i32 %safe_b to float
  %product = fmul float %af, %bf
  %bits = bitcast float %product to i32
  br i1 %eligible, label %native, label %fallback
native:
  %result = insertvalue { i32, i1, i1 } zeroinitializer, i32 %bits, 0
  ret { i32, i1, i1 } %result
fallback:
  %old = call { i32, i1, i1 } @ee_v5_mul_bits(i32 %lhs, i32 %rhs)
  ret { i32, i1, i1 } %old
}
)IR";

    inline constexpr char k_vu_direct_mul4_ir[] = R"IR(
define internal { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mul4(<4 x i32> %lhs, <4 x i32> %rhs) alwaysinline {
entry:
  %ae = and <4 x i32> %lhs, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %adelta = sub <4 x i32> %ae, <i32 536870912, i32 536870912, i32 536870912, i32 536870912>
  %anormal = icmp ule <4 x i32> %adelta, <i32 1048576000, i32 1048576000, i32 1048576000, i32 1048576000>
  %azero = icmp eq <4 x i32> %ae, zeroinitializer
  %aok = or <4 x i1> %anormal, %azero
  %asign = and <4 x i32> %lhs, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %abits = select <4 x i1> %azero, <4 x i32> %asign, <4 x i32> %lhs
  %be = and <4 x i32> %rhs, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %bdelta = sub <4 x i32> %be, <i32 536870912, i32 536870912, i32 536870912, i32 536870912>
  %bnormal = icmp ule <4 x i32> %bdelta, <i32 1048576000, i32 1048576000, i32 1048576000, i32 1048576000>
  %bzero = icmp eq <4 x i32> %be, zeroinitializer
  %bok = or <4 x i1> %bnormal, %bzero
  %bsign = and <4 x i32> %rhs, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bbits = select <4 x i1> %bzero, <4 x i32> %bsign, <4 x i32> %rhs
  %eligible = and <4 x i1> %aok, %bok
  %safe_a = select <4 x i1> %eligible, <4 x i32> %abits, <4 x i32> zeroinitializer
  %safe_b = select <4 x i1> %eligible, <4 x i32> %bbits, <4 x i32> zeroinitializer
  %af = bitcast <4 x i32> %safe_a to <4 x float>
  %bf = bitcast <4 x i32> %safe_b to <4 x float>
  %product = fmul <4 x float> %af, %bf
  %bits = bitcast <4 x float> %product to <4 x i32>
  %mask = bitcast <4 x i1> %eligible to i4
  %all = icmp eq i4 %mask, 15
  br i1 %all, label %native, label %fallback
native:
  %result = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %bits, 0
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %result
fallback:
  %old = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_v5_mul4(<4 x i32> %lhs, <4 x i32> %rhs)
  %old_bits = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 0
  %old_o = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 1
  %old_u = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 2
  %mixed = select <4 x i1> %eligible, <4 x i32> %bits, <4 x i32> %old_bits
  %o = select <4 x i1> %eligible, <4 x i1> zeroinitializer, <4 x i1> %old_o
  %u = select <4 x i1> %eligible, <4 x i1> zeroinitializer, <4 x i1> %old_u
  %r0 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %mixed, 0
  %r1 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } %r0, <4 x i1> %o, 1
  %r2 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } %r1, <4 x i1> %u, 2
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %r2
}
)IR";
}
