#pragma once

namespace llvm
{
    // A6.4a candidate: keep normal ADD/SUB lanes independent of
    // exceptional lanes. Zero operands use the exact guest identity
    // rather than requiring host arithmetic or the integer fallback.
    // No unsafe FP operands reach the host. V7 selects only the packed form.
    inline constexpr char k_ee_mixed_add_ir[] = R"IR(
define internal { i32, i1, i1 } @ee_mixed_add_bits(i32 %lhs, i32 %rhs, i1 %subtract) alwaysinline {
entry:
  %subsign = select i1 %subtract, i32 -2147483648, i32 zeroinitializer
  %signed_rhs = xor i32 %rhs, %subsign
  %ae = and i32 %lhs, 2139095040
  %adelta = sub i32 %ae, 209715200
  %anormal = icmp ule i32 %adelta, 1912602624
  %azero = icmp eq i32 %ae, zeroinitializer
  %be = and i32 %signed_rhs, 2139095040
  %bdelta = sub i32 %be, 209715200
  %bnormal = icmp ule i32 %bdelta, 1912602624
  %bzero = icmp eq i32 %be, zeroinitializer
  %native = and i1 %anormal, %bnormal
  %identity = or i1 %azero, %bzero
  %handled = or i1 %native, %identity
  ; Only ordinary nonzero lanes participate in host arithmetic.
  %safe_a = select i1 %native, i32 %lhs, i32 zeroinitializer
  %safe_b = select i1 %native, i32 %signed_rhs, i32 zeroinitializer
  %af = bitcast i32 %safe_a to float
  %bf = bitcast i32 %safe_b to float
  %sum = fadd float %af, %bf
  %bits = bitcast float %sum to i32
  ; Guest zero is an integer identity even for exponent-255 operands.
  %both_zero = and i1 %azero, %bzero
  %common = and i32 %lhs, %signed_rhs
  %zero_sign = and i32 %common, -2147483648
  %survivor = select i1 %azero, i32 %signed_rhs, i32 %lhs
  %identity_bits = select i1 %both_zero, i32 %zero_sign, i32 %survivor
  %fast = select i1 %identity, i32 %identity_bits, i32 %bits
  br i1 %handled, label %finish, label %fallback
finish:
  %result = insertvalue { i32, i1, i1 } zeroinitializer, i32 %fast, 0
  ret { i32, i1, i1 } %result
fallback:
  %old = call { i32, i1, i1 } @ee_cop1_add_bits(i32 %lhs, i32 %rhs, i1 %subtract) noinline
  ret { i32, i1, i1 } %old
}
)IR";

    inline constexpr char k_vu_mixed_add4_ir[] = R"IR(
define internal { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mixed_add4(<4 x i32> %lhs, <4 x i32> %rhs, i1 %subtract) alwaysinline {
entry:
  %subsign = select i1 %subtract, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> zeroinitializer
  %signed_rhs = xor <4 x i32> %rhs, %subsign
  %ae = and <4 x i32> %lhs, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %adelta = sub <4 x i32> %ae, <i32 209715200, i32 209715200, i32 209715200, i32 209715200>
  %anormal = icmp ule <4 x i32> %adelta, <i32 1912602624, i32 1912602624, i32 1912602624, i32 1912602624>
  %azero = icmp eq <4 x i32> %ae, zeroinitializer
  %be = and <4 x i32> %signed_rhs, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %bdelta = sub <4 x i32> %be, <i32 209715200, i32 209715200, i32 209715200, i32 209715200>
  %bnormal = icmp ule <4 x i32> %bdelta, <i32 1912602624, i32 1912602624, i32 1912602624, i32 1912602624>
  %bzero = icmp eq <4 x i32> %be, zeroinitializer
  %native = and <4 x i1> %anormal, %bnormal
  %identity = or <4 x i1> %azero, %bzero
  %handled = or <4 x i1> %native, %identity
  ; Only ordinary nonzero lanes participate in host arithmetic.
  %safe_a = select <4 x i1> %native, <4 x i32> %lhs, <4 x i32> zeroinitializer
  %safe_b = select <4 x i1> %native, <4 x i32> %signed_rhs, <4 x i32> zeroinitializer
  %af = bitcast <4 x i32> %safe_a to <4 x float>
  %bf = bitcast <4 x i32> %safe_b to <4 x float>
  %sum = fadd <4 x float> %af, %bf
  %bits = bitcast <4 x float> %sum to <4 x i32>
  ; Guest zero is an integer identity even for exponent-255 operands.
  %both_zero = and <4 x i1> %azero, %bzero
  %common = and <4 x i32> %lhs, %signed_rhs
  %zero_sign = and <4 x i32> %common, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %survivor = select <4 x i1> %azero, <4 x i32> %signed_rhs, <4 x i32> %lhs
  %identity_bits = select <4 x i1> %both_zero, <4 x i32> %zero_sign, <4 x i32> %survivor
  %fast = select <4 x i1> %identity, <4 x i32> %identity_bits, <4 x i32> %bits
  %mask = bitcast <4 x i1> %handled to i4
  %all = icmp eq i4 %mask, 15
  br i1 %all, label %finish, label %fallback
finish:
  %result = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %fast, 0
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %result
fallback:
  %old = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_add4(<4 x i32> %lhs, <4 x i32> %rhs, i1 %subtract) noinline
  %old_bits = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 0
  %old_o = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 1
  %old_u = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 2
  %mixed = select <4 x i1> %handled, <4 x i32> %fast, <4 x i32> %old_bits
  %o = select <4 x i1> %handled, <4 x i1> zeroinitializer, <4 x i1> %old_o
  %u = select <4 x i1> %handled, <4 x i1> zeroinitializer, <4 x i1> %old_u
  %r0 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %mixed, 0
  %r1 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } %r0, <4 x i1> %o, 1
  %r2 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } %r1, <4 x i1> %u, 2
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %r2
}
)IR";
}
