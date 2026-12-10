#include "module_builder.h"
#include "../architecture/ee_scalar_constant.h"
#include "ee_cop1_rsqrt_ir.h"
#include "ee_cop1_add_ir.h"
#include "ee_cop1_mul_ir.h"
#include "ee_vu_fmac_ir.h"
#include "../runtime/ee_vu_fmac4_ir.h"
#include "ee_vu0_macro_ir.h"
#include "ee_runtime.h"
#include "ee_pcsx2_timing.h"
#include <cstddef>
#include <cassert>
#include "ee_opcode.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>
#include <algorithm>
#include <map>

namespace llvm {

module_builder::module_builder(llvm_context& ctx, int opt_level)
    : m_ctx(ctx)
{
    set_opt_level(opt_level);
}

void module_builder::set_opt_level(int level)
{
    if (level < 0) level = 0;
    if (level > 3) level = 3;
    m_opt_level = level;
}

void module_builder::header()
{
    m_out += "; ModuleID = 'ee_module'\n";
    m_out += "target datalayout = \"e-m:w-p:64:64-i64:64-f80:128-n8:16:32:64-S128\"\n";
    m_out += "target triple = \"x86_64-pc-windows-msvc\"\n";
    m_out += "\n";
    // Layout must match s_ee_cpu_state:
    // 0 gpr[32]{lo,hi}, 1 hi, 2 lo, 3 hi1, 4 lo1, 5 sa, 6 pc, 7 exit, 8 pad,
    // 9 cop0[32], 10 fpr[32], 11 vu0[32]{lo,hi}, 12 fcsr, 13 fpu_acc, 14 fpu_acc_overflow
    m_out += "%ee_cpu_state = type { "
             "[32 x { i64, i64 }], "
             "i64, i64, i64, i64, "
             "i32, i32, i32, i32, "
             "[32 x i32], "
             "[32 x i64], "
             "[32 x { i64, i64 }], "
             "i32, i32, i32 }\n";
    m_out += "\n";
}

void module_builder::declare_memory_helpers()
{
    m_out += "declare i8   @ee_mem_read8 (ptr, i32)\n";
    m_out += "declare i16  @ee_mem_read16(ptr, i32)\n";
    m_out += "declare i32  @ee_mem_read32(ptr, i32)\n";
    m_out += "declare i64  @ee_mem_read64(ptr, i32)\n";
    m_out += "declare void @ee_mem_read128(ptr, i32, ptr)\n";
    m_out += "declare void @ee_mem_write8 (ptr, i32, i8 )\n";
    m_out += "declare void @ee_mem_write16(ptr, i32, i16)\n";
    m_out += "declare void @ee_mem_write32(ptr, i32, i32)\n";
    m_out += "declare void @ee_mem_write64(ptr, i32, i64)\n";
    m_out += "declare void @ee_mem_write128(ptr, i32, ptr)\n";
    m_out += "declare void @ee_trace_guest_store(ptr, i32, i32, i32, i32, i32, i64, i32, i64, i64, i64, i64)\n";
    m_out += "declare void @ee_trace_guest_v0_write(ptr, i32, i32, i64, i64)\n";
    m_out += "declare i64 @ee_mem_lwl(ptr, i32, i64)\n";
    m_out += "declare i64 @ee_mem_lwr(ptr, i32, i64)\n";
    m_out += "declare i64 @ee_mem_ldl(ptr, i32, i64)\n";
    m_out += "declare i64 @ee_mem_ldr(ptr, i32, i64)\n";
    m_out += "declare void @ee_mem_swl(ptr, i32, i64)\n";
    m_out += "declare void @ee_mem_swr(ptr, i32, i64)\n";
    m_out += "declare void @ee_mem_sdl(ptr, i32, i64)\n";
    m_out += "declare void @ee_mem_sdr(ptr, i32, i64)\n";
    m_out += "declare i32 @llvm.ctlz.i32(i32, i1)\n";
    m_out += "declare float @llvm.sqrt.f32(float)\n";
    m_out += "declare float @llvm.fabs.f32(float)\n";
    m_out += "declare i32 @ee_raise_exception(ptr, ptr, i32, i32, i32, i32)\n";
    m_out += "declare i32 @ee_exception_return(ptr)\n";
    m_out += "declare void @ee_cop0_write(ptr, i32, i32)\n";
    m_out += "declare void @ee_cop0_clock_sync(ptr, ptr)\n";
    m_out += "declare void @ee_cop0_clock_write(ptr, ptr, i32, i32)\n";
    m_out += "declare i32 @ee_cop0_perf_transfer(ptr, ptr, i32)\n";
    m_out += "declare i32 @ee_vu0_qmfc2(ptr, ptr, i32, i32, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_qmtc2(ptr, ptr, i32, i32, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_cfc2(ptr, ptr, i32, i32, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_ctc2(ptr, ptr, i32, i32, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_macro_fmac(ptr, ptr, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_macro_scalar(ptr, ptr, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_macro_indexed_memory(ptr, ptr, i32, i32)\n";
    m_out += "declare i32 @ee_vu0_get_branch_condition(ptr)\n";
    m_out += "declare i32 @ee_cop0_get_branch_condition(ptr)\n";
    m_out += "\n";

    // Keep disabled diagnostic calls on the translated fast path. The
    // external helpers still own filtering, event limits and ring history.
    // Inspect runtime fields at each write, not once per function: a trace
    // budget can be consumed in the same translated block.
    static_assert(sizeof(bool) == 1u, "guest store trace flag ABI");
    m_out += "define internal void @ee_guard_guest_store_trace(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i32 %width, i64 %value, i32 %lane, i64 %base, i64 %sp, i64 %fp, i64 %ra) alwaysinline {\n";
    m_out += "entry:\n";
    m_out += "  %null = icmp eq ptr %rt, null\n";
    m_out += "  br i1 %null, label %done, label %check\n";
    m_out += "check:\n";
    m_out += "  %enabled_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_guest_store_trace_enabled)) + "\n";
    m_out += "  %enabled = load i8, ptr %enabled_ptr\n";
    m_out += "  %active = icmp ne i8 %enabled, 0\n";
    m_out += "  br i1 %active, label %invoke, label %done\n";
    m_out += "invoke:\n";
    m_out += "  call void @ee_trace_guest_store(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i32 %width, i64 %value, i32 %lane, i64 %base, i64 %sp, i64 %fp, i64 %ra)\n";
    m_out += "  br label %done\n";
    m_out += "done:\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";

    m_out += "define internal void @ee_guard_guest_v0_trace(ptr %rt, i32 %pc, i32 %op, i64 %old, i64 %new) alwaysinline {\n";
    m_out += "entry:\n";
    m_out += "  %null = icmp eq ptr %rt, null\n";
    m_out += "  br i1 %null, label %done, label %check\n";
    m_out += "check:\n";
    m_out += "  %remaining_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_guest_v0_trace_remaining)) + "\n";
    m_out += "  %remaining = load i32, ptr %remaining_ptr\n";
    m_out += "  %active = icmp ne i32 %remaining, 0\n";
    m_out += "  br i1 %active, label %invoke, label %done\n";
    m_out += "invoke:\n";
    m_out += "  call void @ee_trace_guest_v0_write(ptr %rt, i32 %pc, i32 %op, i64 %old, i64 %new)\n";
    m_out += "  br label %done\n";
    m_out += "done:\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";

    // The trace is a bounded, host-only stream for reference timing
    // calibration. Sequence numbers are reference instruction *slots*,
    // not validated R5900 cycles. Native reached instructions, annulled
    // branch-likely slots and RAM-interpreted commits use one schema.
    m_out += "define internal void @ee_trace_instruction_observation(ptr %rt, i32 %pc, i32 %opcode, i32 %kind, i64 %attempt, i64 %reference_slot) {\n";
    m_out += "entry:\n";
    m_out += "  %trace_ptr_field = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace)) + "\n";
    m_out += "  %trace_ptr = load ptr, ptr %trace_ptr_field\n";
    m_out += "  %trace_enabled = icmp ne ptr %trace_ptr, null\n";
    m_out += "  br i1 %trace_enabled, label %trace_window, label %done\n";
    m_out += "trace_window:\n";
    m_out += "  %first_field = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace_first_pc)) + "\n";
    m_out += "  %last_field = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace_last_pc)) + "\n";
    m_out += "  %first = load i32, ptr %first_field\n";
    m_out += "  %last = load i32, ptr %last_field\n";
    m_out += "  %above = icmp uge i32 %pc, %first\n";
    m_out += "  %below = icmp ule i32 %pc, %last\n";
    m_out += "  %in_window = and i1 %above, %below\n";
    m_out += "  br i1 %in_window, label %trace_capacity, label %done\n";
    m_out += "trace_capacity:\n";
    m_out += "  %count_field = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace_count)) + "\n";
    m_out += "  %capacity_field = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace_capacity)) + "\n";
    m_out += "  %used = load i32, ptr %count_field\n";
    m_out += "  %capacity = load i32, ptr %capacity_field\n";
    m_out += "  %has_space = icmp ult i32 %used, %capacity\n";
    m_out += "  br i1 %has_space, label %trace_write, label %trace_overflow\n";
    m_out += "trace_write:\n";
    m_out += "  %index = zext i32 %used to i64\n";
    m_out += "  %offset = mul i64 %index, " +
             std::to_string(sizeof(ee::s_ee_instruction_trace_entry)) + "\n";
    m_out += "  %slot = getelementptr i8, ptr %trace_ptr, i64 %offset\n";
    m_out += "  store i64 %attempt, ptr %slot\n";
    m_out += "  %slot_pc = getelementptr i8, ptr %slot, i64 " +
             std::to_string(offsetof(ee::s_ee_instruction_trace_entry, m_pc)) + "\n";
    m_out += "  %slot_op = getelementptr i8, ptr %slot, i64 " +
             std::to_string(offsetof(ee::s_ee_instruction_trace_entry, m_opcode_word)) + "\n";
    m_out += "  store i32 %pc, ptr %slot_pc\n";
    m_out += "  store i32 %opcode, ptr %slot_op\n";
    m_out += "  %slot_kind = getelementptr i8, ptr %slot, i64 " +
             std::to_string(offsetof(ee::s_ee_instruction_trace_entry, m_kind)) + "\n";
    m_out += "  store i32 %kind, ptr %slot_kind\n";
    m_out += "  %slot_reference = getelementptr i8, ptr %slot, i64 " +
             std::to_string(offsetof(ee::s_ee_instruction_trace_entry, m_reference_slot)) + "\n";
    m_out += "  store i64 %reference_slot, ptr %slot_reference\n";
    m_out += "  %slot_hle = getelementptr i8, ptr %slot, i64 " +
             std::to_string(offsetof(ee::s_ee_instruction_trace_entry, m_hle_service)) + "\n";
    m_out += "  store i32 0, ptr %slot_hle\n";
    m_out += "  %next_used = add i32 %used, 1\n";
    m_out += "  store i32 %next_used, ptr %count_field\n";
    m_out += "  br label %done\n";
    m_out += "trace_overflow:\n";
    m_out += "  %overflow_field = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace_overflow)) + "\n";
    m_out += "  store i32 1, ptr %overflow_field\n";
    m_out += "  br label %done\n";
    m_out += "done:\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";

    // Optional native issue-timing observation, with no host symbol
    // dependency. The callback is explicitly installed by the host and
    // may reject an event; a rejection is latched, never converted into
    // guessed cycles or a guest-visible interrupt.
    m_out += "define internal void @ee_observe_timing_event(ptr %rt, i32 %pc, i32 %opcode, i32 %kind, i64 %attempt, i64 %reference_slot) {\n";
    m_out += "entry:\n";
    m_out += "  %null = icmp eq ptr %rt, null\n";
    m_out += "  br i1 %null, label %done, label %check\n";
    m_out += "check:\n";
    m_out += "  %failed_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_timing_observer_failed)) + "\n";
    m_out += "  %failed = load i32, ptr %failed_ptr\n";
    m_out += "  %already_failed = icmp ne i32 %failed, 0\n";
    m_out += "  br i1 %already_failed, label %done, label %check_callback\n";
    m_out += "check_callback:\n";
    m_out += "  %cb_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_timing_observer)) + "\n";
    m_out += "  %callback = load ptr, ptr %cb_ptr\n";
    m_out += "  %enabled = icmp ne ptr %callback, null\n";
    m_out += "  br i1 %enabled, label %invoke, label %done\n";
    m_out += "invoke:\n";
    m_out += "  %user_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_timing_observer_user)) + "\n";
    m_out += "  %user = load ptr, ptr %user_ptr\n";
    m_out += "  %ok = call i1 %callback(ptr %user, i32 %pc, i32 %opcode, i32 %kind, i32 0, i64 %attempt, i64 %reference_slot)\n";
    m_out += "  br i1 %ok, label %done, label %reject\n";
    m_out += "reject:\n";
    m_out += "  store i32 1, ptr %failed_ptr\n";
    m_out += "  br label %done\n";
    m_out += "done:\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";

    // The normal instruction count path does not need the trace range,
    // capacity, callback rejection or publication machinery. Keep those
    // cold, but reload trace state AFTER the observer as before: a
    // callback may change the installed trace or its capacity.
    m_out += "define internal void @ee_publish_instruction_observation(ptr %rt, i32 %pc, i32 %opcode, i32 %kind, i64 %attempt, i64 %slot) noinline cold {\n";
    m_out += "entry:\n";
    m_out += "  call void @ee_observe_timing_event(ptr %rt, i32 %pc, i32 %opcode, i32 %kind, i64 %attempt, i64 %slot)\n";
    m_out += "  call void @ee_trace_instruction_observation(ptr %rt, i32 %pc, i32 %opcode, i32 %kind, i64 %attempt, i64 %slot)\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";

    // O5 uses the LLVM native backend without a middle-end inliner.
    // Emit the gate directly in the two counters, not as another
    // alwaysinline function that could still incur an actual host call.
    const auto emit_observation_gate = [&](uint32_t kind,
        const char* attempt_pointer, const char* slot_pointer)
    {
        m_out += "  %observer_ptr = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_timing_observer)) + "\n";
        m_out += "  %trace_ptr = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace)) + "\n";
        m_out += "  %observer = load ptr, ptr %observer_ptr\n";
        m_out += "  %trace = load ptr, ptr %trace_ptr\n";
        m_out += "  %has_observer = icmp ne ptr %observer, null\n";
        m_out += "  %has_trace = icmp ne ptr %trace, null\n";
        m_out += "  %enabled = or i1 %has_observer, %has_trace\n";
        m_out += "  br i1 %enabled, label %publish, label %done\n";
        m_out += "publish:\n";
        // No intermediate guest work or callback has run. Read the
        // just-updated counters only on this path so a backend-only
        // build can use memory increment instructions on the hot path.
        m_out += "  %published_count = load i64, ptr " + std::string(attempt_pointer) + "\n";
        m_out += "  %published_slot = load i64, ptr " + std::string(slot_pointer) + "\n";
        m_out += "  call void @ee_publish_instruction_observation(ptr %rt, i32 %pc, i32 %opcode, i32 " +
                 std::to_string(kind) + ", i64 %published_count, i64 %published_slot)\n";
        m_out += "  br label %done\n";
    };

    // Test-only shadow accounting. No new host callback or device clock.
    // The pre-instruction Config value selects the explicit DIE epoch.
    const auto emit_shadow_account = [&](const char* count)
    {
        if (!m_pcsx2_shadow)
        {
            return;
        }
        m_out += "  %shadow_config_ptr = getelementptr i8, ptr %cpu, i64 " +
                 std::to_string(offsetof(ee::s_ee_cpu_state, m_cop0) + 16u * sizeof(uint32_t)) + "\n";
        m_out += "  %shadow_config = load i32, ptr %shadow_config_ptr\n";
        m_out += "  %shadow_die_bit = and i32 %shadow_config, 262144\n";
        m_out += "  %shadow_die = icmp ne i32 %shadow_die_bit, 0\n";
        m_out += "  %shadow_doubled = shl i64 %weight, 1\n";
        m_out += "  %shadow_delta = select i1 %shadow_die, i64 %weight, i64 %shadow_doubled\n";
        m_out += "  %shadow_scale_overflow = icmp ugt i64 %weight, 9223372036854775807\n";
        m_out += "  %shadow_double = xor i1 %shadow_die, true\n";
        m_out += "  %shadow_scale_bad = and i1 %shadow_double, %shadow_scale_overflow\n";
        m_out += "  %shadow_cost_bad = icmp eq i64 %weight, 0\n";
        m_out += "  %shadow_cycles_ptr = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_pcsx2_shadow_eighth_cycles)) + "\n";
        m_out += "  %shadow_attempts_ptr = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_pcsx2_shadow_attempts)) + "\n";
        m_out += "  %shadow_failed_ptr = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_pcsx2_shadow_failed)) + "\n";
        m_out += "  %shadow_cycles = load i64, ptr %shadow_cycles_ptr\n";
        m_out += "  %shadow_attempts = load i64, ptr %shadow_attempts_ptr\n";
        m_out += "  %shadow_failed = load i32, ptr %shadow_failed_ptr\n";
        m_out += "  %shadow_new_cycles = add i64 %shadow_cycles, %shadow_delta\n";
        m_out += "  %shadow_new_attempts = add i64 %shadow_attempts, " + std::string(count) + "\n";
        m_out += "  %shadow_cycle_overflow = icmp ult i64 %shadow_new_cycles, %shadow_cycles\n";
        m_out += "  %shadow_attempt_overflow = icmp ult i64 %shadow_new_attempts, %shadow_attempts\n";
        m_out += "  %shadow_prior_failure = icmp ne i32 %shadow_failed, 0\n";
        m_out += "  %shadow_bad_weight = or i1 %shadow_cost_bad, %shadow_scale_bad\n";
        m_out += "  %shadow_bad_add = or i1 %shadow_cycle_overflow, %shadow_attempt_overflow\n";
        m_out += "  %shadow_bad = or i1 %shadow_bad_weight, %shadow_bad_add\n";
        m_out += "  %shadow_rejected = or i1 %shadow_bad, %shadow_prior_failure\n";
        m_out += "  %shadow_cycles_out = select i1 %shadow_rejected, i64 %shadow_cycles, i64 %shadow_new_cycles\n";
        m_out += "  %shadow_attempts_out = select i1 %shadow_rejected, i64 %shadow_attempts, i64 %shadow_new_attempts\n";
        m_out += "  %shadow_failed_out = zext i1 %shadow_rejected to i32\n";
        m_out += "  store i64 %shadow_cycles_out, ptr %shadow_cycles_ptr\n";
        m_out += "  store i64 %shadow_attempts_out, ptr %shadow_attempts_ptr\n";
        m_out += "  store i32 %shadow_failed_out, ptr %shadow_failed_ptr\n";
    };

    // Private helper avoids unresolved external symbols in MCJIT fixtures.
    // Count executed VALID guest instructions, not host dispatches/loops.
    // This is NOT an EE cycle counter and must not drive GS scanout.
    m_out += "define internal void @ee_count_guest_instruction(ptr %rt, i32 %pc, i32 %opcode";
    if (m_pcsx2_shadow)
    {
        m_out += ", ptr %cpu, i64 %weight";
    }
    m_out += ") {\n";
    m_out += "entry:\n";
    m_out += "  %valid_rt = icmp ne ptr %rt, null\n";
    m_out += "  br i1 %valid_rt, label %count, label %done\n";
    m_out += "count:\n";
    m_out += "  %counter_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_guest_instruction_attempts)) +
             "\n";
    m_out += "  %old_count = load i64, ptr %counter_ptr\n";
    m_out += "  %new_count = add i64 %old_count, 1\n";
    m_out += "  store i64 %new_count, ptr %counter_ptr\n";
    // Reference interpreter slot accounting is distinct from reached
    // instructions: a not-taken branch-likely reserves its annulled slot.
    // It is explicitly NOT an R5900 cycle clock or a scanout source.
    m_out += "  %ref_counter_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime,
                                     m_reference_instruction_slots)) + "\n";
    m_out += "  %ref_old = load i64, ptr %ref_counter_ptr\n";
    m_out += "  %ref_new = add i64 %ref_old, 1\n";
    m_out += "  store i64 %ref_new, ptr %ref_counter_ptr\n";
    emit_shadow_account("1");
    emit_observation_gate(0u, "%counter_ptr", "%ref_counter_ptr");
    m_out += "done:\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";

    // Pure scalar GPR runs contain no event producers or exception
    // edges. Observed runs retain the original per-instruction path.
    m_out += "define internal i1 @ee_try_count_alu_run(ptr %rt, i64 %count";
    if (m_pcsx2_shadow)
    {
        m_out += ", ptr %cpu, i64 %weight";
    }
    m_out += ") alwaysinline {\n";
    m_out += "entry:\n";
    m_out += "  %null = icmp eq ptr %rt, null\n";
    m_out += "  br i1 %null, label %accepted, label %check\n";
    m_out += "check:\n";
    m_out += "  %observer_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_timing_observer)) + "\n";
    m_out += "  %trace_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_instruction_trace)) + "\n";
    m_out += "  %observer = load ptr, ptr %observer_ptr\n";
    m_out += "  %trace = load ptr, ptr %trace_ptr\n";
    m_out += "  %no_observer = icmp eq ptr %observer, null\n";
    m_out += "  %no_trace = icmp eq ptr %trace, null\n";
    m_out += "  %quiet = and i1 %no_observer, %no_trace\n";
    m_out += "  br i1 %quiet, label %advance, label %observed\n";
    m_out += "advance:\n";
    m_out += "  %attempt_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_guest_instruction_attempts)) + "\n";
    m_out += "  %slot_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_reference_instruction_slots)) + "\n";
    m_out += "  %attempt = load i64, ptr %attempt_ptr\n";
    m_out += "  %slot = load i64, ptr %slot_ptr\n";
    m_out += "  %new_attempt = add i64 %attempt, %count\n";
    m_out += "  %new_slot = add i64 %slot, %count\n";
    m_out += "  store i64 %new_attempt, ptr %attempt_ptr\n";
    m_out += "  store i64 %new_slot, ptr %slot_ptr\n";
    emit_shadow_account("%count");
    m_out += "  br label %accepted\n";
    m_out += "accepted:\n";
    m_out += "  ret i1 true\n";
    m_out += "observed:\n";
    m_out += "  ret i1 false\n";
    m_out += "}\n\n";

    // The ps2-web-recomp reference interpreter charges two instruction
    // slots for a branch, including when branch-likely annuls its delay
    // instruction. This helper never increments the actual executed
    // instruction counter or touches the guest's architectural state.
    m_out += "define internal void @ee_count_reference_annulled_slot(ptr %rt, i32 %pc, i32 %opcode) {\n";
    m_out += "entry:\n";
    m_out += "  %is_null = icmp eq ptr %rt, null\n";
    m_out += "  br i1 %is_null, label %done, label %count\n";
    m_out += "count:\n";
    m_out += "  %ref_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime,
                                     m_reference_instruction_slots)) + "\n";
    m_out += "  %old = load i64, ptr %ref_ptr\n";
    m_out += "  %new = add i64 %old, 1\n";
    m_out += "  store i64 %new, ptr %ref_ptr\n";
    m_out += "  %attempt_ptr = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_guest_instruction_attempts)) + "\n";
    emit_observation_gate(1u, "%attempt_ptr", "%ref_ptr");
    m_out += "done:\n";
    m_out += "  ret void\n";
    m_out += "}\n\n";
}

