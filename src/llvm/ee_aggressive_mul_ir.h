#pragma once

namespace llvm
{
    // A6 candidate, not selected by any production policy yet.
    // The prior helpers must be the V5 full-significand implementation.
    // Ordinary RNE host arithmetic with masked FP exceptions is required,
    // as for the existing native root, conversion and MAC helpers.
    inline constexpr char k_ee_aggressive_mul_ir[] = R"IR(
define internal { i32, i1, i1 } @ee_aggressive_mul_bits(i32 %lhs, i32 %rhs, i1 %direct) alwaysinline {
entry:
  %ea_shift = lshr i32 %lhs, 23
  %eb_shift = lshr i32 %rhs, 23
  %ea = and i32 %ea_shift, 255
  %eb = and i32 %eb_shift, 255
  %sum = add i32 %ea, %eb
  %biased = sub i32 %sum, 127
  %a_zero = icmp eq i32 %ea, zeroinitializer
  %b_zero = icmp eq i32 %eb, zeroinitializer
  %zero = or i1 %a_zero, %b_zero
  %a_offset = sub i32 %ea, 1
  %b_offset = sub i32 %eb, 1
  %a_normal = icmp ule i32 %a_offset, 253
  %b_normal = icmp ule i32 %b_offset, 253
  %both_normal = and i1 %a_normal, %b_normal
  %biased_offset = sub i32 %biased, 1
  %range = icmp ule i32 %biased_offset, 252
  %eligible = and i1 %both_normal, %range
  %eligible_branch = or i1 %eligible, false
  %take_direct = and i1 %direct, %eligible_branch
  br i1 %take_direct, label %native, label %normalize
native:
  %a_fp = bitcast i32 %lhs to float
  %b_fp = bitcast i32 %rhs to float
  %direct_product = fmul float %a_fp, %b_fp
  %direct_bits = bitcast float %direct_product to i32
  %direct_result = insertvalue { i32, i1, i1 } zeroinitializer, i32 %direct_bits, 0
  ret { i32, i1, i1 } %direct_result
normalize:
  ; Rebase to [1,2) to avoid host denormals, infinities and NaNs.
  %fa = and i32 %lhs, 8388607
  %fb = and i32 %rhs, 8388607
  %na = or i32 %fa, 1065353216
  %nb = or i32 %fb, 1065353216
  %na_fp = bitcast i32 %na to float
  %nb_fp = bitcast i32 %nb to float
  %native_product = fmul float %na_fp, %nb_fp
  %normalized_bits = bitcast float %native_product to i32
  %native_exp = lshr i32 %normalized_bits, 23
  %shift = sub i32 %native_exp, 127
  %exponent = add i32 %biased, %shift
  %overflow = icmp sgt i32 %exponent, 255
  %underflow = icmp slt i32 %exponent, 1
  %fraction = and i32 %normalized_bits, 8388607
  %exp_bits = shl i32 %exponent, 23
  %normal = or i32 %exp_bits, %fraction
  %bounded = select i1 %overflow, i32 2147483647, i32 %normal
  %absolute = select i1 %underflow, i32 zeroinitializer, i32 %bounded
  %nonzero = xor i1 %zero, true
  %magnitude = select i1 %zero, i32 zeroinitializer, i32 %absolute
  %sign_xor = xor i32 %lhs, %rhs
  %sign = and i32 %sign_xor, -2147483648
  %bits = or i32 %magnitude, %sign
  %o = and i1 %overflow, %nonzero
  %u = and i1 %underflow, %nonzero
  ; A rounded significand of exactly 2 can straddle a guest range
  ; boundary. Retain V5 flags and result for those lanes only.
  %two = icmp eq i32 %normalized_bits, 1073741824
  %low_edge = icmp eq i32 %biased, zeroinitializer
  %high_edge = icmp eq i32 %biased, 255
  %edge = or i1 %low_edge, %high_edge
  %ambiguous = and i1 %two, %edge
  %repair = and i1 %ambiguous, %nonzero
  %repair_branch = or i1 %repair, false
  br i1 %repair_branch, label %fallback, label %finish
fallback:
  %old = call { i32, i1, i1 } @ee_cop1_mul_bits(i32 %lhs, i32 %rhs)
  %old_bits = extractvalue { i32, i1, i1 } %old, 0
  %old_o = extractvalue { i32, i1, i1 } %old, 1
  %old_u = extractvalue { i32, i1, i1 } %old, 2
  %fixed_bits = select i1 %repair, i32 %old_bits, i32 %bits
  %fixed_o = select i1 %repair, i1 %old_o, i1 %o
  %fixed_u = select i1 %repair, i1 %old_u, i1 %u
  br label %finish
finish:
  %result_bits = phi i32 [ %bits, %normalize ], [ %fixed_bits, %fallback ]
  %result_o = phi i1 [ %o, %normalize ], [ %fixed_o, %fallback ]
  %result_u = phi i1 [ %u, %normalize ], [ %fixed_u, %fallback ]
  %r0 = insertvalue { i32, i1, i1 } zeroinitializer, i32 %result_bits, 0
  %r1 = insertvalue { i32, i1, i1 } %r0, i1 %result_o, 1
  %r2 = insertvalue { i32, i1, i1 } %r1, i1 %result_u, 2
  ret { i32, i1, i1 } %r2
}
)IR";

    inline constexpr char k_vu_aggressive_mul4_ir[] = R"IR(
