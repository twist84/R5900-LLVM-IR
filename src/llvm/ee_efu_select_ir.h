#pragma once

#include "ee_efu_native_ir.h"
#include "ee_efu_poly_ir.h"

#include <string>
#include <string_view>

namespace llvm
{
    // Keep rejection and the runtime callback ABI within the helper.
    // Constant opcode/component calls fold during native optimization.
    inline constexpr char k_efu_select_ir[] = R"IR(
define internal i64 @efu_selected(ptr %callback, i32 %index, i32 %component, i32 %x, i32 %y, i32 %z, i32 %w) alwaysinline {
entry:
  %v0 = insertelement <4 x i32> poison, i32 %x, i32 0
  %v1 = insertelement <4 x i32> %v0, i32 %y, i32 1
  %v2 = insertelement <4 x i32> %v1, i32 %z, i32 2
  %v3 = insertelement <4 x i32> %v2, i32 %w, i32 3
  %lane = and i32 %component, 3
  %scalar = extractelement <4 x i32> %v3, i32 %lane
  switch i32 %index, label %fallback [
    i32 112, label %op112
    i32 113, label %op113
    i32 114, label %op114
    i32 115, label %op115
    i32 116, label %op116
    i32 117, label %op117
    i32 118, label %op118
    i32 120, label %op120
    i32 121, label %op121
    i32 122, label %op122
    i32 124, label %op124
    i32 125, label %op125
    i32 126, label %op126
  ]
op112:
  %r112 = call i64 @efu_native_esadd(<4 x i32> %v3)
  br label %select
op113:
  %r113 = call i64 @efu_native_ersadd(<4 x i32> %v3)
  br label %select
op114:
  %r114 = call i64 @efu_native_eleng(<4 x i32> %v3)
  br label %select
op115:
  %r115 = call i64 @efu_native_erleng(<4 x i32> %v3)
  br label %select
op116:
  %r116 = call i64 @efu_native_atan(i32 %y, i32 %x)
  br label %select
op117:
  %r117 = call i64 @efu_native_atan(i32 %z, i32 %x)
  br label %select
op118:
  %r118 = call i64 @efu_native_esum(<4 x i32> %v3)
  br label %select
op120:
  %r120 = call i64 @efu_native_esqrt(i32 %scalar)
  br label %select
op121:
  %r121 = call i64 @efu_native_ersqrt(i32 %scalar)
  br label %select
op122:
  %r122 = call i64 @efu_native_ercpr(i32 %scalar)
  br label %select
op124:
  %r124 = call i64 @efu_native_esin(i32 %scalar)
  br label %select
op125:
  %r125 = call i64 @efu_native_atan(i32 %scalar, i32 1065353216)
  br label %select
op126:
  %r126 = call i64 @efu_native_eexp(i32 %scalar)
  br label %select
select:
  %result = phi i64 [ %r112, %op112 ], [ %r113, %op113 ], [ %r114, %op114 ], [ %r115, %op115 ], [ %r116, %op116 ], [ %r117, %op117 ], [ %r118, %op118 ], [ %r120, %op120 ], [ %r121, %op121 ], [ %r122, %op122 ], [ %r124, %op124 ], [ %r125, %op125 ], [ %r126, %op126 ]
  %latency = lshr i64 %result, 32
  %accepted = icmp ne i64 %latency, 0
  br i1 %accepted, label %native, label %fallback
native:
  ret i64 %result
fallback:
  %prior = call i64 %callback(i32 %index, i32 %component, i32 %x, i32 %y, i32 %z, i32 %w)
  ret i64 %prior
}
)IR";

    inline void append_native_efu_ir(std::string& output)
    {
        constexpr std::string_view declaration = "declare float @llvm.sqrt.f32(float)";
        const std::string_view simple(k_efu_native_simple_ir);
        if (output.find(declaration) != std::string::npos)
        {
            output.append(simple.substr(simple.find(declaration) + declaration.size()));
        }
        else
        {
            output += simple;
        }
        output += k_efu_native_poly_ir;
        output += k_efu_select_ir;
    }
}
