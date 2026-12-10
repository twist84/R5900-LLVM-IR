#pragma once

#include "ee_fmac_approx_ir.h"

namespace llvm
{
    // Guard the native non-fused MAC before any host arithmetic. Preserve
    // existing product-policy semantics on exponent, latch or cancellation
    // refusal. Exponent-zero payloads become signed zero. Opposite-sign
    // operands within one exponent step use the prior integer accumulation.
    // Exponent fields are in [0, 0x7f800000]. The wrapping unsigned
    // interval (pe - acce + 2^23) <= 2^24 is equivalent to |pe-acce| <= 2^23;
    // no signed overflow promises or absolute-value select are needed.
    inline constexpr char k_native_mac_scalar_ir[] = R"IR(
define internal { i32, i1 } @native_mac_try(i32 %acc, i32 %a, i32 %b, i1 %subtract, i1 %blocked) alwaysinline {
entry:
  %acce = and i32 %acc, 2139095040
  %accdelta = sub i32 %acce, 838860800
  %accnormal = icmp ule i32 %accdelta, 452984832
  %acczero = icmp eq i32 %acce, zeroinitializer
  %accok = or i1 %accnormal, %acczero
  %ae = and i32 %a, 2139095040
  %adelta = sub i32 %ae, 838860800
  %anormal = icmp ule i32 %adelta, 452984832
  %azero = icmp eq i32 %ae, zeroinitializer
  %aok = or i1 %anormal, %azero
  %be = and i32 %b, 2139095040
  %bdelta = sub i32 %be, 838860800
  %bnormal = icmp ule i32 %bdelta, 452984832
  %bzero = icmp eq i32 %be, zeroinitializer
  %bok = or i1 %bnormal, %bzero
  %abok = and i1 %aok, %bok
  %ok = and i1 %abok, %accok
  %unblocked = xor i1 %blocked, true
  %admit = and i1 %ok, %unblocked
  br i1 %admit, label %multiply, label %reject
multiply:
  %accsign = and i32 %acc, -2147483648
  %accbits = select i1 %acczero, i32 %accsign, i32 %acc
  %accfp = bitcast i32 %accbits to float
  %asign = and i32 %a, -2147483648
  %abits = select i1 %azero, i32 %asign, i32 %a
  %afp = bitcast i32 %abits to float
  %bsign = and i32 %b, -2147483648
  %bbits = select i1 %bzero, i32 %bsign, i32 %b
  %bfp = bitcast i32 %bbits to float
  %product = fmul float %afp, %bfp
  %pb = bitcast float %product to i32
  %pe = and i32 %pb, 2139095040
  %sign_change = select i1 %subtract, i32 -2147483648, i32 zeroinitializer
  %signed_product = xor i32 %pb, %sign_change
  %sign_difference = xor i32 %signed_product, %accbits
  %opposite = icmp slt i32 %sign_difference, zeroinitializer
  %delta = sub i32 %pe, %acce
  %biased = add i32 %delta, 8388608
  %near = icmp ule i32 %biased, 16777216
  %cancel = and i1 %opposite, %near
  br i1 %cancel, label %reject, label %accumulate
accumulate:
  br i1 %subtract, label %sub, label %add
sub:
  %difference = fsub float %accfp, %product
  br label %pack
add:
  %sum = fadd float %accfp, %product
  br label %pack
pack:
  %value = phi float [ %difference, %sub ], [ %sum, %add ]
  %bits = bitcast float %value to i32
  %result0 = insertvalue { i32, i1 } zeroinitializer, i32 %bits, 0
  %result = insertvalue { i32, i1 } %result0, i1 true, 1
  ret { i32, i1 } %result
reject:
  ret { i32, i1 } zeroinitializer
}
)IR";
    inline constexpr char k_native_mac_packed_ir[] = R"IR(
