#pragma once

namespace llvm
{
    // A6.6a standalone EFU candidate. A nonzero high word reports
    // the existing model latency; zero rejects to the original callback.
    // The caller must keep the existing P pipeline and callback ABI.
    // Restrict normal operands to exponent 100..154. Squares, sums,
    // roots and reciprocal results stay normal except exact zero.
    // No contraction or reassociation; exponent-zero lanes flush to
    // signed zero. Scalar zero, exceptional ranges, cancellation and
    // reciprocal of an all-zero vector use the callback.
    inline constexpr char k_efu_native_simple_ir[] = R"IR(
declare float @llvm.sqrt.f32(float)

define internal i64 @efu_native_esadd(<4 x i32> %raw) alwaysinline {
entry:
  %input = shufflevector <4 x i32> %raw, <4 x i32> zeroinitializer, <4 x i32> <i32 0, i32 1, i32 2, i32 4>
  %shift = lshr <4 x i32> %input, <i32 23, i32 23, i32 23, i32 23>
  %exp = and <4 x i32> %shift, <i32 255, i32 255, i32 255, i32 255>
  %delta = sub <4 x i32> %exp, <i32 100, i32 100, i32 100, i32 100>
  %normal = icmp ule <4 x i32> %delta, <i32 54, i32 54, i32 54, i32 54>
  %zero = icmp eq <4 x i32> %exp, zeroinitializer
  %lane_ok = or <4 x i1> %normal, %zero
  %mask = bitcast <4 x i1> %lane_ok to i4
  %all = icmp eq i4 %mask, 15
  %ok = or i1 %all, false
  br i1 %ok, label %native, label %reject
native:
  %sign = and <4 x i32> %input, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bits = select <4 x i1> %zero, <4 x i32> %sign, <4 x i32> %input
  %fp = bitcast <4 x i32> %bits to <4 x float>
  %squared = fmul <4 x float> %fp, %fp
  %x0 = extractelement <4 x float> %squared, i32 0
  %x1 = extractelement <4 x float> %squared, i32 1
  %x2 = extractelement <4 x float> %squared, i32 2
  %xy = fadd float %x0, %x1
  %x = fadd float %xy, %x2
  %result_bits = bitcast float %x to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 47244640256
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_ersadd(<4 x i32> %raw) alwaysinline {
entry:
  %input = shufflevector <4 x i32> %raw, <4 x i32> zeroinitializer, <4 x i32> <i32 0, i32 1, i32 2, i32 4>
  %shift = lshr <4 x i32> %input, <i32 23, i32 23, i32 23, i32 23>
  %exp = and <4 x i32> %shift, <i32 255, i32 255, i32 255, i32 255>
  %delta = sub <4 x i32> %exp, <i32 100, i32 100, i32 100, i32 100>
  %normal = icmp ule <4 x i32> %delta, <i32 54, i32 54, i32 54, i32 54>
  %zero = icmp eq <4 x i32> %exp, zeroinitializer
  %lane_ok = or <4 x i1> %normal, %zero
  %mask = bitcast <4 x i1> %lane_ok to i4
  %all = icmp eq i4 %mask, 15
  %ok = or i1 %all, false
  br i1 %ok, label %native, label %reject
native:
  %sign = and <4 x i32> %input, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bits = select <4 x i1> %zero, <4 x i32> %sign, <4 x i32> %input
  %fp = bitcast <4 x i32> %bits to <4 x float>
  %squared = fmul <4 x float> %fp, %fp
  %x0 = extractelement <4 x float> %squared, i32 0
  %x1 = extractelement <4 x float> %squared, i32 1
  %x2 = extractelement <4 x float> %squared, i32 2
  %xy = fadd float %x0, %x1
  %x = fadd float %xy, %x2
  %nonzero = fcmp one float %x, 0.000000e+00
  br i1 %nonzero, label %compute, label %reject
compute:
  %quotient = fdiv float 1.000000e+00, %x
  %result_bits = bitcast float %quotient to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 77309411328
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_eleng(<4 x i32> %raw) alwaysinline {
entry:
  %input = shufflevector <4 x i32> %raw, <4 x i32> zeroinitializer, <4 x i32> <i32 0, i32 1, i32 2, i32 4>
  %shift = lshr <4 x i32> %input, <i32 23, i32 23, i32 23, i32 23>
  %exp = and <4 x i32> %shift, <i32 255, i32 255, i32 255, i32 255>
  %delta = sub <4 x i32> %exp, <i32 100, i32 100, i32 100, i32 100>
  %normal = icmp ule <4 x i32> %delta, <i32 54, i32 54, i32 54, i32 54>
  %zero = icmp eq <4 x i32> %exp, zeroinitializer
  %lane_ok = or <4 x i1> %normal, %zero
  %mask = bitcast <4 x i1> %lane_ok to i4
  %all = icmp eq i4 %mask, 15
  %ok = or i1 %all, false
  br i1 %ok, label %native, label %reject
native:
  %sign = and <4 x i32> %input, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bits = select <4 x i1> %zero, <4 x i32> %sign, <4 x i32> %input
  %fp = bitcast <4 x i32> %bits to <4 x float>
  %squared = fmul <4 x float> %fp, %fp
  %x0 = extractelement <4 x float> %squared, i32 0
  %x1 = extractelement <4 x float> %squared, i32 1
  %x2 = extractelement <4 x float> %squared, i32 2
  %xy = fadd float %x0, %x1
  %x = fadd float %xy, %x2
  %root = call float @llvm.sqrt.f32(float %x)
  %result_bits = bitcast float %root to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 77309411328
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_erleng(<4 x i32> %raw) alwaysinline {
entry:
  %input = shufflevector <4 x i32> %raw, <4 x i32> zeroinitializer, <4 x i32> <i32 0, i32 1, i32 2, i32 4>
  %shift = lshr <4 x i32> %input, <i32 23, i32 23, i32 23, i32 23>
  %exp = and <4 x i32> %shift, <i32 255, i32 255, i32 255, i32 255>
  %delta = sub <4 x i32> %exp, <i32 100, i32 100, i32 100, i32 100>
  %normal = icmp ule <4 x i32> %delta, <i32 54, i32 54, i32 54, i32 54>
  %zero = icmp eq <4 x i32> %exp, zeroinitializer
  %lane_ok = or <4 x i1> %normal, %zero
  %mask = bitcast <4 x i1> %lane_ok to i4
  %all = icmp eq i4 %mask, 15
  %ok = or i1 %all, false
  br i1 %ok, label %native, label %reject
native:
  %sign = and <4 x i32> %input, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bits = select <4 x i1> %zero, <4 x i32> %sign, <4 x i32> %input
  %fp = bitcast <4 x i32> %bits to <4 x float>
  %squared = fmul <4 x float> %fp, %fp
  %x0 = extractelement <4 x float> %squared, i32 0
  %x1 = extractelement <4 x float> %squared, i32 1
  %x2 = extractelement <4 x float> %squared, i32 2
  %xy = fadd float %x0, %x1
  %x = fadd float %xy, %x2
  %nonzero = fcmp one float %x, 0.000000e+00
  br i1 %nonzero, label %compute, label %reject
compute:
  %root = call float @llvm.sqrt.f32(float %x)
  %quotient = fdiv float 1.000000e+00, %root
  %result_bits = bitcast float %quotient to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 103079215104
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_esum(<4 x i32> %raw) alwaysinline {
entry:
  %input = or <4 x i32> %raw, zeroinitializer
  %shift = lshr <4 x i32> %input, <i32 23, i32 23, i32 23, i32 23>
  %exp = and <4 x i32> %shift, <i32 255, i32 255, i32 255, i32 255>
  %delta = sub <4 x i32> %exp, <i32 100, i32 100, i32 100, i32 100>
  %normal = icmp ule <4 x i32> %delta, <i32 54, i32 54, i32 54, i32 54>
  %zero = icmp eq <4 x i32> %exp, zeroinitializer
  %lane_ok = or <4 x i1> %normal, %zero
  %mask = bitcast <4 x i1> %lane_ok to i4
  %all = icmp eq i4 %mask, 15
  ; Exclude opposite-sign cancellation, including mixed signed zero.
  %signs = icmp slt <4 x i32> %input, zeroinitializer
  %sign_mask = bitcast <4 x i1> %signs to i4
  %positive = icmp eq i4 %sign_mask, 0
  %negative = icmp eq i4 %sign_mask, 15
  %same_sign = or i1 %positive, %negative
  %ok = and i1 %all, %same_sign
  br i1 %ok, label %native, label %reject
native:
  %sign = and <4 x i32> %input, <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>
  %bits = select <4 x i1> %zero, <4 x i32> %sign, <4 x i32> %input
  %fp = bitcast <4 x i32> %bits to <4 x float>
  %x0 = extractelement <4 x float> %fp, i32 0
  %x1 = extractelement <4 x float> %fp, i32 1
  %x2 = extractelement <4 x float> %fp, i32 2
  %xy = fadd float %x0, %x1
  %xyz = fadd float %xy, %x2
  %x3 = extractelement <4 x float> %fp, i32 3
  %x = fadd float %xyz, %x3
  %result_bits = bitcast float %x to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 51539607552
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_esqrt(i32 %raw) alwaysinline {
entry:
  %shift = lshr i32 %raw, 23
  %exp = and i32 %shift, 255
  %delta = sub i32 %exp, 100
  %ok = icmp ule i32 %delta, 54
  br i1 %ok, label %native, label %reject
native:
  %absolute = and i32 %raw, 2147483647
  %x = bitcast i32 %absolute to float
  %root = call float @llvm.sqrt.f32(float %x)
  %result_bits = bitcast float %root to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 51539607552
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_ersqrt(i32 %raw) alwaysinline {
entry:
  %shift = lshr i32 %raw, 23
  %exp = and i32 %shift, 255
  %delta = sub i32 %exp, 100
  %ok = icmp ule i32 %delta, 54
  br i1 %ok, label %native, label %reject
native:
  %absolute = and i32 %raw, 2147483647
  %x = bitcast i32 %absolute to float
  %root = call float @llvm.sqrt.f32(float %x)
  %quotient = fdiv float 1.000000e+00, %root
  %result_bits = bitcast float %quotient to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 77309411328
  ret i64 %result
reject:
  ret i64 0
}

define internal i64 @efu_native_ercpr(i32 %raw) alwaysinline {
entry:
  %shift = lshr i32 %raw, 23
  %exp = and i32 %shift, 255
  %delta = sub i32 %exp, 100
  %ok = icmp ule i32 %delta, 54
  br i1 %ok, label %native, label %reject
native:
  %x = bitcast i32 %raw to float
  %quotient = fdiv float 1.000000e+00, %x
  %result_bits = bitcast float %quotient to i32
  %wide = zext i32 %result_bits to i64
  %result = or i64 %wide, 51539607552
  ret i64 %result
reject:
  ret i64 0
}
)IR";
}