define internal { <4 x i32>, <4 x i1>, <4 x i1> } @vu_aggressive_mul4(<4 x i32> %lhs, <4 x i32> %rhs, i1 %direct) alwaysinline {
entry:
  %ea_shift = lshr <4 x i32> %lhs, <i32 23, i32 23, i32 23, i32 23>
  %eb_shift = lshr <4 x i32> %rhs, <i32 23, i32 23, i32 23, i32 23>
  %ea = and <4 x i32> %ea_shift, <i32 255, i32 255, i32 255, i32 255>
  %eb = and <4 x i32> %eb_shift, <i32 255, i32 255, i32 255, i32 255>
  %sum = add <4 x i32> %ea, %eb
  %biased = sub <4 x i32> %sum, <i32 127, i32 127, i32 127, i32 127>
  %a_zero = icmp eq <4 x i32> %ea, zeroinitializer
  %b_zero = icmp eq <4 x i32> %eb, zeroinitializer
  %zero = or <4 x i1> %a_zero, %b_zero
  %a_offset = sub <4 x i32> %ea, <i32 1, i32 1, i32 1, i32 1>
  %b_offset = sub <4 x i32> %eb, <i32 1, i32 1, i32 1, i32 1>
  %a_normal = icmp ule <4 x i32> %a_offset, <i32 253, i32 253, i32 253, i32 253>
  %b_normal = icmp ule <4 x i32> %b_offset, <i32 253, i32 253, i32 253, i32 253>
  %both_normal = and <4 x i1> %a_normal, %b_normal
  %biased_offset = sub <4 x i32> %biased, <i32 1, i32 1, i32 1, i32 1>
  %range = icmp ule <4 x i32> %biased_offset, <i32 252, i32 252, i32 252, i32 252>
  %eligible = and <4 x i1> %both_normal, %range
  %eligible_mask = bitcast <4 x i1> %eligible to i4
  %eligible_branch = icmp eq i4 %eligible_mask, 15
  %take_direct = and i1 %direct, %eligible_branch
  br i1 %take_direct, label %native, label %normalize
native:
  %a_fp = bitcast <4 x i32> %lhs to <4 x float>
  %b_fp = bitcast <4 x i32> %rhs to <4 x float>
  %direct_product = fmul <4 x float> %a_fp, %b_fp
  %direct_bits = bitcast <4 x float> %direct_product to <4 x i32>
  %direct_result = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %direct_bits, 0
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %direct_result
normalize:
  ; Rebase to [1,2) to avoid host denormals, infinities and NaNs.
  %fa = and <4 x i32> %lhs, <i32 8388607, i32 8388607, i32 8388607, i32 8388607>
  %fb = and <4 x i32> %rhs, <i32 8388607, i32 8388607, i32 8388607, i32 8388607>
  %na = or <4 x i32> %fa, <i32 1065353216, i32 1065353216, i32 1065353216, i32 1065353216>
  %nb = or <4 x i32> %fb, <i32 1065353216, i32 1065353216, i32 1065353216, i32 1065353216>
  %na_fp = bitcast <4 x i32> %na to <4 x float>
  %nb_fp = bitcast <4 x i32> %nb to <4 x float>
  %native_product = fmul <4 x float> %na_fp, %nb_fp
  %normalized_bits = bitcast <4 x float> %native_product to <4 x i32>
  %native_exp = lshr <4 x i32> %normalized_bits, <i32 23, i32 23, i32 23, i32 23>
  %shift = sub <4 x i32> %native_exp, <i32 127, i32 127, i32 127, i32 127>
  %exponent = add <4 x i32> %biased, %shift
  %overflow = icmp sgt <4 x i32> %exponent, <i32 255, i32 255, i32 255, i32 255>
  %underflow = icmp slt <4 x i32> %exponent, <i32 1, i32 1, i32 1, i32 1>
  %fraction = and <4 x i32> %normalized_bits, <i32 8388607, i32 8388607, i32 8388607, i32 8388607>
  %exp_bits = shl <4 x i32> %exponent, <i32 23, i32 23, i32 23, i32 23>
  %normal = or <4 x i32> %exp_bits, %fraction
  %bounded = select <4 x i1> %overflow, <4 x i32> <i32 2147483647, i32 2147483647, i32 2147483647, i32 2147483647>, <4 x i32> %normal
  %absolute = select <4 x i1> %underflow, <4 x i32> zeroinitializer, <4 x i32> %bounded
  %nonzero = xor <4 x i1> %zero, <i1 true, i1 true, i1 true, i1 true>
  %magnitude = select <4 x i1> %zero, <4 x i32> zeroinitializer, <4 x i32> %absolute
  %sign_xor = xor <4 x i32> %lhs, %rhs
  %sign = and <4 x i32> %sign_xor, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bits = or <4 x i32> %magnitude, %sign
  %o = and <4 x i1> %overflow, %nonzero
  %u = and <4 x i1> %underflow, %nonzero
  ; A rounded significand of exactly 2 can straddle a guest range
  ; boundary. Retain V5 flags and result for those lanes only.
  %two = icmp eq <4 x i32> %normalized_bits, <i32 1073741824, i32 1073741824, i32 1073741824, i32 1073741824>
  %low_edge = icmp eq <4 x i32> %biased, zeroinitializer
  %high_edge = icmp eq <4 x i32> %biased, <i32 255, i32 255, i32 255, i32 255>
  %edge = or <4 x i1> %low_edge, %high_edge
  %ambiguous = and <4 x i1> %two, %edge
  %repair = and <4 x i1> %ambiguous, %nonzero
  %repair_mask = bitcast <4 x i1> %repair to i4
  %repair_branch = icmp ne i4 %repair_mask, 0
  br i1 %repair_branch, label %fallback, label %finish
fallback:
  %old = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mul4(<4 x i32> %lhs, <4 x i32> %rhs)
  %old_bits = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 0
  %old_o = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 1
  %old_u = extractvalue { <4 x i32>, <4 x i1>, <4 x i1> } %old, 2
  %fixed_bits = select <4 x i1> %repair, <4 x i32> %old_bits, <4 x i32> %bits
  %fixed_o = select <4 x i1> %repair, <4 x i1> %old_o, <4 x i1> %o
  %fixed_u = select <4 x i1> %repair, <4 x i1> %old_u, <4 x i1> %u
  br label %finish
finish:
  %result_bits = phi <4 x i32> [ %bits, %normalize ], [ %fixed_bits, %fallback ]
  %result_o = phi <4 x i1> [ %o, %normalize ], [ %fixed_o, %fallback ]
  %result_u = phi <4 x i1> [ %u, %normalize ], [ %fixed_u, %fallback ]
  %r0 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %result_bits, 0
  %r1 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } %r0, <4 x i1> %result_o, 1
  %r2 = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } %r1, <4 x i1> %result_u, 2
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %r2
}
)IR";
}