define internal { <4 x i32>, i1 } @native_mac_try4(<4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, i1 %subtract, i1 %blocked) alwaysinline {
entry:
  %acce = and <4 x i32> %acc, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %accdelta = sub <4 x i32> %acce, <i32 838860800, i32 838860800, i32 838860800, i32 838860800>
  %accnormal = icmp ule <4 x i32> %accdelta, <i32 452984832, i32 452984832, i32 452984832, i32 452984832>
  %acczero = icmp eq <4 x i32> %acce, zeroinitializer
  %accok = or <4 x i1> %accnormal, %acczero
  %ae = and <4 x i32> %a, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %adelta = sub <4 x i32> %ae, <i32 838860800, i32 838860800, i32 838860800, i32 838860800>
  %anormal = icmp ule <4 x i32> %adelta, <i32 452984832, i32 452984832, i32 452984832, i32 452984832>
  %azero = icmp eq <4 x i32> %ae, zeroinitializer
  %aok = or <4 x i1> %anormal, %azero
  %be = and <4 x i32> %b, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %bdelta = sub <4 x i32> %be, <i32 838860800, i32 838860800, i32 838860800, i32 838860800>
  %bnormal = icmp ule <4 x i32> %bdelta, <i32 452984832, i32 452984832, i32 452984832, i32 452984832>
  %bzero = icmp eq <4 x i32> %be, zeroinitializer
  %bok = or <4 x i1> %bnormal, %bzero
  %abok = and <4 x i1> %aok, %bok
  %ok = and <4 x i1> %abok, %accok
  %mask = bitcast <4 x i1> %ok to i4
  %all = icmp eq i4 %mask, 15
  %unblocked = xor i1 %blocked, true
  %admit = and i1 %all, %unblocked
  br i1 %admit, label %multiply, label %reject
multiply:
  %accmask = select <4 x i1> %acczero, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> <i32 -1, i32 -1, i32 -1, i32 -1>
  %accbits = and <4 x i32> %acc, %accmask
  %accfp = bitcast <4 x i32> %accbits to <4 x float>
  %amask = select <4 x i1> %azero, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> <i32 -1, i32 -1, i32 -1, i32 -1>
  %abits = and <4 x i32> %a, %amask
  %afp = bitcast <4 x i32> %abits to <4 x float>
  %bmask = select <4 x i1> %bzero, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> <i32 -1, i32 -1, i32 -1, i32 -1>
  %bbits = and <4 x i32> %b, %bmask
  %bfp = bitcast <4 x i32> %bbits to <4 x float>
  %product = fmul <4 x float> %afp, %bfp
  %pb = bitcast <4 x float> %product to <4 x i32>
  %pe = and <4 x i32> %pb, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %sign_change = select i1 %subtract, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> zeroinitializer
  %signed_product = xor <4 x i32> %pb, %sign_change
  %sign_difference = xor <4 x i32> %signed_product, %accbits
  %opposite = icmp slt <4 x i32> %sign_difference, zeroinitializer
  %delta = sub <4 x i32> %pe, %acce
  %biased = add <4 x i32> %delta, <i32 8388608, i32 8388608, i32 8388608, i32 8388608>
  %near = icmp ule <4 x i32> %biased, <i32 16777216, i32 16777216, i32 16777216, i32 16777216>
  %cancel = and <4 x i1> %opposite, %near
  %cancel_mask = bitcast <4 x i1> %cancel to i4
  %any_cancel = icmp ne i4 %cancel_mask, 0
  br i1 %any_cancel, label %reject, label %accumulate
accumulate:
  br i1 %subtract, label %sub, label %add
sub:
  %difference = fsub <4 x float> %accfp, %product
  br label %pack
add:
  %sum = fadd <4 x float> %accfp, %product
  br label %pack
pack:
  %value = phi <4 x float> [ %difference, %sub ], [ %sum, %add ]
  %bits = bitcast <4 x float> %value to <4 x i32>
  %result0 = insertvalue { <4 x i32>, i1 } zeroinitializer, <4 x i32> %bits, 0
  %result = insertvalue { <4 x i32>, i1 } %result0, i1 true, 1
  ret { <4 x i32>, i1 } %result
reject:
  ret { <4 x i32>, i1 } zeroinitializer
}
)IR";
    inline constexpr char k_native_vu_mac_ir[] = R"IR(