void module_builder::begin_function(const char* func_name)
{
    m_vu0_failure_edges.clear();
    m_out += "define i32 @";
    m_out += func_name;
    m_out += "(ptr %cpu, ptr %rt) {\n";
    m_out += "entry:\n";
    m_quadword_entry_offset = m_out.size();
}

void module_builder::emit_vu0_failure_exit(const std::string& label, uint32_t pc)
{
    m_out += label + ":\n";
    const auto begin = m_out.size();
    const std::string pc_ptr = state_field(6);
    const std::string exit_ptr = state_field(7);
    m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
    m_out += "  store i32 4, ptr " + exit_ptr + "\n";
    m_out += "  ret i32 4\n";
    m_vu0_failure_edges.push_back({label, pc, begin, m_out.size()});
}

void module_builder::coalesce_vu0_failure_exits()
{
    if (m_vu0_failure_edges.size() < 2u)
    {
        return;
    }
    // All recorded blocks are terminal and have the same two stores and
    // return. Keep their predecessor labels and select the failing guest
    // PC in a shared block. No extra call or register publication occurs.
    const std::string shared = "vu0_failure_shared";
    for (auto it = m_vu0_failure_edges.rbegin(); it != m_vu0_failure_edges.rend(); ++it)
    {
        m_out.replace(it->m_begin, it->m_end - it->m_begin,
                      "  br label %" + shared + "\n");
    }
    m_out += shared + ":\n";
    const std::string failed_pc = newtemp();
    m_out += "  " + failed_pc + " = phi i32 ";
    bool first = true;
    for (const auto& edge : m_vu0_failure_edges)
    {
        if (!first)
        {
            m_out += ", ";
        }
        first = false;
        m_out += "[ " + std::to_string(edge.m_pc) + ", %" + edge.m_label + " ]";
    }
    m_out += "\n";
    const std::string pc_ptr = state_field(6);
    const std::string exit_ptr = state_field(7);
    m_out += "  store i32 " + failed_pc + ", ptr " + pc_ptr + "\n";
    m_out += "  store i32 4, ptr " + exit_ptr + "\n";
    m_out += "  ret i32 4\n";
}

