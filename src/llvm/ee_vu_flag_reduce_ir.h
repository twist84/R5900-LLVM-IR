#pragma once

namespace llvm
{
    // Shared flag reduction. The caller must establish
    // MAC liveness independently; this helper cannot authorize dropping
    // an architectural write, history entry or callback observation.
    // Sticky product events and STATUS remain live in both variants.
    inline constexpr char k_vu_flag_reduce_ir[] = R"IR(

define internal { i32, i32 } @vu_flags_reduce(<4 x i32> %bits,
    <4 x i1> %under, <4 x i1> %over, <4 x i32> %events,
    i32 %mask, i32 %old, i1 %mac_live) alwaysinline {
entry:
  %masks = insertelement <4 x i32> poison, i32 %mask, i32 0
  %broadcast = shufflevector <4 x i32> %masks, <4 x i32> poison, <4 x i32> zeroinitializer
  %selected = and <4 x i32> %broadcast, <i32 8, i32 4, i32 2, i32 1>
  %active = icmp ne <4 x i32> %selected, zeroinitializer
  %exp = and <4 x i32> %bits, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %zero = icmp eq <4 x i32> %exp, zeroinitializer
  %negative = icmp slt <4 x i32> %bits, zeroinitializer
  %z = and <4 x i1> %zero, %active
  %s = and <4 x i1> %negative, %active
  %u = and <4 x i1> %under, %active
  %o = and <4 x i1> %over, %active
  %sticky_lanes = select <4 x i1> %active, <4 x i32> %events, <4 x i32> zeroinitializer
  %sticky = call i32 @llvm.vector.reduce.or.v4i32(<4 x i32> %sticky_lanes)
  br i1 %mac_live, label %live, label %dead
live:
  ; Concatenate all groups in architectural bit order before packing.
  %zs = shufflevector <4 x i1> %z, <4 x i1> %s, <8 x i32> <i32 3, i32 2, i32 1, i32 0, i32 7, i32 6, i32 5, i32 4>
  %uo = shufflevector <4 x i1> %u, <4 x i1> %o, <8 x i32> <i32 3, i32 2, i32 1, i32 0, i32 7, i32 6, i32 5, i32 4>
  %groups = shufflevector <8 x i1> %zs, <8 x i1> %uo, <16 x i32> <i32 0, i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, i32 7, i32 8, i32 9, i32 10, i32 11, i32 12, i32 13, i32 14, i32 15>
  %packed = bitcast <16 x i1> %groups to i16
  %mac = zext i16 %packed to i32
  %shift1 = lshr i32 %mac, 1
  %fold1 = or i32 %mac, %shift1
  %shift2 = lshr i32 %fold1, 2
  %fold2 = or i32 %fold1, %shift2
  %nibbles = and i32 %fold2, 4369
  ; Compress bit positions 0,4,8,12 to positions 12..15.
  %spread = mul i32 %nibbles, 4680
  %shifted = lshr i32 %spread, 12
  %live_current = and i32 %shifted, 15
  br label %finish
dead:
  ; Reduce active groups directly; no MAC lane-order permutation.
  %zi = bitcast <4 x i1> %z to i4
  %si = bitcast <4 x i1> %s to i4
  %ui = bitcast <4 x i1> %u to i4
  %oi = bitcast <4 x i1> %o to i4
  %za = icmp ne i4 %zi, 0
  %sa = icmp ne i4 %si, 0
  %ua = icmp ne i4 %ui, 0
  %oa = icmp ne i4 %oi, 0
  %c0 = insertelement <4 x i1> poison, i1 %za, i32 0
  %c1 = insertelement <4 x i1> %c0, i1 %sa, i32 1
  %c2 = insertelement <4 x i1> %c1, i1 %ua, i32 2
  %c3 = insertelement <4 x i1> %c2, i1 %oa, i32 3
  %c = bitcast <4 x i1> %c3 to i4
  %dead_current = zext i4 %c to i32
  br label %finish
finish:
  %out_mac = phi i32 [ %mac, %live ], [ 0, %dead ]
  %current = phi i32 [ %live_current, %live ], [ %dead_current, %dead ]
  %preserved = and i32 %old, 4080
  %current_sticky = shl i32 %current, 6
  %flags = or i32 %current, %current_sticky
  %s0 = or i32 %preserved, %sticky
  %status = or i32 %s0, %flags
  %r0 = insertvalue { i32, i32 } zeroinitializer, i32 %out_mac, 0
  %r1 = insertvalue { i32, i32 } %r0, i32 %status, 1
  ret { i32, i32 } %r1
}
)IR";

    // Caller proves both MAC and current FMAC STATUS dead until overwrite.
    // Preserve FDIV current/sticky and every active-lane sticky event.
    inline constexpr char k_vu_status_sticky_ir[] = R"IR(
define internal i32 @vu_status_sticky(<4 x i32> %bits,
    <4 x i1> %u, <4 x i1> %o, <4 x i32> %events,
    i32 %mask, i32 %old) alwaysinline {
entry:
  %m = insertelement <4 x i32> poison, i32 %mask, i32 0
  %broadcast = shufflevector <4 x i32> %m, <4 x i32> poison, <4 x i32> zeroinitializer
  %selected = and <4 x i32> %broadcast, <i32 8, i32 4, i32 2, i32 1>
  %active = icmp ne <4 x i32> %selected, zeroinitializer
  %exp = and <4 x i32> %bits, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %z = icmp eq <4 x i32> %exp, zeroinitializer
  %s = icmp slt <4 x i32> %bits, zeroinitializer
  %zf = select <4 x i1> %z, <4 x i32> <i32 64, i32 64, i32 64, i32 64>, <4 x i32> zeroinitializer
  %sf = select <4 x i1> %s, <4 x i32> <i32 128, i32 128, i32 128, i32 128>, <4 x i32> zeroinitializer
  %uf = select <4 x i1> %u, <4 x i32> <i32 256, i32 256, i32 256, i32 256>, <4 x i32> zeroinitializer
  %of = select <4 x i1> %o, <4 x i32> <i32 512, i32 512, i32 512, i32 512>, <4 x i32> zeroinitializer
  %zs = or <4 x i32> %zf, %sf
  %uo = or <4 x i32> %uf, %of
  %current_events = or <4 x i32> %zs, %uo
  %all_events = or <4 x i32> %current_events, %events
  %lanes = select <4 x i1> %active, <4 x i32> %all_events, <4 x i32> zeroinitializer
  %sticky = call i32 @llvm.vector.reduce.or.v4i32(<4 x i32> %lanes)
  %old_live = and i32 %old, 4080
  %result = or i32 %old_live, %sticky
  ret i32 %result
}
)IR";
}