define internal { i32, i1, i1, i32 } @vu_fmac(i32 %op, i32 %acc, i32 %a, i32 %b, i1 %latched) alwaysinline {
entry:
  %mac = icmp uge i32 %op, 3
  br i1 %mac, label %try, label %plain
plain:
  %plain_result = call { i32, i1, i1, i32 } @vu_fmac_prior(i32 %op, i32 %acc, i32 %a, i32 %b, i1 %latched)
  ret { i32, i1, i1, i32 } %plain_result
try:
  %subtract = icmp eq i32 %op, 4
  %candidate = call { i32, i1 } @native_mac_try(i32 %acc, i32 %a, i32 %b, i1 %subtract, i1 %latched)
  %admitted = extractvalue { i32, i1 } %candidate, 1
  br i1 %admitted, label %native, label %fallback
native:
  %bits = extractvalue { i32, i1 } %candidate, 0
  %result = insertvalue { i32, i1, i1, i32 } zeroinitializer, i32 %bits, 0
  ret { i32, i1, i1, i32 } %result
fallback:
  %prior = call { i32, i1, i1, i32 } @vu_fmac_prior(i32 %op, i32 %acc, i32 %a, i32 %b, i1 %latched) noinline
  ret { i32, i1, i1, i32 } %prior
}
)IR";
    inline constexpr char k_native_vu_mac4_ir[] = R"IR(
define internal { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } @vu_fmac4(i32 %op, <4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, <4 x i1> %latched) alwaysinline {
entry:
  %mac = icmp uge i32 %op, 3
  br i1 %mac, label %try, label %plain
plain:
  %plain_result = call { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } @vu_fmac4_prior(i32 %op, <4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, <4 x i1> %latched)
  ret { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %plain_result
try:
  %subtract = icmp eq i32 %op, 4
  %latch_mask = bitcast <4 x i1> %latched to i4
  %blocked = icmp ne i4 %latch_mask, 0
  %candidate = call { <4 x i32>, i1 } @native_mac_try4(<4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, i1 %subtract, i1 %blocked)
  %admitted = extractvalue { <4 x i32>, i1 } %candidate, 1
  br i1 %admitted, label %native, label %fallback
native:
  %bits = extractvalue { <4 x i32>, i1 } %candidate, 0
  %result = insertvalue { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } zeroinitializer, <4 x i32> %bits, 0
  ret { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %result
fallback:
  %prior = call { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } @vu_fmac4_prior(i32 %op, <4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, <4 x i1> %latched) noinline
  ret { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %prior
}
)IR";
    inline constexpr char k_native_cop1_mac_ir[] = R"IR(
define internal { i32, i1, i1, i1 } @ee_cop1_mac_bits(i32 %acc, i32 %lhs, i32 %rhs, i1 %subtract, i1 %acc_overflow) alwaysinline {
entry:
  %candidate = call { i32, i1 } @native_mac_try(i32 %acc, i32 %lhs, i32 %rhs, i1 %subtract, i1 %acc_overflow)
  %admitted = extractvalue { i32, i1 } %candidate, 1
  br i1 %admitted, label %native, label %fallback
native:
  %bits = extractvalue { i32, i1 } %candidate, 0
  %result = insertvalue { i32, i1, i1, i1 } zeroinitializer, i32 %bits, 0
  ret { i32, i1, i1, i1 } %result
fallback:
  %prior = call { i32, i1, i1, i1 } @ee_cop1_mac_bits_prior(i32 %acc, i32 %lhs, i32 %rhs, i1 %subtract, i1 %acc_overflow) noinline
  ret { i32, i1, i1, i1 } %prior
}
)IR";

    inline void append_selected_cop1_mac_ir(std::string& output)
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        output += approximate_fmac_product(k_ee_cop1_mac_ir,
            "@ee_cop1_mac_bits(", "@ee_cop1_mac_bits_prior(");
        output += k_native_cop1_mac_ir;
#else
        output += k_ee_cop1_mac_ir;
#endif
    }
}
