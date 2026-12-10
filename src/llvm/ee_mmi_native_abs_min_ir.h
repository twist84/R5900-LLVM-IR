#pragma once

namespace llvm
{
    // Exact narrow-lane MMI candidates. The absolute magnitude is
    // unsigned so INT_MIN clamps to INT_MAX without widening or poison.
    // Signed minimum explicitly uses LLVM's lane-sized intrinsic.
    // Development-only until compiled measurements qualify selection.
    inline constexpr char k_mmi_native_abs_min_ir[] = R"IR(
declare <4 x i32> @llvm.abs.v4i32(<4 x i32>, i1 immarg)
declare <4 x i32> @llvm.umin.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.smin.v4i32(<4 x i32>, <4 x i32>)

define internal <4 x i32> @mmi_pabs_32(<4 x i32> %a) alwaysinline {
  ; false makes INT_MIN a defined wrapped absolute magnitude.
  %abs = call <4 x i32> @llvm.abs.v4i32(<4 x i32> %a, i1 false)
  %clamp = call <4 x i32> @llvm.umin.v4i32(<4 x i32> %abs, <4 x i32> <i32 2147483647, i32 2147483647, i32 2147483647, i32 2147483647>)
  ret <4 x i32> %clamp
}
define internal <4 x i32> @mmi_pmin_32(<4 x i32> %a, <4 x i32> %b) alwaysinline {
  %r = call <4 x i32> @llvm.smin.v4i32(<4 x i32> %a, <4 x i32> %b)
  ret <4 x i32> %r
}

declare <8 x i16> @llvm.abs.v8i16(<8 x i16>, i1 immarg)
declare <8 x i16> @llvm.umin.v8i16(<8 x i16>, <8 x i16>)
declare <8 x i16> @llvm.smin.v8i16(<8 x i16>, <8 x i16>)

define internal <8 x i16> @mmi_pabs_16(<8 x i16> %a) alwaysinline {
  ; false makes INT_MIN a defined wrapped absolute magnitude.
  %abs = call <8 x i16> @llvm.abs.v8i16(<8 x i16> %a, i1 false)
  %clamp = call <8 x i16> @llvm.umin.v8i16(<8 x i16> %abs, <8 x i16> <i16 32767, i16 32767, i16 32767, i16 32767, i16 32767, i16 32767, i16 32767, i16 32767>)
  ret <8 x i16> %clamp
}
define internal <8 x i16> @mmi_pmin_16(<8 x i16> %a, <8 x i16> %b) alwaysinline {
  %r = call <8 x i16> @llvm.smin.v8i16(<8 x i16> %a, <8 x i16> %b)
  ret <8 x i16> %r
}
)IR";
}
