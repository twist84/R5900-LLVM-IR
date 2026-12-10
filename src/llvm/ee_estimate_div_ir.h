#pragma once

namespace llvm
{
    // A6.5a candidate, selected only by the explicit x86-64 V8 policy.
    // Normalize operands before SSE estimates;
    // retain V5 packing and range-boundary fallback.
    inline constexpr char k_ee_estimate_div_ir[] = R"IR(
declare <4 x float> @llvm.x86.sse.rcp.ss(<4 x float>)
declare <4 x float> @llvm.x86.sse.rsqrt.ss(<4 x float>)

define internal i32 @estimate_div_bits(i32 %a, i32 %b, i1 %refine) alwaysinline {
entry:
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %delta = sub i32 %ae, %be
  %offset = add i32 %delta, 124
  ; Exact power-of-two divisors and equal significands must retain
  ; their exact quotient: an estimate can change downstream zero flags.
  %range = icmp ule i32 %offset, 249
  %afraction = and i32 %a, 8388607
  %bfraction = and i32 %b, 8388607
  %unit = icmp eq i32 %bfraction, 0
  %equal = icmp eq i32 %afraction, %bfraction
  %exact = or i1 %unit, %equal
  %inexact = xor i1 %exact, true
  %safe = and i1 %range, %inexact
  br i1 %safe, label %estimate, label %fallback
estimate:
  %af = and i32 %a, 8388607
  %ab = or i32 %af, 1065353216
  %ax = bitcast i32 %ab to float
  %bf = and i32 %b, 8388607
  %bb = or i32 %bf, 1065353216
  %x = bitcast i32 %bb to float
  %v = insertelement <4 x float> zeroinitializer, float %x, i32 0
  %e = call <4 x float> @llvm.x86.sse.rcp.ss(<4 x float> %v)
  %y = extractelement <4 x float> %e, i32 0
  br i1 %refine, label %newton, label %pack
newton:
  %xy = fmul float %x, %y
  %correction = fsub float 2.000000e+00, %xy
  %refined = fmul float %y, %correction
  br label %pack
pack:
  %reciprocal = phi float [ %y, %estimate ], [ %refined, %newton ]
  %quotient = fmul float %ax, %reciprocal
  %xor = xor i32 %a, %b
  %sign = and i32 %xor, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta, i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
fallback:
  %prior = call i32 @native_quotient(i32 %a, i32 %b) noinline
  ret i32 %prior
}

define internal i32 @estimate_rsqrt_bits(i32 %a, i32 %b, i1 %refine) alwaysinline {
entry:
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %twice = add i32 %be, 127
  %root_exp = lshr i32 %twice, 1
  %delta = sub i32 %ae, %root_exp
  %offset = add i32 %delta, 124
  ; A power-of-four divisor has an exact normalized root of one.
  %range = icmp ule i32 %offset, 249
  %bfraction = and i32 %b, 8388607
  %unit = icmp eq i32 %bfraction, 0
  %parity = and i32 %be, 1
  %odd = icmp ne i32 %parity, 0
  %exact = and i1 %unit, %odd
  %inexact = xor i1 %exact, true
  %safe = and i1 %range, %inexact
  br i1 %safe, label %estimate, label %fallback
estimate:
  %af = and i32 %a, 8388607
  %ab = or i32 %af, 1065353216
  %ax = bitcast i32 %ab to float
  %bb = call i32 @normalized_root_input(i32 %b, i32 %be)
  %x = bitcast i32 %bb to float
  %v = insertelement <4 x float> zeroinitializer, float %x, i32 0
  %e = call <4 x float> @llvm.x86.sse.rsqrt.ss(<4 x float> %v)
  %y = extractelement <4 x float> %e, i32 0
  br i1 %refine, label %newton, label %pack
newton:
  %half = fmul float %x, 5.000000e-01
  %hy = fmul float %half, %y
  %hyy = fmul float %hy, %y
  %correction = fsub float 1.500000e+00, %hyy
  %refined = fmul float %y, %correction
  br label %pack
pack:
  %reciprocal = phi float [ %y, %estimate ], [ %refined, %newton ]
  %quotient = fmul float %ax, %reciprocal
  %sign = and i32 %a, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta, i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
fallback:
  %prior = call i32 @native_rsqrt(i32 %a, i32 %b) noinline
  ret i32 %prior
}
)IR";
}
