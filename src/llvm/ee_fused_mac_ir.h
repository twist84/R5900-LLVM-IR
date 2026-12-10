#pragma once

namespace llvm
{
    // A6.3 candidate, not selected in production. Explicit FMA with
    // the V5 operand range and a conservative pre-product cancellation
    // test. Require RNE and masked host FP exceptions as for V5.
    // An unsuccessful try must retain the existing non-fused guard.
    inline constexpr char k_fused_mac_scalar_ir[] = R"IR(
declare float @llvm.fma.f32(float, float, float)

define internal { i32, i1 } @native_fused_mac_try(i32 %acc, i32 %a, i32 %b, i1 %subtract, i1 %blocked) alwaysinline {
entry:
  %accshift = lshr i32 %acc, 23
  %acce = and i32 %accshift, 255
  %accdelta = sub i32 %acce, 100
  %accnormal = icmp ule i32 %accdelta, 54
  %acczero = icmp eq i32 %acce, zeroinitializer
  %accok = or i1 %accnormal, %acczero
  %ashift = lshr i32 %a, 23
  %ae = and i32 %ashift, 255
  %adelta = sub i32 %ae, 100
  %anormal = icmp ule i32 %adelta, 54
  %azero = icmp eq i32 %ae, zeroinitializer
  %aok = or i1 %anormal, %azero
  %bshift = lshr i32 %b, 23
  %be = and i32 %bshift, 255
  %bdelta = sub i32 %be, 100
  %bnormal = icmp ule i32 %bdelta, 54
  %bzero = icmp eq i32 %be, zeroinitializer
  %bok = or i1 %bnormal, %bzero
  %abok = and i1 %aok, %bok
  %ok = and i1 %abok, %accok
  ; Product exponent is base or base+1. Reject opposite-sign
  ; cancellation within one exponent step of either possibility.
  %sum = add i32 %ae, %be
  %base = sub i32 %sum, 127
  %product_zero = or i1 %azero, %bzero
  %pe = select i1 %product_zero, i32 zeroinitializer, i32 %base
  %difference = sub i32 %acce, %pe
  %biased = add i32 %difference, 1
  %near = icmp ule i32 %biased, 3
  %product_sign = xor i32 %a, %b
  %subtract_sign = select i1 %subtract, i32 -2147483648, i32 zeroinitializer
  %signed_product = xor i32 %product_sign, %subtract_sign
  %sign_diff = xor i32 %signed_product, %acc
  %opposite = icmp slt i32 %sign_diff, zeroinitializer
  %cancel = and i1 %near, %opposite
  %admitted = select i1 %cancel, i1 zeroinitializer, i1 %ok
  %all = or i1 %admitted, false
  %unblocked = xor i1 %blocked, true
  %take = and i1 %all, %unblocked
  br i1 %take, label %native, label %reject
native:
  %accsign = and i32 %acc, -2147483648
  %accbits = select i1 %acczero, i32 %accsign, i32 %acc
  %asign = and i32 %a, -2147483648
  %abits = select i1 %azero, i32 %asign, i32 %a
  %bsign = and i32 %b, -2147483648
  %bbits = select i1 %bzero, i32 %bsign, i32 %b
  %signed_a = xor i32 %abits, %subtract_sign
  %af = bitcast i32 %signed_a to float
  %bf = bitcast i32 %bbits to float
  %cf = bitcast i32 %accbits to float
  %fused = call float @llvm.fma.f32(float %af, float %bf, float %cf)
  %bits = bitcast float %fused to i32
  %r0 = insertvalue { i32, i1 } zeroinitializer, i32 %bits, 0
  %r1 = insertvalue { i32, i1 } %r0, i1 true, 1
  ret { i32, i1 } %r1
reject:
  ret { i32, i1 } zeroinitializer
}
)IR";

    inline constexpr char k_fused_mac_packed_ir[] = R"IR(
declare <4 x float> @llvm.fma.v4f32(<4 x float>, <4 x float>, <4 x float>)