void module_builder::end_function()
{
    coalesce_vu0_failure_exits();
    // Callers ensure every path already has a terminator.
    m_out += "}\n";

    // Saturation is target-neutral and needs declarations only for used
    // lane widths/operations; the selected LLVM target chooses native SIMD.
    for (const char* op : {"sadd", "ssub", "uadd", "usub"})
    {
        for (const auto& shape : {std::make_pair("v4i32", "<4 x i32>"),
                                 std::make_pair("v8i16", "<8 x i16>"),
                                 std::make_pair("v16i8", "<16 x i8>")})
        {
            const std::string name = std::string("@llvm.") + op + ".sat." + shape.first;
            const std::string type = shape.second;
            if (m_out.find(name + "(") != std::string::npos)
            {
                m_out += "declare " + type + " " + name + "(" + type + ", " + type + ")\n";
            }
        }
    }

    // Packed MMI absolute value uses a defined wrapped magnitude followed
    // by unsigned saturation. Emit each used overload once.
    for (const auto& shape : {std::make_pair("v4i32", "<4 x i32>"),
                             std::make_pair("v8i16", "<8 x i16>")})
    {
        const std::string type = shape.second;
        const std::string abs_name = std::string("@llvm.abs.") + shape.first;
        const std::string min_name = std::string("@llvm.umin.") + shape.first;
        if (m_out.find("call " + type + " " + abs_name + "(") != std::string::npos &&
            m_out.find("declare " + type + " " + abs_name + "(") == std::string::npos)
        {
            m_out += "declare " + type + " " + abs_name + "(" + type + ", i1 immarg)\n";
        }
        if (m_out.find("call " + type + " " + min_name + "(") != std::string::npos &&
            m_out.find("declare " + type + " " + min_name + "(") == std::string::npos)
        {
            m_out += "declare " + type + " " + min_name + "(" + type + ", " + type + ")\n";
        }
    }

    if (m_out.find("call i128 @llvm.fshr.i128(") != std::string::npos &&
        m_out.find("declare i128 @llvm.fshr.i128(") == std::string::npos)
    {
        m_out += "declare i128 @llvm.fshr.i128(i128, i128, i128)\n";
    }

    // Emit these only in modules that actually use them. Unrelated IR
    // retains its existing text/hash and native cache identity.
    if (m_out.find("call void @ee_mem_read128_guest(", m_quadword_entry_offset) != std::string::npos)
    {
        m_out.insert(m_quadword_entry_offset,
                     "  %quadword_read_slot = alloca { i64, i64 }, align 16\n");
        m_out += "\ndeclare void @ee_mem_read128_guest(ptr, i32, ptr)\n";
    }
    const std::string quadword_call = "call void @ee_store_quadword(";
    const auto first_quadword = m_out.find(quadword_call, m_quadword_entry_offset);
    if (first_quadword != std::string::npos)
    {
        // Do not assume the fallback is rare when direct RAM is disabled.
        // Outline repeated sites only. Keep the original helper definition
        // unchanged for the exact-body cross-module sharing experiment.
        const bool outline = m_out.find(quadword_call, first_quadword + quadword_call.size()) !=
                             std::string::npos;
        if (outline)
        {
            const std::string replacement = "call void @ee_store_quadword_outlined(";
            for (auto pos = first_quadword; pos != std::string::npos;
                 pos = m_out.find(quadword_call, pos + replacement.size()))
            {
                m_out.replace(pos, quadword_call.size(), replacement);
            }
        }
        // The caller has already tried the fused RAM path. Preserve
        // trace/write interleaving for scalar fallback, but keep a
        // hardware FIFO quadword indivisible (both traces precede its write).
        m_out += R"IR(
declare i32 @ee_mem_try_write128_ram(ptr, i32, i64, i64)
declare i32 @ee_mem_is_quadword_fifo(ptr, i32)
declare void @ee_mem_write128_words(ptr, i32, i64, i64)
define internal void @ee_store_quadword(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i64 %lo, i64 %hi, i64 %base, i64 %sp, i64 %fp, i64 %ra) alwaysinline {
entry:
  %fifo_flag = call i32 @ee_mem_is_quadword_fifo(ptr %rt, i32 %affected)
  %fifo = icmp ne i32 %fifo_flag, 0
  br i1 %fifo, label %fifo_write, label %scalar_write
fifo_write:
  call void @ee_guard_guest_store_trace(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i32 8, i64 %lo, i32 0, i64 %base, i64 %sp, i64 %fp, i64 %ra)
  %fifo_effective8 = add i32 %effective, 8
  %fifo_affected8 = add i32 %affected, 8
  call void @ee_guard_guest_store_trace(ptr %rt, i32 %pc, i32 %op, i32 %fifo_effective8, i32 %fifo_affected8, i32 8, i64 %hi, i32 1, i64 %base, i64 %sp, i64 %fp, i64 %ra)
  call void @ee_mem_write128_words(ptr %rt, i32 %affected, i64 %lo, i64 %hi)
  br label %done
scalar_write:
  call void @ee_guard_guest_store_trace(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i32 8, i64 %lo, i32 0, i64 %base, i64 %sp, i64 %fp, i64 %ra)
  call void @ee_mem_write64(ptr %rt, i32 %affected, i64 %lo)
  %effective8 = add i32 %effective, 8
  %affected8 = add i32 %affected, 8
  call void @ee_guard_guest_store_trace(ptr %rt, i32 %pc, i32 %op, i32 %effective8, i32 %affected8, i32 8, i64 %hi, i32 1, i64 %base, i64 %sp, i64 %fp, i64 %ra)
  call void @ee_mem_write64(ptr %rt, i32 %affected8, i64 %hi)
  br label %done
done:
  ret void
}
)IR";
        if (outline)
        {
            m_out += R"IR(
define internal void @ee_store_quadword_outlined(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i64 %lo, i64 %hi, i64 %base, i64 %sp, i64 %fp, i64 %ra) noinline {
entry:
  call void @ee_store_quadword(ptr %rt, i32 %pc, i32 %op, i32 %effective, i32 %affected, i64 %lo, i64 %hi, i64 %base, i64 %sp, i64 %fp, i64 %ra)
  ret void
}
)IR";
        }
    }
}
} // namespace llvm
