#pragma once

namespace llvm
{
    // Development-only bounded polynomial candidates. Coefficients and
    // accumulation order follow the shared EFU implementation. Explicit
    // binary32 operations; no contraction or reassociation. Return zero
    // on refusal, otherwise the existing packed latency/result.
    inline constexpr char k_efu_native_poly_ir[] = R"IR(
define internal i64 @efu_native_esin(i32 %raw) alwaysinline {
entry:
  %abs = and i32 %raw, 2147483647
  %offset = sub i32 %abs, 1040187392
  %ok = icmp ule i32 %offset, 25165824
  br i1 %ok, label %native, label %reject
native:
  %x = bitcast i32 %raw to float
  %square = fmul float %x, %x
  %term0 = fmul float %x, bitcast (i32 1065353216 to float)
  %p1 = fmul float %x, %square
  %term1 = fmul float %p1, bitcast (i32 3190467236 to float)
  %sum1 = fadd float %term0, %term1
  %p2 = fmul float %p1, %square
  %term2 = fmul float %p2, bitcast (i32 1007191870 to float)
  %sum2 = fadd float %sum1, %term2
  %p3 = fmul float %p2, %square
  %term3 = fmul float %p3, bitcast (i32 3109007903 to float)
  %sum3 = fadd float %sum2, %term3
  %p4 = fmul float %p3, %square
  %term4 = fmul float %p4, bitcast (i32 909024276 to float)
  %sum4 = fadd float %sum3, %term4
  %bits = bitcast float %sum4 to i32
  %wide = zext i32 %bits to i64
  %packed = or i64 %wide, 124554051584
  ret i64 %packed
reject:
  ret i64 0
}

define internal i64 @efu_native_atan(i32 %yraw, i32 %xraw) alwaysinline {
entry:
  ; Both inputs positive in [0.125,8). No denominator cancellation.
  %yd = sub i32 %yraw, 1040187392
  %xd = sub i32 %xraw, 1040187392
  %yok = icmp ult i32 %yd, 50331648
  %xok = icmp ult i32 %xd, 50331648
  %ok = and i1 %yok, %xok
  br i1 %ok, label %reduce, label %reject
reduce:
  %y = bitcast i32 %yraw to float
  %x = bitcast i32 %xraw to float
  %difference = fsub float %y, %x
  %sum = fadd float %y, %x
  %reduced = fdiv float %difference, %sum
  %rbits = bitcast float %reduced to i32
  %abs = and i32 %rbits, 2147483647
  ; Avoid near-zero polynomial inputs and the near -1 cancellation.
  %rd = sub i32 %abs, 1040187392
  %rok = icmp ule i32 %rd, 16777216
  br i1 %rok, label %native, label %reject
native:
  %square = fmul float %reduced, %reduced
  %p1 = fmul float %square, %reduced
  %term0 = fmul float bitcast (i32 1065353205 to float), %reduced
  %term1 = fmul float %p1, bitcast (i32 3198854684 to float)
  %s1 = fadd float %term0, %term1
  %p2 = fmul float %p1, %square
  %term2 = fmul float %p2, bitcast (i32 1045184678 to float)
  %s2 = fadd float %s1, %term2
  %p3 = fmul float %p2, %square
  %term3 = fmul float %p3, bitcast (i32 3188616291 to float)
  %s3 = fadd float %s2, %term3
  %p4 = fmul float %p3, %square
  %term4 = fmul float %p4, bitcast (i32 1036351455 to float)
  %s4 = fadd float %s3, %term4
  %p5 = fmul float %p4, %square
  %term5 = fmul float %p5, bitcast (i32 3177513412 to float)
  %s5 = fadd float %s4, %term5
  %p6 = fmul float %p5, %square
  %term6 = fmul float %p6, bitcast (i32 1018369618 to float)
  %s6 = fadd float %s5, %term6
  %p7 = fmul float %p6, %square
  %offset = fadd float %s6, bitcast (i32 1061752795 to float)
  %term7 = fmul float %p7, bitcast (i32 3146045415 to float)
  %final = fadd float %offset, %term7
  %bits = bitcast float %final to i32
  %wide = zext i32 %bits to i64
  %packed = or i64 %wide, 231928233984
  ret i64 %packed
reject:
  ret i64 0
}

define internal i64 @efu_native_eexp(i32 %raw) alwaysinline {
entry:
  %abs = and i32 %raw, 2147483647
  %offset = sub i32 %abs, 1040187392
  %ok = icmp ule i32 %offset, 25165824
  br i1 %ok, label %native, label %reject
native:
  %x = bitcast i32 %raw to float
  %term0 = fmul float %x, bitcast (i32 1048575912 to float)
  %p1 = fmul float %x, %x
  %term1 = fmul float %p1, bitcast (i32 1023412212 to float)
  %p2 = fmul float %p1, %x
  %term2 = fmul float %p2, bitcast (i32 992596991 to float)
  %p3 = fmul float %p2, %x
  %term3 = fmul float %p3, bitcast (i32 959702355 to float)
  %p4 = fmul float %p3, %x
  %term4 = fmul float %p4, bitcast (i32 917910800 to float)
  %p5 = fmul float %p4, %x
  %term5 = fmul float %p5, bitcast (i32 892953004 to float)
  %s02 = fadd float %term0, %term2
  %s13 = fadd float %term1, %term3
  %s03 = fadd float %s02, %s13
  %with_one = fadd float 1.000000e+00, %s03
  %s4 = fadd float %with_one, %term4
  %s5 = fadd float %s4, %term5
  %square = fmul float %s5, %s5
  %fourth = fmul float %square, %square
  %inverse = fdiv float 1.000000e+00, %fourth
  %bits = bitcast float %inverse to i32
  %wide = zext i32 %bits to i64
  %packed = or i64 %wide, 188978561024
  ret i64 %packed
reject:
  ret i64 0
}
)IR";
}