define internal { <4 x i32>, i1 } @native_fused_mac_try4(<4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, i1 %subtract, i1 %blocked) alwaysinline {
entry:
  %accshift = lshr <4 x i32> %acc, <i32 23, i32 23, i32 23, i32 23>
  %acce = and <4 x i32> %accshift, <i32 255, i32 255, i32 255, i32 255>
  %accdelta = sub <4 x i32> %acce, <i32 100, i32 100, i32 100, i32 100>
  %accnormal = icmp ule <4 x i32> %accdelta, <i32 54, i32 54, i32 54, i32 54>
  %acczero = icmp eq <4 x i32> %acce, zeroinitializer
  %accok = or <4 x i1> %accnormal, %acczero
  %ashift = lshr <4 x i32> %a, <i32 23, i32 23, i32 23, i32 23>
  %ae = and <4 x i32> %ashift, <i32 255, i32 255, i32 255, i32 255>
  %adelta = sub <4 x i32> %ae, <i32 100, i32 100, i32 100, i32 100>
  %anormal = icmp ule <4 x i32> %adelta, <i32 54, i32 54, i32 54, i32 54>
  %azero = icmp eq <4 x i32> %ae, zeroinitializer
  %aok = or <4 x i1> %anormal, %azero
  %bshift = lshr <4 x i32> %b, <i32 23, i32 23, i32 23, i32 23>
  %be = and <4 x i32> %bshift, <i32 255, i32 255, i32 255, i32 255>
  %bdelta = sub <4 x i32> %be, <i32 100, i32 100, i32 100, i32 100>
  %bnormal = icmp ule <4 x i32> %bdelta, <i32 54, i32 54, i32 54, i32 54>
  %bzero = icmp eq <4 x i32> %be, zeroinitializer
  %bok = or <4 x i1> %bnormal, %bzero
  %abok = and <4 x i1> %aok, %bok
  %ok = and <4 x i1> %abok, %accok
  ; Product exponent is base or base+1. Reject opposite-sign
  ; cancellation within one exponent step of either possibility.
  %sum = add <4 x i32> %ae, %be
  %base = sub <4 x i32> %sum, <i32 127, i32 127, i32 127, i32 127>
  %product_zero = or <4 x i1> %azero, %bzero
  %pe = select <4 x i1> %product_zero, <4 x i32> zeroinitializer, <4 x i32> %base
  %difference = sub <4 x i32> %acce, %pe
  %biased = add <4 x i32> %difference, <i32 1, i32 1, i32 1, i32 1>
  %near = icmp ule <4 x i32> %biased, <i32 3, i32 3, i32 3, i32 3>
  %product_sign = xor <4 x i32> %a, %b
  %subtract_sign = select i1 %subtract, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> zeroinitializer
  %signed_product = xor <4 x i32> %product_sign, %subtract_sign
  %sign_diff = xor <4 x i32> %signed_product, %acc
  %opposite = icmp slt <4 x i32> %sign_diff, zeroinitializer
  %cancel = and <4 x i1> %near, %opposite
  %admitted = select <4 x i1> %cancel, <4 x i1> zeroinitializer, <4 x i1> %ok
  %mask = bitcast <4 x i1> %admitted to i4
  %all = icmp eq i4 %mask, 15
  %unblocked = xor i1 %blocked, true
  %take = and i1 %all, %unblocked
  br i1 %take, label %native, label %reject
native:
  %accsign = and <4 x i32> %acc, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %accbits = select <4 x i1> %acczero, <4 x i32> %accsign, <4 x i32> %acc
  %asign = and <4 x i32> %a, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %abits = select <4 x i1> %azero, <4 x i32> %asign, <4 x i32> %a
  %bsign = and <4 x i32> %b, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bbits = select <4 x i1> %bzero, <4 x i32> %bsign, <4 x i32> %b
  %signed_a = xor <4 x i32> %abits, %subtract_sign
  %af = bitcast <4 x i32> %signed_a to <4 x float>
  %bf = bitcast <4 x i32> %bbits to <4 x float>
  %cf = bitcast <4 x i32> %accbits to <4 x float>
  %fused = call <4 x float> @llvm.fma.v4f32(<4 x float> %af, <4 x float> %bf, <4 x float> %cf)
  %bits = bitcast <4 x float> %fused to <4 x i32>
  %r0 = insertvalue { <4 x i32>, i1 } zeroinitializer, <4 x i32> %bits, 0
  %r1 = insertvalue { <4 x i32>, i1 } %r0, i1 true, 1
  ret { <4 x i32>, i1 } %r1
reject:
  ret { <4 x i32>, i1 } zeroinitializer
}
)IR";
}
