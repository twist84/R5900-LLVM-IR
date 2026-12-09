#pragma once

#include <string>

namespace llvm
{
    // Fraction is 0, 4, 12 or 15. Classify invalid FTOI inputs before
    // fptosi; ITOF accepts host round-to-nearest instead of truncation.
    inline constexpr char k_ee_native_conversion_ir[] = R"IR(
define internal i32 @native_vu_to_fixed(i32 %x, i32 %fraction) alwaysinline {
entry:
  %adjustment = shl i32 %fraction, 23
  %shift = lshr i32 %x, 23
  %exp = and i32 %shift, 255
  %e = add i32 %exp, %fraction
  %denormal = icmp eq i32 %exp, zeroinitializer
  %small = icmp ult i32 %e, 127
  %zero = or i1 %denormal, %small
  %large = icmp uge i32 %e, 158
  %invalid = or i1 %zero, %large
  %negative = icmp slt i32 %x, zeroinitializer
  %limit = select i1 %negative, i32 -2147483648, i32 2147483647
  %scaled = add i32 %x, %adjustment
  %safe = select i1 %invalid, i32 zeroinitializer, i32 %scaled
  %float = bitcast i32 %safe to float
  %integer = fptosi float %float to i32
  %saturated = select i1 %large, i32 %limit, i32 %integer
  %result = select i1 %zero, i32 zeroinitializer, i32 %saturated
  ret i32 %result
}

define internal i32 @native_vu_from_fixed(i32 %x, i32 %fraction) alwaysinline {
entry:
  %adjustment = shl i32 %fraction, 23
  %float = sitofp i32 %x to float
  %bits = bitcast float %float to i32
  %scaled = sub i32 %bits, %adjustment
  %zero = icmp eq i32 %x, zeroinitializer
  %result = select i1 %zero, i32 zeroinitializer, i32 %scaled
  ret i32 %result
}

define internal <4 x i32> @native_vu_to_fixed4(<4 x i32> %x, i32 %fraction) alwaysinline {
entry:
  %frac0 = insertelement <4 x i32> poison, i32 %fraction, i32 0
  %frac = shufflevector <4 x i32> %frac0, <4 x i32> poison, <4 x i32> zeroinitializer
  %adjustment = shl <4 x i32> %frac, <i32 23, i32 23, i32 23, i32 23>
  %shift = lshr <4 x i32> %x, <i32 23, i32 23, i32 23, i32 23>
  %exp = and <4 x i32> %shift, <i32 255, i32 255, i32 255, i32 255>
  %e = add <4 x i32> %exp, %frac
  %denormal = icmp eq <4 x i32> %exp, zeroinitializer
  %small = icmp ult <4 x i32> %e, <i32 127, i32 127, i32 127, i32 127>
  %zero = or <4 x i1> %denormal, %small
  %large = icmp uge <4 x i32> %e, <i32 158, i32 158, i32 158, i32 158>
  %invalid = or <4 x i1> %zero, %large
  %negative = icmp slt <4 x i32> %x, zeroinitializer
  %limit = select <4 x i1> %negative, <4 x i32> <i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>, <4 x i32> <i32 2147483647, i32 2147483647, i32 2147483647, i32 2147483647>
  %scaled = add <4 x i32> %x, %adjustment
  %safe = select <4 x i1> %invalid, <4 x i32> zeroinitializer, <4 x i32> %scaled
  %float = bitcast <4 x i32> %safe to <4 x float>
  %integer = fptosi <4 x float> %float to <4 x i32>
  %saturated = select <4 x i1> %large, <4 x i32> %limit, <4 x i32> %integer
  %result = select <4 x i1> %zero, <4 x i32> zeroinitializer, <4 x i32> %saturated
  ret <4 x i32> %result
}

define internal <4 x i32> @native_vu_from_fixed4(<4 x i32> %x, i32 %fraction) alwaysinline {
entry:
  %frac0 = insertelement <4 x i32> poison, i32 %fraction, i32 0
  %frac = shufflevector <4 x i32> %frac0, <4 x i32> poison, <4 x i32> zeroinitializer
  %adjustment = shl <4 x i32> %frac, <i32 23, i32 23, i32 23, i32 23>
  %float = sitofp <4 x i32> %x to <4 x float>
  %bits = bitcast <4 x float> %float to <4 x i32>
  %scaled = sub <4 x i32> %bits, %adjustment
  %zero = icmp eq <4 x i32> %x, zeroinitializer
  %result = select <4 x i1> %zero, <4 x i32> zeroinitializer, <4 x i32> %scaled
  ret <4 x i32> %result
}

)IR";

    inline void append_selected_native_conversion_ir(std::string& output)
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        output += k_ee_native_conversion_ir;
#else
        (void)output;
#endif
    }
}
