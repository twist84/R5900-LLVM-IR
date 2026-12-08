#pragma once

namespace ee::vu1_ir_detail
{
// Integer-only VU arithmetic matching ee_vu1_fp.h. No host FP,
// fast-math, or out-of-range shifts. These helpers are module-local.
inline constexpr const char* k_fp_ir = R"IR(
declare i32 @llvm.ctlz.i32(i32, i1 immarg)
declare i32 @llvm.vector.reduce.or.v4i32(<4 x i32>)

; Each ring stores the last eight writes in issue order, not timestamp
; order (FCSET and FSSET can publish retroactively visible values).
define internal void @vu_flag_push(ptr %head, ptr %times, ptr %values,
    i32 %time, i32 %value) alwaysinline {
  %h = load i32, ptr %head, align 4
  %index = and i32 %h, 7
  %tp = getelementptr i32, ptr %times, i32 %index
  %vp = getelementptr i32, ptr %values, i32 %index
  store i32 %time, ptr %tp, align 4
  store i32 %value, ptr %vp, align 4
  %next = add i32 %h, 1
  store i32 %next, ptr %head, align 4
  ret void
}

define internal i32 @vu_flag_read(ptr %head, ptr %times, ptr %values,
    i32 %now) alwaysinline {
entry:
  %h = load i32, ptr %head, align 4
  br label %scan
scan:
  %k = phi i32 [1, %entry], [%next, %scan]
  %offset = sub i32 %h, %k
  %index = and i32 %offset, 7
  %tp = getelementptr i32, ptr %times, i32 %index
  %ts = load i32, ptr %tp, align 4
  %ready = add i32 %ts, 4
  %visible = icmp ule i32 %ready, %now
  %oldest = icmp eq i32 %k, 8
  %done = or i1 %visible, %oldest
  %next = add i32 %k, 1
  br i1 %done, label %result, label %scan
result:
  %vp = getelementptr i32, ptr %values, i32 %index
  %value = load i32, ptr %vp, align 4
  ret i32 %value
}

; Q-unit arithmetic calls the module-local signed-digit recurrence.
define internal i32 @vu_div(i32 %a, i32 %b) alwaysinline {
  %r = call i32 @ee_cop1_radix_quotient(i32 %a, i32 %b)
  ret i32 %r
}

define internal i32 @vu_sqrt(i32 %a) alwaysinline {
  %r = call i32 @ee_cop1_radix_root(i32 %a)
  ret i32 %r
}

define internal i32 @vu_rsqrt(i32 %a, i32 %b) alwaysinline {
  %r = call i32 @ee_cop1_rsqrt_bits(i32 %a, i32 %b)
  ret i32 %r
}

; The same scalar pipeline machinery can be used for Q and P. Ready=0
; means no pending value; wait advances the total cycle counter only.
define internal void @vu_scalar_sync(ptr %current, ptr %ready, ptr %value,
    i32 %now) alwaysinline {
entry:
  %r = load i32, ptr %ready, align 4
  %pending = icmp ne i32 %r, 0
  %due = icmp uge i32 %now, %r
  %commit = and i1 %pending, %due
  br i1 %commit, label %publish, label %done
publish:
  %v = load i32, ptr %value, align 4
  store i32 %v, ptr %current, align 4
  store i32 0, ptr %ready, align 4
  br label %done
done:
  ret void
}

define internal i32 @vu_scalar_wait(ptr %current, ptr %ready, ptr %value,
    ptr %cycle) alwaysinline {
entry:
  %now = load i32, ptr %cycle, align 4
  %r = load i32, ptr %ready, align 4
  %stall = icmp ugt i32 %r, %now
  %elapsed = select i1 %stall, i32 %r, i32 %now
  store i32 %elapsed, ptr %cycle, align 4
  %busy = icmp ne i32 %r, 0
  br i1 %busy, label %publish, label %done
publish:
  %v = load i32, ptr %value, align 4
  store i32 %v, ptr %current, align 4
  store i32 0, ptr %ready, align 4
  br label %done
done:
  ret i32 %elapsed
}

define internal void @vu_scalar_schedule(ptr %current, ptr %ready, ptr %value,
    ptr %cycle, i32 %new_value, i32 %latency) alwaysinline {
  %now = call i32 @vu_scalar_wait(ptr %current, ptr %ready, ptr %value, ptr %cycle)
  %at = add i32 %now, %latency
  store i32 %new_value, ptr %value, align 4
  store i32 %at, ptr %ready, align 4
  ret void
}
; FDIV status is a separate retirement event, not an FMAC history
; entry. Publish Q and I/D together, preserving intervening sticky flags.
define internal void @vu_q_sync(ptr %q, ptr %ready, ptr %pending,
    ptr %status, ptr %flags, i32 %now) alwaysinline {
entry:
  %r = load i32, ptr %ready, align 4
  %busy = icmp ne i32 %r, 0
  %due = icmp uge i32 %now, %r
  %commit = and i1 %busy, %due
  br i1 %commit, label %publish, label %done
publish:
  %v = load i32, ptr %pending, align 4
  store i32 %v, ptr %q, align 4
  %f = load i32, ptr %flags, align 4
  %old = load i32, ptr %status, align 4
  %cleared = and i32 %old, -49
  %merged = or i32 %cleared, %f
  store i32 %merged, ptr %status, align 4
  store i32 0, ptr %ready, align 4
  br label %done
done:
  ret void
}

define internal void @vu_q_wait(ptr %q, ptr %ready, ptr %pending,
    ptr %status, ptr %flags, ptr %cycle) alwaysinline {
  %now = load i32, ptr %cycle, align 4
  %r = load i32, ptr %ready, align 4
  %stall = icmp ugt i32 %r, %now
  %elapsed = select i1 %stall, i32 %r, i32 %now
  store i32 %elapsed, ptr %cycle, align 4
  %busy = icmp ne i32 %r, 0
  br i1 %busy, label %publish, label %done
publish:
  %v = load i32, ptr %pending, align 4
  store i32 %v, ptr %q, align 4
  %f = load i32, ptr %flags, align 4
  %old = load i32, ptr %status, align 4
  %cleared = and i32 %old, -49
  %merged = or i32 %cleared, %f
  store i32 %merged, ptr %status, align 4
  store i32 0, ptr %ready, align 4
  br label %done
done:
  ret void
}
)IR";

} // namespace ee::vu1_ir_detail
