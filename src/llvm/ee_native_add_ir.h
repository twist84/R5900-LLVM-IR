#pragma once

#include "ee_cop1_add_ir.h"
#include "ee_native_mac_ir.h"
#include "ee_fmac_approx_ir.h"
#include "ee_vu_fmac_ir.h"
#include "ee_mixed_add_ir.h"

namespace llvm
{
    // Exponents 25..253 admit ordinary binary32 addition/subtraction
    // without range events, including the smallest nonzero cancellation.
    // Out-of-range operands use the unmodified strict arithmetic. Keep
    // the fallback out of the native hot body at this call site only;
    // prior MAC fallback calls retain their existing addition semantics.
    inline constexpr char k_ee_native_add_ir[] = R"IR(
define internal { i32, i1, i1 } @ee_native_add_bits(i32 %a, i32 %b, i1 %subtract) alwaysinline {
entry:
  %ae = and i32 %a, 2139095040
  %be = and i32 %b, 2139095040
  %ad = sub i32 %ae, 209715200
  %bd = sub i32 %be, 209715200
  %an = icmp ule i32 %ad, 1912602624
  %bn = icmp ule i32 %bd, 1912602624
  %ok = and i1 %an, %bn
  br i1 %ok, label %native, label %fallback
native:
  %af = bitcast i32 %a to float
  %bf = bitcast i32 %b to float
  br i1 %subtract, label %sub, label %add
sub:
  %difference = fsub float %af, %bf
  br label %pack
add:
  %sum = fadd float %af, %bf
  br label %pack
pack:
  %value = phi float [ %difference, %sub ], [ %sum, %add ]
  %bits = bitcast float %value to i32
  %result = insertvalue { i32, i1, i1 } zeroinitializer, i32 %bits, 0
  ret { i32, i1, i1 } %result
fallback:
  %strict = call { i32, i1, i1 } @ee_cop1_add_bits(i32 %a, i32 %b, i1 %subtract) noinline
  ret { i32, i1, i1 } %strict
}
)IR";
    inline constexpr char k_vu_native_add4_ir[] = R"IR(
define internal { <4 x i32>, <4 x i1>, <4 x i1> } @vu_native_add4(<4 x i32> %a, <4 x i32> %b, i1 %subtract) alwaysinline {
entry:
  %ae = and <4 x i32> %a, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %be = and <4 x i32> %b, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %ad = sub <4 x i32> %ae, <i32 209715200, i32 209715200, i32 209715200, i32 209715200>
  %bd = sub <4 x i32> %be, <i32 209715200, i32 209715200, i32 209715200, i32 209715200>
  %an = icmp ule <4 x i32> %ad, <i32 1912602624, i32 1912602624, i32 1912602624, i32 1912602624>
  %bn = icmp ule <4 x i32> %bd, <i32 1912602624, i32 1912602624, i32 1912602624, i32 1912602624>
  %ok = and <4 x i1> %an, %bn
  %mask = bitcast <4 x i1> %ok to i4
  %all = icmp eq i4 %mask, 15
  br i1 %all, label %native, label %fallback
native:
  %af = bitcast <4 x i32> %a to <4 x float>
  %bf = bitcast <4 x i32> %b to <4 x float>
  br i1 %subtract, label %sub, label %add
sub:
  %difference = fsub <4 x float> %af, %bf
  br label %pack
add:
  %sum = fadd <4 x float> %af, %bf
  br label %pack
pack:
  %value = phi <4 x float> [ %difference, %sub ], [ %sum, %add ]
  %bits = bitcast <4 x float> %value to <4 x i32>
  %result = insertvalue { <4 x i32>, <4 x i1>, <4 x i1> } zeroinitializer, <4 x i32> %bits, 0
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %result
fallback:
  %strict = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_add4(<4 x i32> %a, <4 x i32> %b, i1 %subtract) noinline
  ret { <4 x i32>, <4 x i1>, <4 x i1> } %strict
}
)IR";

    inline constexpr const char* selected_cop1_add_name()
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        return "ee_native_add_bits";
#else
        return "ee_cop1_add_bits";
#endif
    }

    inline void append_selected_cop1_add_ir(std::string& output)
    {
        output += k_ee_cop1_add_ir;
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        output += k_ee_native_add_ir;
        output += k_native_mac_scalar_ir;
#endif
    }

    inline std::string native_vu_plain_add_ir()
    {
        return approximate_fmac_product(k_vu_fmac_ir,
            "%sum = call { i32, i1, i1 } @ee_cop1_add_bits(",
            "%sum = call { i32, i1, i1 } @ee_native_add_bits(");
    }

    inline std::string native_vu_plain_add4_ir()
    {
#ifdef EE_AGGRESSIVE_NATIVE_ARITHMETIC
        return approximate_fmac_product(aggressive_vu_fmac4_ir(),
#else
        return approximate_fmac_product(approximate_vu_fmac4_ir(),
#endif
            "%sum = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_add4(",
#ifdef EE_MIXED_NATIVE_ADD
            "%sum = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mixed_add4(");
#else
            "%sum = call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_native_add4(");
#endif
    }

    inline void append_selected_vu_fmac_ir(std::string& output)
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        output += approximate_fmac_product(native_vu_plain_add_ir(),
            "@vu_fmac(", "@vu_fmac_prior(");
        output += k_native_vu_mac_ir;
#else
        output += k_vu_fmac_ir;
#endif
    }

    inline void append_selected_vu_fmac4_with_add_ir(std::string& output)
    {
#ifdef EE_APPROXIMATE_FMAC_PRODUCT
        output += approximate_fmac_product(native_vu_plain_add4_ir(),
            "@vu_fmac4(", "@vu_fmac4_prior(");
#ifdef EE_MIXED_NATIVE_ADD
        output += k_vu_mixed_add4_ir;
#else
        output += k_vu_native_add4_ir;
#endif
        output += k_native_mac_packed_ir;
        output += k_native_vu_mac4_ir;
#else
        output += k_vu_fmac4_ir;
#endif
    }
}
