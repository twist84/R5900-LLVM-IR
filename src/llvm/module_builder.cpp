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

std::string module_builder::block_label(uint32_t pc)
{
    // Bare label name. Definitions: "bb_0x..:"; references: "label %bb_0x.."
    char buf[32];
    std::snprintf(buf, sizeof(buf), "bb_0x%x", pc);
    return buf;
}

// ---- Block reads/writes (computed from actual instructions) ----

static std::set<uint8_t> block_written(const std::vector<ee::s_ee_instruction>& block)
{
    std::set<uint8_t> w;
    using ee::e_ee_opcode;
    for (const auto& ins : block)
    {
        if (ins.valid != ee::e_ee_valid::VALID) continue;
        switch (ins.opcode)
        {
        case e_ee_opcode::OP_JAL:
            w.insert(31);
            break;
        case e_ee_opcode::OP_REGIMM:
            // BLTZAL/BGEZAL and their likely forms always write $ra = PC+8.
            if (ins.rt >= 0x10 && ins.rt <= 0x13)
                w.insert(31);
            break;
        case e_ee_opcode::OP_ADDI:
        case e_ee_opcode::OP_ADDIU:
        case e_ee_opcode::OP_DADDI:
        case e_ee_opcode::OP_DADDIU:
        case e_ee_opcode::OP_ANDI:
        case ee::e_ee_opcode::OP_ORI:
        case ee::e_ee_opcode::OP_XORI:
        case ee::e_ee_opcode::OP_LUI:
        case ee::e_ee_opcode::OP_SLTI:
        case ee::e_ee_opcode::OP_SLTIU:
        case ee::e_ee_opcode::OP_LB:
        case ee::e_ee_opcode::OP_LH:
        case ee::e_ee_opcode::OP_LBU:
        case ee::e_ee_opcode::OP_LHU:
        case ee::e_ee_opcode::OP_LW:
        case ee::e_ee_opcode::OP_LWU:
        case ee::e_ee_opcode::OP_LD:
        case ee::e_ee_opcode::OP_LQ:
        case ee::e_ee_opcode::OP_LWL:
        case ee::e_ee_opcode::OP_LWR:
        case ee::e_ee_opcode::OP_LDL:
        case ee::e_ee_opcode::OP_LDR:
            if (ins.rt != 0) w.insert(ins.rt);
            break;
        case e_ee_opcode::OP_SPECIAL:
            switch (static_cast<e_ee_opcode>(ins.funct))
            {
            case e_ee_opcode::FUNCT_MFHI:
            case e_ee_opcode::FUNCT_MFLO:
            case e_ee_opcode::FUNCT_MFSA:
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_JALR:
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_ADD:
            case e_ee_opcode::FUNCT_ADDU:
            case e_ee_opcode::FUNCT_SUB:
            case e_ee_opcode::FUNCT_SUBU:
            case e_ee_opcode::FUNCT_DADD:
            case e_ee_opcode::FUNCT_DADDU:
            case e_ee_opcode::FUNCT_DSUB:
            case e_ee_opcode::FUNCT_DSUBU:
            case e_ee_opcode::FUNCT_DSLL:
            case e_ee_opcode::FUNCT_DSRL:
            case e_ee_opcode::FUNCT_DSRA:
            case e_ee_opcode::FUNCT_DSLL32:
            case e_ee_opcode::FUNCT_DSRL32:
            case e_ee_opcode::FUNCT_DSRA32:
            case e_ee_opcode::FUNCT_DSLLV:
            case e_ee_opcode::FUNCT_DSRLV:
            case e_ee_opcode::FUNCT_DSRAV:
            case e_ee_opcode::FUNCT_SRAV:
            case e_ee_opcode::FUNCT_MOVZ:
            case e_ee_opcode::FUNCT_MOVN:
            case e_ee_opcode::FUNCT_AND:
            case e_ee_opcode::FUNCT_OR:
            case e_ee_opcode::FUNCT_XOR:
            case e_ee_opcode::FUNCT_NOR:
            case e_ee_opcode::FUNCT_SLT:
            case e_ee_opcode::FUNCT_SLTU:
            case e_ee_opcode::FUNCT_SLL:
            case e_ee_opcode::FUNCT_SRL:
            case e_ee_opcode::FUNCT_SRA:
            case e_ee_opcode::FUNCT_ROTR:
            case e_ee_opcode::FUNCT_ROTRV:
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            default:
                break;
            }
            break;
        case e_ee_opcode::OP_COP0:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP0_MFC0) && ins.rt != 0) w.insert(ins.rt);
            break;
        case e_ee_opcode::OP_COP1:
            if ((ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_MFC1) ||
                 ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_CFC1)) &&
                ins.rt != 0)
            {
                w.insert(ins.rt);
            }
            break;
        case e_ee_opcode::OP_COP2:
            if ((ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_QMFC2) ||
                 ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_CFC2)) &&
                ins.rt != 0)
            {
                w.insert(ins.rt);
            }
            break;
        case e_ee_opcode::OP_MMI:
            switch (ins.funct)
            {
            case 0x10: // MFHI1: rd = HI1
            case 0x12: // MFLO1: rd = LO1
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            case 0x11: // MTHI1: HI1 = rs
            case 0x13: // MTLO1: LO1 = rs
            case 0x31: // PMTHL: updates HI/LO, never rd
            case 0x1a: // DIV1: writes HI1/LO1, not rd
            case 0x1b: // DIVU1: writes HI1/LO1, not rd
                break;
            default: // packed MMI operations usually write rd
                // Divides and MMI3 full-bank transfers have no rd write.
                if ((ins.funct == 0x09 || ins.funct == 0x29) &&
                    (ins.sa == 0x0d ||
                     (ins.funct == 0x29 &&
                      (ins.sa == 0x08 || ins.sa == 0x09))))
                {
                    break;
                }
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            }
            break;
        default:
            break;
        }
    }
    return w;
}

static std::set<uint8_t> block_read_before_write(const std::vector<ee::s_ee_instruction>& block)
{
    std::set<uint8_t> result;
    std::set<uint8_t> written_so_far;
    auto consider_read = [&](uint8_t r) {
        if (r != 0 && written_so_far.count(r) == 0) result.insert(r);
    };
    using ee::e_ee_opcode;
    for (const auto& ins : block)
    {
        if (ins.valid != ee::e_ee_valid::VALID) continue;
        switch (ins.opcode)
        {
        case e_ee_opcode::OP_JAL:
            written_so_far.insert(31);
            break;
        case e_ee_opcode::OP_ADDIU:
        case e_ee_opcode::OP_DADDIU:
        case e_ee_opcode::OP_ANDI:
        case e_ee_opcode::OP_ORI:
        case e_ee_opcode::OP_XORI:
        case e_ee_opcode::OP_LUI:
        case e_ee_opcode::OP_SLTI:
        case e_ee_opcode::OP_SLTIU:
        case e_ee_opcode::OP_LB:
        case e_ee_opcode::OP_LH:
        case e_ee_opcode::OP_LBU:
        case e_ee_opcode::OP_LHU:
        case e_ee_opcode::OP_LW:
        case e_ee_opcode::OP_LWU:
        case e_ee_opcode::OP_LD:
        case e_ee_opcode::OP_LQ:
        case e_ee_opcode::OP_LWL:
        case e_ee_opcode::OP_LWR:
        case e_ee_opcode::OP_LDL:
        case e_ee_opcode::OP_LDR:
            consider_read(ins.rs);
            if (ins.rt != 0)
            {
                // A partial load must merge with the current destination.
                if (ins.opcode == e_ee_opcode::OP_LWL ||
                    ins.opcode == e_ee_opcode::OP_LWR ||
                    ins.opcode == e_ee_opcode::OP_LDL ||
                    ins.opcode == e_ee_opcode::OP_LDR)
                {
                    consider_read(ins.rt);
                }
                written_so_far.insert(ins.rt);
            }
            break;
        case e_ee_opcode::OP_SW:
        case e_ee_opcode::OP_SB:
        case e_ee_opcode::OP_SH:
        case e_ee_opcode::OP_SD:
        case e_ee_opcode::OP_SQ:
        case e_ee_opcode::OP_SWL:
        case e_ee_opcode::OP_SDL:
        case e_ee_opcode::OP_SWR:
        case e_ee_opcode::OP_SDR:
            consider_read(ins.rs);
            consider_read(ins.rt);
            break;
        case e_ee_opcode::OP_LWC1:
        case e_ee_opcode::OP_SWC1:
        case e_ee_opcode::OP_LQC2:
        case e_ee_opcode::OP_SQC2:
            // These transfers read a GPR address base but have no GPR result.
            consider_read(ins.rs);
            break;
        case e_ee_opcode::OP_SPECIAL:
            switch (static_cast<e_ee_opcode>(ins.funct))
            {
            case e_ee_opcode::FUNCT_MFHI:
            case e_ee_opcode::FUNCT_MFLO:
                break;
            case e_ee_opcode::FUNCT_MFSA:
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_MTSA:
                consider_read(ins.rs);
                break;
            case e_ee_opcode::FUNCT_MTHI:
            case e_ee_opcode::FUNCT_MTLO:
            case e_ee_opcode::FUNCT_MULT:
            case e_ee_opcode::FUNCT_MULTU:
            case e_ee_opcode::FUNCT_DIV:
            case e_ee_opcode::FUNCT_DIVU:
                consider_read(ins.rs);
                consider_read(ins.rt);
                break;
            case e_ee_opcode::FUNCT_JR:
                consider_read(ins.rs);
                break;
            case e_ee_opcode::FUNCT_JALR:
                consider_read(ins.rs);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_DSLLV:
            case e_ee_opcode::FUNCT_DSRLV:
            case e_ee_opcode::FUNCT_DSRAV:
                consider_read(ins.rs);
                [[fallthrough]];
            case e_ee_opcode::FUNCT_DSLL:
            case e_ee_opcode::FUNCT_DSRL:
            case e_ee_opcode::FUNCT_DSRA:
            case e_ee_opcode::FUNCT_DSLL32:
            case e_ee_opcode::FUNCT_DSRL32:
            case e_ee_opcode::FUNCT_DSRA32:
                // Doubleword shifts read rt and preserve the upper half of rd.
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_SRAV:
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0)
                {
                    written_so_far.insert(ins.rd);
                }
                break;
            case e_ee_opcode::FUNCT_MOVZ:
            case e_ee_opcode::FUNCT_MOVN:
                // Conditional register moves preserve rd when their predicate
                // is false, so the old destination is an architectural input.
                consider_read(ins.rs);
                consider_read(ins.rt);
                consider_read(ins.rd);
                if (ins.rd != 0)
                {
                    written_so_far.insert(ins.rd);
                }
                break;
            case e_ee_opcode::FUNCT_DADD:
            case e_ee_opcode::FUNCT_DADDU:
            case e_ee_opcode::FUNCT_DSUB:
            case e_ee_opcode::FUNCT_DSUBU:
                // Scalar doubleword results preserve the upper 64 bits of rd.
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_ADD:
            case e_ee_opcode::FUNCT_ADDU:
            case e_ee_opcode::FUNCT_SUB:
            case e_ee_opcode::FUNCT_SUBU:
            case e_ee_opcode::FUNCT_AND:
            case e_ee_opcode::FUNCT_OR:
            case e_ee_opcode::FUNCT_XOR:
            case e_ee_opcode::FUNCT_NOR:
            case e_ee_opcode::FUNCT_SLT:
            case e_ee_opcode::FUNCT_SLTU:
            case e_ee_opcode::FUNCT_SLL:
            case e_ee_opcode::FUNCT_SRL:
            case e_ee_opcode::FUNCT_SRA:
            case e_ee_opcode::FUNCT_ROTR:
            case e_ee_opcode::FUNCT_ROTRV:
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            default:
                break;
            }
            break;
        case e_ee_opcode::OP_BEQ:
        case e_ee_opcode::OP_BNE:
        case e_ee_opcode::OP_BEQL:
        case e_ee_opcode::OP_BNEL:
            consider_read(ins.rs);
            consider_read(ins.rt);
            break;
        case e_ee_opcode::OP_BLEZ:
        case e_ee_opcode::OP_BGTZ:
        case e_ee_opcode::OP_BLEZL:
        case e_ee_opcode::OP_BGTZL:
            consider_read(ins.rs);
            break;
        case e_ee_opcode::OP_REGIMM:
            consider_read(ins.rs);
            // The link is architecturally written before the delay slot, so
            // later reads of $ra in this same block must see the new value.
            if (ins.rt >= 0x10 && ins.rt <= 0x13)
                written_so_far.insert(31);
            break;
        case e_ee_opcode::OP_ADDI:
        case e_ee_opcode::OP_DADDI:
            consider_read(ins.rs);
            if (ins.rt != 0) written_so_far.insert(ins.rt);
            break;
        case e_ee_opcode::OP_COP0:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP0_MTC0)) consider_read(ins.rt);
            break;
        case e_ee_opcode::OP_COP1:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_MTC1) ||
                ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_CTC1))
            {
                consider_read(ins.rt);
            }
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_LWC1)) {
                consider_read(ins.rs);
                if (ins.rt != 0) written_so_far.insert(ins.rt);
            }
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_SWC1)) {
                consider_read(ins.rs);
                consider_read(ins.rt);
            }
            break;
        case e_ee_opcode::OP_COP2:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_QMTC2) ||
                ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_CTC2))
            {
                consider_read(ins.rt);
            }
            break;
        case e_ee_opcode::OP_MMI:
            switch (ins.funct)
            {
            case 0x04: // PLZCW updates only rd's low doubleword.
                consider_read(ins.rs);
                consider_read(ins.rd); // preserve previous upper 64 bits
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case 0x10: // MFHI1: rd = HI1
            case 0x12: // MFLO1: rd = LO1
            case 0x30: // PMFHL: writes all 128 bits of rd
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case 0x31: // PMTHL: only reads rs; no GPR destination
                consider_read(ins.rs);
                break;
            case 0x11: // MTHI1: HI1 = rs
            case 0x13: // MTLO1: LO1 = rs
            case 0x1a: // DIV1
            case 0x1b: // DIVU1
                consider_read(ins.rs);
                consider_read(ins.rt);
                break;
            case 0x09: // MMI2: PMFHI / PMFLO / PMULTW / PDIVW
            case 0x29: // MMI3: PMTHI / PMTLO / PMULTUW / PDIVUW
                if (ins.sa == 0x08 || ins.sa == 0x09)
                {
                    if (ins.funct == 0x29)
                    {
                        consider_read(ins.rs);
                    }
                    else if (ins.rd != 0)
                    {
                        written_so_far.insert(ins.rd);
                    }
                    break;
                }
                if (ins.sa == 0x0d) // PDIV* never writes rd
                {
                    consider_read(ins.rs);
                    consider_read(ins.rt);
                    break;
                }
                [[fallthrough]];
            default: // packed MMI operations read rs/rt and write rd
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            }
            break;
        default:
            break;
        }
    }
    return result;
}

// Only audited, nontrapping scalar GPR lowerings. Exclude V0 writes
// because their separate trace helper can call out. No memory, COP,
// control transfer, delay slot, HI/LO or exception is batched.
static bool can_count_alu_run(const ee::s_ee_instruction& ins)
{
    using ee::e_ee_opcode;
    if (ins.valid != ee::e_ee_valid::VALID ||
        ins.flow != ee::e_ee_flow::FLOW_NONE || ins.has_delay_slot)
    {
        return false;
    }
    switch (ins.opcode)
    {
    case e_ee_opcode::OP_ADDIU: case e_ee_opcode::OP_DADDIU:
    case e_ee_opcode::OP_ANDI: case e_ee_opcode::OP_ORI:
    case e_ee_opcode::OP_XORI: case e_ee_opcode::OP_LUI:
    case e_ee_opcode::OP_SLTI: case e_ee_opcode::OP_SLTIU:
        return ins.rt != 2u;
    case e_ee_opcode::OP_SPECIAL:
        if (ins.rd == 2u)
        {
            return false;
        }
        switch (ins.funct)
        {
        case 0x00u: case 0x02u: case 0x03u:
        case 0x04u: case 0x06u: case 0x07u:
        case 0x21u: case 0x23u: case 0x24u: case 0x25u:
        case 0x26u: case 0x27u: case 0x2au: case 0x2bu:
        case 0x2du: case 0x2fu: case 0x38u: case 0x3au:
        case 0x3bu: case 0x3cu: case 0x3eu: case 0x3fu:
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

void module_builder::emit_counted_alu_run(
    const std::vector<ee::s_ee_instruction>& block, size_t first, size_t end)
{
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string fast = "alu_count_fast_" + suffix;
    const std::string slow = "alu_count_observed_" + suffix;
    const std::string merge = "alu_count_merge_" + suffix;
    const std::string counted = newtemp();
    m_out += "  " + counted + " = call i1 @ee_try_count_alu_run(ptr %rt, i64 " +
             std::to_string(end - first);
    if (m_pcsx2_shadow)
    {
        uint64_t total_weight = 0u;
        for (size_t i = first; i < end; ++i)
        {
            const uint64_t weight = ee::pcsx2_opcode_weight(block[i]);
            if (weight == 0u || total_weight > UINT64_MAX - weight)
            {
                total_weight = 0u;
                break;
            }
            total_weight += weight;
        }
        m_out += ", ptr %cpu, i64 " + std::to_string(total_weight);
    }
    m_out += ")\n";
    m_out += "  br i1 " + counted + ", label %" + fast + ", label %" + slow + "\n";

    const auto incoming_lo = m_cur_lo;
    const auto incoming_hi = m_cur_hi;
    const auto incoming_dirty_lo = m_dirty_lo;
    const auto incoming_dirty_hi = m_dirty_hi;

    m_out += fast + ":\n";
    for (size_t index = first; index < end; ++index)
    {
        emit_insn(block[index], false, 0u, false, false);
    }
    const auto fast_lo = m_cur_lo;
    const auto fast_hi = m_cur_hi;
    const auto fast_dirty_lo = m_dirty_lo;
    const auto fast_dirty_hi = m_dirty_hi;
    m_out += "  br label %" + merge + "\n";

    m_cur_lo = incoming_lo;
    m_cur_hi = incoming_hi;
    m_mmi_vectors.clear();
    m_dirty_lo = incoming_dirty_lo;
    m_dirty_hi = incoming_dirty_hi;
    m_out += slow + ":\n";
    for (size_t index = first; index < end; ++index)
    {
        emit_insn(block[index], false, 0u);
    }
    m_out += "  br label %" + merge + "\n";
    m_out += merge + ":\n";

    // The two copies have identical tracking shape. Only changed SSA
    // values need PHIs; incoming values already dominate both copies.
    assert(m_dirty_lo == fast_dirty_lo && m_dirty_hi == fast_dirty_hi);
    const auto merge_values = [&](auto& values, const auto& fast_values)
    {
        assert(values.size() == fast_values.size());
        for (auto& item : values)
        {
            const std::string& fast_value = fast_values.at(item.first);
            if (item.second != fast_value)
            {
                const std::string joined = newtemp();
                m_out += "  " + joined + " = phi i64 [ " + fast_value +
                    ", %" + fast + " ], [ " + item.second + ", %" + slow + " ]\n";
                record_bits(joined, ee::scalar_constant::common_bits(
                    value_bits(fast_value), value_bits(item.second)));
                item.second = joined;
            }
        }
    };
    merge_values(m_cur_lo, fast_lo);
    merge_values(m_cur_hi, fast_hi);
}

void module_builder::emit_block(const std::vector<ee::s_ee_instruction>& block,
                                bool /*is_last*/, uint32_t /*entry_pc*/,
                                const std::set<uint8_t>& /*live_in*/,
                                const std::set<uint8_t>& live_out,
                                uint32_t fallthrough_pc,
                                bool is_terminator,
                                bool guarded_loop_header,
                                const std::map<uint32_t, ee::s_ee_instruction>* insn_map)
{
    using ee::e_ee_opcode;
    if (block.empty()) return;
    m_out += block_label(block[0].pc);
    m_out += ":\n";

    if (guarded_loop_header)
    {
        // The host may bind a slice to the next scheduled guest event.
        // Check cumulative compatibility slots at loop headers instead of
        // adding a callback to every translated instruction.
        const uint32_t pc = block[0].pc;
        const std::string event_suffix = std::to_string(pc);
        const std::string suffix = std::to_string(pc);
        const std::string continue_label = "loop_continue_" + suffix;
        const std::string is_null = newtemp();
        const std::string event_check = "event_budget_check_" + event_suffix;
        const std::string event_yield = "event_budget_yield_" + event_suffix;
        const std::string event_continue = "event_budget_continue_" + event_suffix;
        // Both the event deadline and legacy loop safepoint require a live
        // runtime. Share this null guard so hot guest loop headers pay for it
        // once instead of once per independent guard.
        m_out += "  " + is_null + " = icmp eq ptr %rt, null\n";
        m_out += "  br i1 " + is_null + ", label %" + continue_label +
                 ", label %" + event_check + "\n";
        m_out += event_check + ":\n";
        const std::string event_slot_ptr = newtemp();
        const std::string event_slot = newtemp();
        const std::string event_deadline_ptr = newtemp();
        const std::string event_deadline = newtemp();
        const std::string event_due = newtemp();
        m_out += "  " + event_slot_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime,
                     m_reference_instruction_slots)) + "\n";
        m_out += "  " + event_slot + " = load i64, ptr " + event_slot_ptr + "\n";
        m_out += "  " + event_deadline_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime,
                     m_event_budget_slot_deadline)) + "\n";
        m_out += "  " + event_deadline + " = load i64, ptr " +
                 event_deadline_ptr + "\n";
        m_out += "  " + event_due + " = icmp uge i64 " + event_slot + ", " +
                 event_deadline + "\n";
        m_out += "  br i1 " + event_due + ", label %" + event_yield +
                 ", label %" + event_continue + "\n";
        m_out += event_yield + ":\n";
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " +
                 state_field(6) + "\n";
        m_out += "  store i32 8, ptr " + state_field(7) + "\n";
        m_out += "  ret i32 8\n";
        m_out += event_continue + ":\n";

        // This guard executes before the first instruction in an
        // intra-function loop header. It is *not* an EE exception: the
        // host receives the exact resume PC and a distinct reason.
        // Null runtime and a zero limit keep older JIT clients working.
        // Incoming predecessors must flush their architectural GPR
        // changes; emit_function_cfg seeds all GPRs live at this header.
        const std::string enabled_label = "loop_enabled_" + suffix;
        const std::string tick_label = "loop_tick_" + suffix;
        const std::string decrement_label = "loop_decrement_" + suffix;
        const std::string exhausted_label = "loop_exhausted_" + suffix;
        m_out += "  br label %" + enabled_label + "\n";
        m_out += enabled_label + ":\n";
        const std::string limit_ptr = newtemp();
        const std::string limit = newtemp();
        const std::string disabled = newtemp();
        m_out += "  " + limit_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_loop_safepoint_limit)) +
                 "\n";
        m_out += "  " + limit + " = load i32, ptr " + limit_ptr + "\n";
        m_out += "  " + disabled + " = icmp eq i32 " + limit + ", 0\n";
        m_out += "  br i1 " + disabled + ", label %" + continue_label +
                 ", label %" + tick_label + "\n";
        m_out += tick_label + ":\n";
        const std::string remaining_ptr = newtemp();
        const std::string remaining = newtemp();
        const std::string empty = newtemp();
        m_out += "  " + remaining_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_loop_safepoint_remaining)) +
                 "\n";
        m_out += "  " + remaining + " = load i32, ptr " + remaining_ptr + "\n";
        m_out += "  " + empty + " = icmp eq i32 " + remaining + ", 0\n";
        const std::string probe_check_label = "loop_probe_check_" + suffix;
        m_out += "  br i1 " + empty + ", label %" + exhausted_label +
                 ", label %" + probe_check_label + "\n";

        // Host idle-loop probe: an armed header records the budget at its
        // first visit and yields at its next visit, after exactly one real
        // iteration. Unarmed (all-zero) probes fall through unchanged.
        const std::string probe_label = "loop_probe_" + suffix;
        const std::string probe_first_label = "loop_probe_first_" + suffix;
        const std::string probe_again_label = "loop_probe_again_" + suffix;
        const std::string probe_yield_label = "loop_probe_yield_" + suffix;
        m_out += probe_check_label + ":\n";
        std::string armed;
        for (uint32_t slot = 0u; slot < 4u; ++slot)
        {
            const std::string slot_ptr = newtemp();
            const std::string slot_pc = newtemp();
            const std::string slot_hit = newtemp();
            m_out += "  " + slot_ptr + " = getelementptr i8, ptr %rt, i64 " +
                     std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_pcs) +
                                    4u * slot) + "\n";
            m_out += "  " + slot_pc + " = load i32, ptr " + slot_ptr + "\n";
            m_out += "  " + slot_hit + " = icmp eq i32 " + slot_pc + ", " +
                     std::to_string(pc) + "\n";
            if (armed.empty())
            {
                armed = slot_hit;
            }
            else
            {
                const std::string combined = newtemp();
                m_out += "  " + combined + " = or i1 " + armed + ", " +
                         slot_hit + "\n";
                armed = combined;
            }
        }
        m_out += "  br i1 " + armed + ", label %" + probe_label +
                 ", label %" + decrement_label + "\n";
        m_out += probe_label + ":\n";
        const std::string state_ptr = newtemp();
        const std::string state = newtemp();
        const std::string first_visit = newtemp();
        m_out += "  " + state_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_state)) +
                 "\n";
        m_out += "  " + state + " = load i32, ptr " + state_ptr + "\n";
        m_out += "  " + first_visit + " = icmp eq i32 " + state + ", 0\n";
        m_out += "  br i1 " + first_visit + ", label %" + probe_first_label +
                 ", label %" + probe_again_label + "\n";
        m_out += probe_first_label + ":\n";
        const std::string hit_ptr = newtemp();
        const std::string budget_ptr = newtemp();
        m_out += "  store i32 1, ptr " + state_ptr + "\n";
        m_out += "  " + hit_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_hit_pc)) +
                 "\n";
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + hit_ptr + "\n";
        m_out += "  " + budget_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_remaining)) +
                 "\n";
        m_out += "  store i32 " + remaining + ", ptr " + budget_ptr + "\n";
        m_out += "  br label %" + decrement_label + "\n";
        m_out += probe_again_label + ":\n";
        const std::string hit_again_ptr = newtemp();
        const std::string hit_pc = newtemp();
        const std::string one_state = newtemp();
        const std::string same_pc = newtemp();
        const std::string yield_now = newtemp();
        m_out += "  " + hit_again_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_idle_probe_hit_pc)) +
                 "\n";
        m_out += "  " + hit_pc + " = load i32, ptr " + hit_again_ptr + "\n";
        m_out += "  " + one_state + " = icmp eq i32 " + state + ", 1\n";
        m_out += "  " + same_pc + " = icmp eq i32 " + hit_pc + ", " +
                 std::to_string(pc) + "\n";
        m_out += "  " + yield_now + " = and i1 " + one_state + ", " + same_pc + "\n";
        m_out += "  br i1 " + yield_now + ", label %" + probe_yield_label +
                 ", label %" + decrement_label + "\n";
        m_out += probe_yield_label + ":\n";
        const std::string probe_pc_ptr = state_field(6);
        const std::string probe_reason_ptr = state_field(7);
        m_out += "  store i32 2, ptr " + state_ptr + "\n";
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + probe_pc_ptr + "\n";
        m_out += "  store i32 6, ptr " + probe_reason_ptr + "\n";
        m_out += "  ret i32 6\n";

        m_out += decrement_label + ":\n";
        const std::string decremented = newtemp();
        m_out += "  " + decremented + " = sub i32 " + remaining + ", 1\n";
        m_out += "  store i32 " + decremented + ", ptr " + remaining_ptr + "\n";
        m_out += "  br label %" + continue_label + "\n";
        m_out += exhausted_label + ":\n";
        const std::string pc_ptr = state_field(6);
        const std::string reason_ptr = state_field(7);
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
        // Two distinct host-only outcomes use the *same* exact resume PC
        // after all predecessor delay-slot writes have committed. Default
        // mode preserves the prior terminal LOOP_BUDGET diagnostic.
        const std::string yield_flag_ptr = newtemp();
        const std::string yield_flag = newtemp();
        const std::string yield_enabled = newtemp();
        const std::string safepoint_exit = newtemp();
        m_out += "  " + yield_flag_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime,
                                         m_loop_safepoint_yield_enabled)) + "\n";
        m_out += "  " + yield_flag + " = load i32, ptr " + yield_flag_ptr + "\n";
        m_out += "  " + yield_enabled + " = icmp ne i32 " + yield_flag + ", 0\n";
        m_out += "  " + safepoint_exit + " = select i1 " + yield_enabled +
                 ", i32 6, i32 5\n";
        m_out += "  store i32 " + safepoint_exit + ", ptr " + reason_ptr + "\n";
        m_out += "  ret i32 " + safepoint_exit + "\n";
        m_out += continue_label + ":\n";
    }

    // Live-in is a backwards dataflow requirement for predecessor
    // publication, not a list of operands consumed in this block.
    // Load on the first actual SSA use; preserve dirty-state flushes
    // and helper invalidation. Unused incoming GPRs stay in backing
    // storage, even when a dispatcher exit makes all of them live.
    reset_tracking();

    // Analyzer layout for control-flow blocks:
    //   [ ... straight-line ..., control-flow insn, delay-slot insn ]
    size_t n = block.size();
    int ctrl_idx = -1;
    int delay_idx = -1;
    if (n >= 2 && block[n - 2].has_delay_slot) {
        ctrl_idx = static_cast<int>(n - 2);
        delay_idx = static_cast<int>(n - 1);
    } else if (n >= 1 && (block[n - 1].has_delay_slot ||
                          block[n - 1].flow != ee::e_ee_flow::FLOW_NONE)) {
        // ERET and exception instructions terminate without a delay slot.
        ctrl_idx = static_cast<int>(n - 1);
    }

    for (size_t i = 0; i < n;)
    {
        if (static_cast<int>(i) == ctrl_idx || static_cast<int>(i) == delay_idx)
        {
            ++i;
            continue;
        }
        size_t end = i;
        // Bound cloned regions for code size. Short runs keep the
        // original lowering to avoid paying for a new guard.
        const bool wider_accounting = (m_execution_pilots & 4u) != 0u;
        while (end < n && end - i < (wider_accounting ? 32u : 16u) &&
               static_cast<int>(end) != ctrl_idx &&
               static_cast<int>(end) != delay_idx &&
               can_count_alu_run(block[end]))
        {
            ++end;
        }
        if (end - i >= (wider_accounting ? 2u : 3u))
        {
            emit_counted_alu_run(block, i, end);
            i = end;
        }
        else
        {
            emit_insn(block[i++], false, 0u);
        }
    }

    auto make_cond = [&](const ee::s_ee_instruction& ctrl) -> std::string {
        using ee::e_ee_opcode;
        std::string cmp = newtemp();
        if (ctrl.opcode == e_ee_opcode::OP_BEQ ||
            ctrl.opcode == e_ee_opcode::OP_BEQL) {
            m_out += "  " + cmp + " = icmp eq i64 " + src_lo(ctrl.rs) + ", "
                   + src_lo(ctrl.rt) + "\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_BNE ||
                   ctrl.opcode == e_ee_opcode::OP_BNEL) {
            m_out += "  " + cmp + " = icmp ne i64 " + src_lo(ctrl.rs) + ", "
                   + src_lo(ctrl.rt) + "\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_BLEZ ||
                   ctrl.opcode == e_ee_opcode::OP_BLEZL) {
            m_out += "  " + cmp + " = icmp sle i64 " + src_lo(ctrl.rs) + ", 0\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_BGTZ ||
                   ctrl.opcode == e_ee_opcode::OP_BGTZL) {
            m_out += "  " + cmp + " = icmp sgt i64 " + src_lo(ctrl.rs) + ", 0\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_REGIMM) {
            auto rt = static_cast<e_ee_opcode>(ctrl.rt);
            const bool is_gez =
                (rt == e_ee_opcode::REGIMM_BGEZ ||
                 rt == e_ee_opcode::REGIMM_BGEZL ||
                 rt == e_ee_opcode::REGIMM_BGEZAL ||
                 rt == e_ee_opcode::REGIMM_BGEZALL);
            if (is_gez)
                m_out += "  " + cmp + " = icmp sge i64 " + src_lo(ctrl.rs) + ", 0\n";
            else
                m_out += "  " + cmp + " = icmp slt i64 " + src_lo(ctrl.rs) + ", 0\n";
        } else if (ctrl.opcode == e_ee_opcode::OP_COP1 && ctrl.rs == 0x08) {
            // BC1F/T and BC1FL/TL read FCC0 from FCSR. Evaluate the condition
            // before the delay slot; the slot is allowed to overwrite FCSR.
            std::string fcsr_ptr_temp = newtemp();
            std::string fcsr = newtemp();
            std::string fcc = newtemp();
            m_out += "  " + fcsr_ptr_temp + " = " + fcsr_ptr() + "\n";
            m_out += "  " + fcsr + " = load i32, ptr " + fcsr_ptr_temp + "\n";
            m_out += "  " + fcc + " = and i32 " + fcsr + ", 8388608\n";
            m_out += "  " + cmp + " = icmp " + std::string((ctrl.rt & 1) ? "ne" : "eq") +
                     " i32 " + fcc + ", 0\n";
        } else if ((ctrl.opcode == e_ee_opcode::OP_COP2 &&
                    ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP2_BC2)) ||
                   (ctrl.opcode == e_ee_opcode::OP_COP0 &&
                    ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP0_BC0))) {
            // BC2 reads VPU_STAT bit 8; BC0 reads DMAC CIS/CPC. Sample the
            // live condition before the delay slot and fail closed if absent.
            const bool cop0 = ctrl.opcode == e_ee_opcode::OP_COP0;
            const std::string condition = newtemp();
            const std::string unavailable = newtemp();
            const std::string suffix = std::to_string(m_temp_counter++);
            const std::string fail_label = "cop_branch_fail_" + suffix;
            const std::string ready_label = "cop_branch_ready_" + suffix;
            m_out += "  " + condition + " = call i32 @" +
                     (cop0 ? "ee_cop0_get_branch_condition" : "ee_vu0_get_branch_condition") +
                     "(ptr %rt)\n";
            m_out += "  " + unavailable + " = icmp eq i32 " + condition + ", 2\n";
            m_out += "  br i1 " + unavailable + ", label %" + fail_label +
                     ", label %" + ready_label + "\n";
            m_out += fail_label + ":\n";
            const std::string pc_ptr = state_field(6);
            const std::string exit_ptr = state_field(7);
            m_out += "  store i32 " + std::to_string(ctrl.pc) + ", ptr " + pc_ptr + "\n";
            m_out += "  store i32 4, ptr " + exit_ptr + "\n";
            m_out += "  ret i32 4\n";
            m_out += ready_label + ":\n";
            m_out += "  " + cmp + " = icmp " +
                     std::string((ctrl.rt & 1) ? "ne" : "eq") +
                     " i32 " + condition + ", 0\n";
        } else {
            // Unconditional or unsupported — treat as always-taken.
            m_out += "  " + cmp + " = add i1 1, 0\n";
        }
        return cmp;
    };

    if (ctrl_idx >= 0) {
        const auto& ctrl = block[ctrl_idx];
        uint32_t ft = fallthrough_pc ? fallthrough_pc : (ctrl.pc + 8);
        uint32_t target = ctrl.branch_target ? ctrl.branch_target : ctrl.jump_target;

        // Integer and branch-likely pairs use the preceding selected PC
        // as the second branch's slot. Ordinary BC1F/T chains have a
        // distinct observed sequential-slot behavior (see below).
        // These R5900 cases are not portable MIPS.
        const auto pair_branch = [](const ee::s_ee_instruction& ins)
        {
            if (ins.valid != ee::e_ee_valid::VALID ||
                !ins.has_delay_slot)
            {
                return false;
            }
            switch (ins.opcode)
            {
            case e_ee_opcode::OP_BEQ: case e_ee_opcode::OP_BEQL:
            case e_ee_opcode::OP_BNE: case e_ee_opcode::OP_BNEL:
            case e_ee_opcode::OP_BLEZ: case e_ee_opcode::OP_BLEZL:
            case e_ee_opcode::OP_BGTZ: case e_ee_opcode::OP_BGTZL:
                return true;
            case e_ee_opcode::OP_REGIMM:
                return ins.rt <= 3u || (ins.rt >= 0x10u && ins.rt <= 0x13u);
            case e_ee_opcode::OP_COP1:
                return ins.rs == 8u && ins.rt <= 3u;
            default:
                return false;
            }
        };
        if (delay_idx >= 0 && insn_map != nullptr &&
            pair_branch(ctrl) && pair_branch(block[delay_idx]))
        {
            const auto& inner = block[delay_idx];
            std::set<uint8_t> all;
            for (uint8_t reg = 1u; reg < 32u; ++reg)
            {
                all.insert(reg);
            }
            const auto count = [&](const ee::s_ee_instruction& ins)
            {
                emit_guest_instruction_count(ins);
            };
            const auto annul = [&](const ee::s_ee_instruction& ins)
            {
                m_out += "  call void @ee_count_reference_annulled_slot(ptr %rt, i32 " +
                    std::to_string(ins.pc) + ", i32 " +
                    std::to_string(ins.opcode_word) + ")\n";
            };
            const auto write_link = [&](const ee::s_ee_instruction& ins)
            {
                if (ins.opcode == e_ee_opcode::OP_REGIMM &&
                    ins.rt >= 0x10u && ins.rt <= 0x13u)
                {
                    const std::string link = newtemp();
                    m_out += "  " + link + " = add i64 " +
                        std::to_string(ins.pc + 8u) + ", 0\n";
                    set_gpr_lo64(31, link);
                }
            };
            // A relocated delay instruction that can fault needs an
            // explicit BD/EPC representation. Until that is implemented,
            // lower only nontrapping scalar ALU instructions there.
            const auto safe_slot = [](const ee::s_ee_instruction& ins)
            {
                if (ins.valid != ee::e_ee_valid::VALID ||
                    ins.flow != ee::e_ee_flow::FLOW_NONE)
                {
                    return false;
                }
                switch (ins.opcode)
                {
                case e_ee_opcode::OP_ADDIU: case e_ee_opcode::OP_DADDIU:
                case e_ee_opcode::OP_ANDI: case e_ee_opcode::OP_ORI:
                case e_ee_opcode::OP_XORI: case e_ee_opcode::OP_LUI:
                case e_ee_opcode::OP_SLTI: case e_ee_opcode::OP_SLTIU:
                    return true;
                case e_ee_opcode::OP_SPECIAL:
                    switch (ins.funct)
                    {
                    case 0x00u: case 0x02u: case 0x03u:
                    case 0x04u: case 0x06u: case 0x07u:
                    case 0x21u: case 0x23u: case 0x24u:
                    case 0x25u: case 0x26u: case 0x27u:
                    case 0x2au: case 0x2bu: case 0x2du: case 0x2fu:
                        return true;
                    default:
                        return false;
                    }
                default:
                    return false;
                }
            };
            const auto dispatch = [&](uint32_t pc, uint32_t reason)
            {
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 " + std::to_string(reason) + ", ptr " + exit_ptr + "\n";
                m_out += "  ret i32 " + std::to_string(reason) + "\n";
            };
            const std::string prefix = "nested_branch_" + std::to_string(m_temp_counter++);
            const auto ordinary_cop1_branch = [&](const ee::s_ee_instruction& ins)
            {
                return pair_branch(ins) && ins.opcode == e_ee_opcode::OP_COP1 &&
                    !ins.branch_likely;
            };
            if (ordinary_cop1_branch(ctrl) && ordinary_cop1_branch(inner))
            {
                // The original hardware probe distinguishes BC1T (four
                // consecutive taken branches select the last target) from
                // BC1TL (the second target). PCSX2's ordinary interpreter
                // recursively executes sequential slots for taken BC1F/T.
                // No branch in a contiguous ordinary COP1 chain changes
                // FCC0, so emit two paths for the sampled condition. Each
                // path counts only the branches it actually executes.
                const std::string condition = make_cond(ctrl);
                store_dirty_regs(all);
                const std::string taken_label = prefix + "_cop1_taken";
                const std::string not_taken_label = prefix + "_cop1_not_taken";
                m_out += "  br i1 " + condition + ", label %" +
                    taken_label + ", label %" + not_taken_label + "\n";

                const auto emit_cop1_chain = [&](bool fcc, const std::string& label)
                {
                    reset_tracking();
                    m_out += label + ":\n";
                    uint32_t pc = ctrl.pc;
                    uint32_t pending_target = 0u;
                    bool pending = false;
                    constexpr uint32_t k_max_chain_branches = 64u;
                    for (uint32_t n = 0u; n < k_max_chain_branches; ++n)
                    {
                        const auto it = insn_map->find(pc);
                        if (it == insn_map->end())
                        {
                            dispatch(pc, pending ? 4u : 3u);
                            return;
                        }
                        const auto& ins = it->second;
                        if (!ordinary_cop1_branch(ins))
                        {
                            if (!pending)
                            {
                                // No pending transfer: dispatch normally
                                // at the first instruction outside the
                                // chain (including another branch type).
                                dispatch(pc, 3u);
                                return;
                            }
                            if (!safe_slot(ins))
                            {
                                dispatch(pc, 4u);
                                return;
                            }
                            emit_insn(ins, false, 0u, true);
                            store_dirty_regs(all);
                            dispatch(pending_target, 3u);
                            return;
                        }
                        count(ins);
                        const bool taken = fcc == ((ins.rt & 1u) != 0u);
                        if (taken)
                        {
                            pending_target = ins.branch_target;
                            pending = true;
                        }
                        else if (pending)
                        {
                            // A not-taken ordinary branch in a taken
                            // branch's slot ends that recursive transfer.
                            dispatch(pending_target, 3u);
                            return;
                        }
                        pc += 4u;
                    }
                    // Refuse an excessively deep pending transfer rather
                    // than losing its delay state at a dispatcher boundary.
                    dispatch(pc, pending ? 4u : 3u);
                };

                const bool taken_fcc = (ctrl.rt & 1u) != 0u;
                emit_cop1_chain(taken_fcc, taken_label);
                emit_cop1_chain(!taken_fcc, not_taken_label);
                return;
            }

            count(ctrl);
            const std::string outer_cond = make_cond(ctrl);
            write_link(ctrl);
            store_dirty_regs(all);
            m_out += "  br i1 " + outer_cond + ", label %" + prefix +
                "_outer_taken, label %" + prefix + "_outer_not_taken\n";
            const auto emit_inner = [&](uint32_t slot_pc, const std::string& label)
            {
                reset_tracking();
                m_out += label + ":\n";
                const auto slot = insn_map->find(slot_pc);
                // The next instruction is not necessarily inner.pc+4.
                // Do not recursively execute a third transfer or invent
                // the exception PC of an unsupported relocated slot.
                if (slot == insn_map->end() ||
                    !safe_slot(slot->second))
                {
                    dispatch(inner.pc, 4u);
                    return;
                }
                count(inner);
                const std::string inner_cond = make_cond(inner);
                write_link(inner);
                if (inner.branch_likely)
                {
                    store_dirty_regs(all);
                    m_out += "  br i1 " + inner_cond + ", label %" + label +
                        "_inner_taken, label %" + label + "_inner_annulled\n";
                    m_out += label + "_inner_taken:\n";
                    reset_tracking();
                    emit_insn(slot->second, false, 0u, true);
                    store_dirty_regs(all);
                    m_out += "  br label %" + block_label(inner.branch_target) + "\n";
                    m_out += label + "_inner_annulled:\n";
                    reset_tracking();
                    annul(slot->second);
                    dispatch(slot_pc + 4u, 3u);
                }
                else
                {
                    emit_insn(slot->second, false, 0u, true);
                    store_dirty_regs(all);
                    m_out += "  br i1 " + inner_cond + ", label %" +
                        block_label(inner.branch_target) + ", label %" + label +
                        "_inner_not_taken\n";
                    m_out += label + "_inner_not_taken:\n";
                    dispatch(slot_pc + 4u, 3u);
                }
            };
            emit_inner(target, prefix + "_outer_taken");
            if (ctrl.branch_likely)
            {
                reset_tracking();
                m_out += prefix + "_outer_not_taken:\n";
                annul(inner);
                m_out += "  br label %" + block_label(ctrl.pc + 8u) + "\n";
            }
            else
            {
                emit_inner(ctrl.pc + 8u, prefix + "_outer_not_taken");
            }
            return;
        }

        // Do not let an unsupported branch reach make_cond()'s fallback
        // predicate (which is intentionally always true for unconditional
        // control transfers). In particular, BC2FL/BC2TL have an annulled
        // delay slot whose execution depends on a VU0 condition we do not
        // model. Exit at the branch itself instead of guessing an edge.
        if (ctrl.valid != ee::e_ee_valid::VALID) {
            // Unsupported ordinary transfers still execute their architectural
            // delay slot before exiting to the dispatcher. Branch-likely
            // transfers are different: their slot is annulled when not taken,
            // and without a supported predicate we cannot safely decide whether
            // to execute it. In that case, fail closed at the branch itself.
            if (!ctrl.branch_likely && delay_idx >= 0) {
                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);
            }
            emit_insn(ctrl, true, ft);
            // emit_insn() leaves a uniquely named continuation block for
            // callers that may still emit later instructions. A control
            // transfer is the end of this block, so terminate that unreachable
            // continuation explicitly before the next CFG label is emitted.
            m_out += "  unreachable\n";
        } else if (ctrl.branch_likely && delay_idx >= 0) {
            // ---------------------------------------------------------------
            // Branch-likely: delay slot executes ONLY when the branch is taken.
            // Split into taken (delay + target) and not-taken (skip delay, ft).
            // ---------------------------------------------------------------
            // The branch condition reads the PRE-delay-slot register values.
            emit_guest_instruction_count(ctrl);
            std::string cmp = make_cond(ctrl);

            // BLTZALL/BGEZALL write the link unconditionally, including when
            // the branch is not taken and the delay slot is annulled.
            const auto likely_rt = static_cast<e_ee_opcode>(ctrl.rt);
            const bool likely_has_link =
                ctrl.opcode == e_ee_opcode::OP_REGIMM &&
                (likely_rt == e_ee_opcode::REGIMM_BLTZALL ||
                 likely_rt == e_ee_opcode::REGIMM_BGEZALL);
            if (likely_has_link)
            {
                std::string link = newtemp();
                char link_pc[32];
                std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                set_gpr_lo64(31, link);
            }

            // Flush all pre-delay architectural state in the common block, so
            // both successors start from it. (Previously the not-taken path
            // "invalidated" the delay slot's destinations, which also dropped
            // earlier writes to those registers made in this same block.)
            store_dirty_regs(live_out);

            // On an audited nontrapping scalar slot, already-published
            // values remain clean until a new architectural write. Keep
            // the SSA cache (the slot can read these values); only remove
            // low halves actually stored by the common path. All dirty
            // upper halves were published regardless of low-half liveness.
            // Other slots retain the conservative synchronization path.
            if (can_count_alu_run(block[delay_idx]))
            {
                for (uint8_t reg : live_out)
                {
                    m_dirty_lo.erase(reg);
                }
                m_dirty_hi.clear();
            }

            // Labels must be unique per emitted block: the analyzer can emit
            // overlapping blocks that contain the same branch-likely pc.
            char taken_buf[64], nottaken_buf[64];
            std::snprintf(taken_buf, sizeof(taken_buf), "bl_taken_0x%x_0x%x", block[0].pc, ctrl.pc);
            std::snprintf(nottaken_buf, sizeof(nottaken_buf), "bl_nottaken_0x%x_0x%x", block[0].pc, ctrl.pc);

            m_out += "  br i1 " + cmp + ", label %" + taken_buf
                   + ", label %" + nottaken_buf + "\n";

            // --- taken path: execute delay slot, then go to the branch target ---
            m_out += taken_buf;
            m_out += ":\n";
            emit_insn(block[delay_idx], false, 0, true);
            store_dirty_regs(live_out);
            m_out += "  br label %" + block_label(target ? target : 0) + "\n";

            // --- not-taken path: delay slot annulled, state already flushed ---
            m_out += nottaken_buf;
            m_out += ":\n";
            m_out += "  call void @ee_count_reference_annulled_slot(ptr %rt, i32 " +
                         std::to_string(block[delay_idx].pc) + ", i32 " +
                         std::to_string(block[delay_idx].opcode_word) + ")\n";
            m_out += "  br label %" + block_label(ft) + "\n";
        } else if (delay_idx >= 0) {
            // Ordinary conditional branches sample their condition before the
            // delay slot, although the slot itself always executes. Keep the
            // predicate in SSA, execute the slot, then select the successor.
            const auto regimm_rt = static_cast<e_ee_opcode>(ctrl.rt);
            const bool has_link =
                ctrl.opcode == e_ee_opcode::OP_REGIMM &&
                (regimm_rt == e_ee_opcode::REGIMM_BLTZAL ||
                 regimm_rt == e_ee_opcode::REGIMM_BGEZAL);
            const bool supported_conditional =
                ctrl.flow == ee::e_ee_flow::FLOW_BRANCH &&
                (ctrl.opcode == e_ee_opcode::OP_BEQ ||
                 ctrl.opcode == e_ee_opcode::OP_BNE ||
                 ctrl.opcode == e_ee_opcode::OP_BLEZ ||
                 ctrl.opcode == e_ee_opcode::OP_BGTZ ||
                 ctrl.opcode == e_ee_opcode::OP_REGIMM ||
                 (ctrl.opcode == e_ee_opcode::OP_COP1 && ctrl.rs == 0x08) ||
                 (ctrl.opcode == e_ee_opcode::OP_COP0 &&
                  ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP0_BC0)) ||
                 (ctrl.opcode == e_ee_opcode::OP_COP2 &&
                  ctrl.rs == static_cast<uint8_t>(e_ee_opcode::COP2_BC2)));
            if (supported_conditional)
            {
                emit_guest_instruction_count(ctrl);
                const std::string cmp = make_cond(ctrl);

                // BLTZAL/BGEZAL always set $ra to PC+8 before the ordinary
                // delay slot executes, independent of the branch outcome.
                if (has_link)
                {
                    std::string link = newtemp();
                    char link_pc[32];
                    std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                    m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                    set_gpr_lo64(31, link);
                }

                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);
                m_out += "  br i1 " + cmp + ", label %" + block_label(target) +
                         ", label %" + block_label(ft) + "\n";
            }
            else if (ctrl.opcode == e_ee_opcode::OP_JAL)
            {
                emit_guest_instruction_count(ctrl);
                // JAL writes $ra before the delay slot executes.
                std::string link = newtemp();
                char link_pc[32];
                std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                set_gpr_lo64(31, link);

                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);

                // A callee is emitted as a separate translated function. Return
                // to the host dispatcher with its exact guest entry address.
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                m_out += "  store i32 " + std::to_string(ctrl.jump_target) + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 3, ptr " + exit_ptr + "\n";
                m_out += "  ret i32 3\n";
            }
            else if (ctrl.opcode == e_ee_opcode::OP_SPECIAL &&
                     (ctrl.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_JR) ||
                      ctrl.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_JALR)))
            {
                emit_guest_instruction_count(ctrl);
                // Register-indirect targets are sampled before the delay slot:
                // the slot may overwrite rs, or rd may alias rs in JALR.
                const std::string jump_target = src_lo(ctrl.rs);
                const bool is_jalr =
                    ctrl.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_JALR);
                if (is_jalr)
                {
                    std::string link = newtemp();
                    char link_pc[32];
                    std::snprintf(link_pc, sizeof(link_pc), "%u", (unsigned)(ctrl.pc + 8u));
                    m_out += "  " + link + " = add i64 " + link_pc + ", 0\n";
                    set_gpr_lo64(ctrl.rd, link);
                }

                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);

                const std::string target32 = newtemp();
                m_out += "  " + target32 + " = trunc i64 " + jump_target + " to i32\n";
                const std::string pc_ptr = state_field(6);
                const std::string exit_ptr = state_field(7);
                const uint32_t exit_reason =
                    ctrl.flow == ee::e_ee_flow::FLOW_RETURN ? 0u : 3u;
                m_out += "  store i32 " + target32 + ", ptr " + pc_ptr + "\n";
                m_out += "  store i32 " + std::to_string(exit_reason) + ", ptr " + exit_ptr + "\n";
                m_out += "  ret i32 " + std::to_string(exit_reason) + "\n";
            }
            else
            {
                // Other transfers retain their existing emitter path.
                emit_insn(block[delay_idx], false, 0, true);
                store_dirty_regs(live_out);
                emit_insn(ctrl, true, ft);
            }
        } else {
            store_dirty_regs(live_out);
            emit_insn(ctrl, true, ft);
        }
    } else {
        // Straight-line instructions were emitted by the loop above. Do not
        // emit the last one a second time when closing the block.
        store_dirty_regs(live_out);
        if (is_terminator || fallthrough_pc == 0)
            m_out += "  br label %" + block_label(0) + "\n";
        else
            m_out += "  br label %" + block_label(fallthrough_pc) + "\n";
    }
}

void module_builder::begin_function(const char* func_name)
{
    m_out += "define i32 @";
    m_out += func_name;
    m_out += "(ptr %cpu, ptr %rt) {\n";
    m_out += "entry:\n";
    m_quadword_entry_offset = m_out.size();
}

void module_builder::end_function()
{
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

    // Emit these only in modules that actually use them. Unrelated IR
    // retains its existing text/hash and native cache identity.
    if (m_out.find("call void @ee_mem_read128_guest(", m_quadword_entry_offset) != std::string::npos)
    {
        m_out.insert(m_quadword_entry_offset,
                     "  %quadword_read_slot = alloca { i64, i64 }, align 16\n");
        m_out += "\ndeclare void @ee_mem_read128_guest(ptr, i32, ptr)\n";
    }
    if (m_out.find("call void @ee_store_quadword(", m_quadword_entry_offset) != std::string::npos)
    {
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
    }
}
void module_builder::emit_function(const std::vector<ee::s_ee_instruction>& insns,
                                   uint32_t entry_pc, const char* func_name)
{
    using ee::e_ee_opcode;
    header();
    declare_memory_helpers();

    std::map<uint32_t, ee::s_ee_instruction> linear_insn_map;
    for (const auto& ins : insns)
    {
        linear_insn_map.emplace(ins.pc, ins);
    }
    std::vector<std::vector<ee::s_ee_instruction>> blocks;
    std::vector<ee::s_ee_instruction> cur;

    // A branch may target an instruction in the middle of the linear input
    // sequence. Split there so every intra-function branch has a real LLVM
    // basic-block label instead of branching into the middle of another block.
    std::set<uint32_t> branch_targets;
    for (const auto& ins : insns)
    {
        if (ins.branch_target != 0)
            branch_targets.insert(ins.branch_target);
        if (ins.jump_target != 0)
            branch_targets.insert(ins.jump_target);
    }

    for (size_t i = 0; i < insns.size(); ++i)
    {
        const auto& ins = insns[i];

        if (!cur.empty() && branch_targets.count(ins.pc) != 0)
        {
            blocks.push_back(std::move(cur));
            cur.clear();
        }

        cur.push_back(ins);   // unsupported ones are kept: emit_insn makes an explicit exit
        const bool ends_block = (ins.flow != ee::e_ee_flow::FLOW_NONE);
        const bool last = (i + 1 == insns.size());
        if (ends_block)
        {
            // A control transfer and its delay slot are one indivisible block.
            if (ins.has_delay_slot && i + 1 < insns.size())
            {
                cur.push_back(insns[i + 1]);
                ++i;
            }
            blocks.push_back(std::move(cur));
            cur.clear();
        }
        else if (last)
        {
            blocks.push_back(std::move(cur));
            cur.clear();
        }
    }

    // Conservative liveness: all touched regs are live-in at block 0,
    // all touched regs are live-out at every block.
    std::set<uint8_t> touched;
    for (const auto& ins : insns)
    {
        if (ins.valid != ee::e_ee_valid::VALID) continue;
        switch (ins.opcode)
        {
        case ee::e_ee_opcode::OP_ADDIU:
        case ee::e_ee_opcode::OP_DADDIU:
        case ee::e_ee_opcode::OP_ANDI:
        case ee::e_ee_opcode::OP_ORI:
        case ee::e_ee_opcode::OP_XORI:
        case ee::e_ee_opcode::OP_LUI:
        case ee::e_ee_opcode::OP_SLTI:
        case ee::e_ee_opcode::OP_SLTIU:
        case ee::e_ee_opcode::OP_LB:
        case ee::e_ee_opcode::OP_LH:
        case ee::e_ee_opcode::OP_LBU:
        case e_ee_opcode::OP_LHU:
        case e_ee_opcode::OP_LW:
        case e_ee_opcode::OP_LWU:
        case e_ee_opcode::OP_LD:
        case e_ee_opcode::OP_LQ:
        case e_ee_opcode::OP_LWL:
        case e_ee_opcode::OP_LWR:
        case e_ee_opcode::OP_LDL:
        case e_ee_opcode::OP_LDR:
            touched.insert(ins.rt);
            if (ins.rs != 0) touched.insert(ins.rs);
            break;
        case e_ee_opcode::OP_SW:
        case e_ee_opcode::OP_SB:
        case e_ee_opcode::OP_SH:
        case e_ee_opcode::OP_SD:
        case e_ee_opcode::OP_SQ:
        case e_ee_opcode::OP_SWL:
        case e_ee_opcode::OP_SDL:
        case e_ee_opcode::OP_SWR:
        case e_ee_opcode::OP_SDR:
            if (ins.rs != 0) touched.insert(ins.rs);
            touched.insert(ins.rt);
            break;
        case e_ee_opcode::OP_LWC1:
        case e_ee_opcode::OP_SWC1:
        case e_ee_opcode::OP_LQC2:
        case e_ee_opcode::OP_SQC2:
            if (ins.rs != 0)
            {
                touched.insert(ins.rs);
            }
            break;
        case e_ee_opcode::OP_SPECIAL:
            switch (static_cast<ee::e_ee_opcode>(ins.funct))
            {
            case e_ee_opcode::FUNCT_JR:
                if (ins.rs != 0) touched.insert(ins.rs);
                break;
            case e_ee_opcode::FUNCT_JALR:
                if (ins.rs != 0) touched.insert(ins.rs);
                if (ins.rd != 0) touched.insert(ins.rd);
                break;
            default:
                if (ins.rd != 0) touched.insert(ins.rd);
                if (ins.rs != 0) touched.insert(ins.rs);
                if (ins.rt != 0) touched.insert(ins.rt);
                break;
            }
            break;
        case e_ee_opcode::OP_REGIMM:
        case e_ee_opcode::OP_ADDI:
            if (ins.rs != 0) touched.insert(ins.rs);
            touched.insert(ins.rt);
            break;
        case e_ee_opcode::OP_COP2:
            if (ins.rt != 0) touched.insert(ins.rt);
            break;
        default:
            break;
        }
    }
    touched.insert(31);

    begin_function(func_name);

    if (!blocks.empty() && !blocks[0].empty())
        m_out += "  br label %" + block_label(blocks[0][0].pc) + "\n";
    else
        m_out += "  br label %" + block_label(0) + "\n";

    std::set<uint32_t> defined_pcs;
    std::set<uint32_t> referenced_pcs;
    for (size_t b = 0; b < blocks.size(); ++b)
    {
        if (blocks[b].empty())
            continue;
        defined_pcs.insert(blocks[b][0].pc);
        if (b + 1 < blocks.size() && !blocks[b + 1].empty())
            referenced_pcs.insert(blocks[b + 1][0].pc);
        for (const auto& ins : blocks[b])
        {
            if (ins.branch_target != 0)
                referenced_pcs.insert(ins.branch_target);
            if (ins.jump_target != 0)
                referenced_pcs.insert(ins.jump_target);
            if (ins.has_delay_slot)
                referenced_pcs.insert(ins.pc + 8);
        }
    }

    for (size_t b = 0; b < blocks.size(); ++b)
    {
        const uint32_t fallthrough_pc =
            (b + 1 < blocks.size() && !blocks[b + 1].empty())
                ? blocks[b + 1][0].pc : 0;
        emit_block(blocks[b], b == blocks.size() - 1, entry_pc,
                   touched, touched, fallthrough_pc, b == blocks.size() - 1,
                   false, &linear_insn_map);
    }

    // A direct target outside this emitted function is a dispatcher exit, not
    // an undefined LLVM label. Preserve the guest PC for the host dispatcher.
    for (uint32_t pc : referenced_pcs)
    {
        if (pc == 0 || defined_pcs.count(pc) != 0)
            continue;
        m_out += block_label(pc) + ":\n";
        std::string pc_ptr = state_field(6);
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
        std::string exit_ptr = state_field(7);
        m_out += "  store i32 3, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 3\n";
    }

    m_out += block_label(0);
    m_out += ":\n";
    m_out += "  ret i32 0\n";
    m_out += "\n";
    end_function();

    if (m_out.find("call i32 @ee_vu0_ir_fmac(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_q(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_misc(") != std::string::npos)
    {
        append_vu0_macro_ir(m_out, (m_execution_pilots & 2u) != 0u);
        m_out += k_vu_fmac_ir;
        m_out += k_vu_fmac4_ir;
        m_out += k_vu_q_status_ir;
        m_out += k_vu_fixed_ir;
    }
    if (m_out.find("call i32 @ee_cop1_rsqrt_bits(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_quotient(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_root(") != std::string::npos)
    {
        m_out += k_ee_cop1_rsqrt_ir;
    }
    if (m_out.find("@ee_cop1_mac_bits(") != std::string::npos)
    {
        m_out += k_ee_cop1_mac_ir;
    }
    if (m_out.find("@ee_cop1_add_bits(") != std::string::npos)
    {
        m_out += k_ee_cop1_add_ir;
    }
    if (m_out.find("@ee_cop1_mul_bits(") != std::string::npos)
    {
        m_out += k_ee_cop1_mul_ir;
    }
    m_ctx.ir(optimize_ir(m_out, m_opt_level));
  }

void module_builder::emit_function_cfg(const ee::s_ee_function& fn,
                                       const std::map<uint32_t, ee::s_ee_instruction>& insn_map,
                                       const char* func_name)
{
    using ee::e_ee_opcode;
    header();
    declare_memory_helpers();

    // Compute written/rbw per block. block_killed_map is the must-write set
    // used by liveness: a branch-likely delay slot executes only when the
    // branch is taken, so its writes cannot kill a register that the
    // not-taken successor still reads (SDBZ 0x166410 BEQL with delay slot
    // "ld s0,0(sp)" otherwise dropped the preceding "lw s0" result).
    std::map<uint32_t, std::set<uint8_t>> block_written_map, block_rbw_map;
    std::map<uint32_t, std::set<uint8_t>> block_killed_map;
    std::vector<std::vector<ee::s_ee_instruction>> block_insns_vec;
    for (const auto& bb : fn.blocks)
    {
        std::vector<ee::s_ee_instruction> insns;
        for (uint32_t pc = bb.start_pc; pc < bb.end_pc; pc += 4)
        {
            auto it = insn_map.find(pc);
            if (it != insn_map.end()) insns.push_back(it->second);
        }
        block_insns_vec.push_back(insns);
        block_written_map[bb.start_pc] = block_written(insns);
        if (insns.size() >= 2u && insns[insns.size() - 2u].branch_likely &&
            insns[insns.size() - 2u].has_delay_slot)
        {
            const std::vector<ee::s_ee_instruction> unconditional(
                insns.begin(), insns.end() - 1);
            block_killed_map[bb.start_pc] = block_written(unconditional);
        }
        else
        {
            block_killed_map[bb.start_pc] = block_written_map[bb.start_pc];
        }
        std::set<uint8_t> rbw = block_read_before_write(insns);
        // A branch pair may consume an instruction outside its CFG block.
        // Preserve all incoming registers across this uncommon edge.
        if (insns.size() >= 2u &&
            insns[insns.size() - 2u].has_delay_slot &&
            insns.back().has_delay_slot)
        {
            for (uint8_t reg = 1u; reg < 32u; ++reg)
            {
                rbw.insert(reg);
            }
        }
        // The V0 write trace observes the pre-write SSA value even for an
        // instruction which otherwise kills V0 on entry to the block.
        // Keep that old value live across predecessors whenever this block
        // may write V0; this only strengthens dataflow, not guest semantics.
        if (block_written_map[bb.start_pc].count(2u) != 0u)
        {
            rbw.insert(2u);
        }
        // The diagnostic store hook observes SP/FP/RA via SSA at the guest
        // instruction. Account for these extra reads in predecessor liveness,
        // otherwise a predecessor could discard a dirty register before this
        // block even though the trace needs its actual architectural value.
        for (const auto& ins : insns)
        {
            if (ins.valid != ee::e_ee_valid::VALID)
            {
                continue;
            }
            // A precise EX_Ov/EX_Tr handler can inspect every incoming
            // register, including values not read by the trapping opcode.
            const bool signed_immediate =
                ins.opcode == e_ee_opcode::OP_ADDI ||
                ins.opcode == e_ee_opcode::OP_DADDI;
            const bool regimm_trap =
                ins.opcode == e_ee_opcode::OP_REGIMM &&
                (ins.rt == 0x08 || ins.rt == 0x09 ||
                 ins.rt == 0x0a || ins.rt == 0x0b ||
                 ins.rt == 0x0c || ins.rt == 0x0e);
            const bool special_fault =
                ins.opcode == e_ee_opcode::OP_SPECIAL &&
                (ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_ADD) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_SUB) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_DADD) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_DSUB) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TGE) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TGEU) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TLT) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TLTU) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TEQ) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TNE));
            if (signed_immediate || regimm_trap || special_fault)
            {
                for (uint8_t reg = 1; reg < 32; ++reg)
                {
                    rbw.insert(reg);
                }
            }
            switch (ins.opcode)
            {
            case e_ee_opcode::OP_SB:
            case e_ee_opcode::OP_SH:
            case e_ee_opcode::OP_SW:
            case e_ee_opcode::OP_SD:
            case e_ee_opcode::OP_SQ:
            case e_ee_opcode::OP_SWL:
            case e_ee_opcode::OP_SWR:
            case e_ee_opcode::OP_SDL:
            case e_ee_opcode::OP_SDR:
            case e_ee_opcode::OP_SWC1:
            case e_ee_opcode::OP_SQC2:
                rbw.insert(29u);
                rbw.insert(30u);
                rbw.insert(31u);
                break;
            default:
                break;
            }
        }
        block_rbw_map[bb.start_pc] = rbw;
    }

    // Initialize liveness. Every architectural GPR is observable at a
    // dispatcher/return/exception boundary, even when no later translated
    // instruction in this function reads it. Seed those outgoing edges with
    // all GPRs, then let ordinary backwards liveness carry the requirement to
    // earlier blocks. Without this, a final MFHI1/MFLO1 (or any cached scalar
    // write) can be discarded as dead before the host sees CPU state.
    std::map<uint32_t, std::set<uint8_t>> live_in, live_out;
    std::set<uint32_t> block_pcs;
    std::set<uint8_t> all_arch_gprs;
    for (uint8_t r = 1; r < 32; ++r)
        all_arch_gprs.insert(r);
    for (const auto& bb : fn.blocks)
        block_pcs.insert(bb.start_pc);

    // Only already-discovered backwards intra-function edges need a
    // loop guard. We guard their destination headers so delay slots
    // have fully committed before the watchdog can stop execution.
    std::set<uint32_t> loop_headers;
    for (const auto& bb : fn.blocks)
    {
        for (const uint32_t successor : bb.successors)
        {
            if (successor <= bb.start_pc && block_pcs.count(successor) != 0u)
            {
                loop_headers.insert(successor);
            }
        }
    }

    std::set<uint32_t> dispatch_exit_blocks;
    for (size_t i = 0; i < fn.blocks.size(); ++i)
    {
        const auto& bb = fn.blocks[i];
        const auto& insns = block_insns_vec[i];
        const ee::s_ee_instruction* control = nullptr;
        for (auto it = insns.rbegin(); it != insns.rend(); ++it)
        {
            if (it->flow != ee::e_ee_flow::FLOW_NONE)
            {
                control = &*it;
                break;
            }
        }

        bool exits_to_dispatcher = bb.is_terminator;
        if (control != nullptr)
        {
            switch (control->flow)
            {
            case ee::e_ee_flow::FLOW_BRANCH:
            case ee::e_ee_flow::FLOW_BRANCH_LIKELY:
                exits_to_dispatcher = exits_to_dispatcher ||
                    block_pcs.count(control->branch_target) == 0 ||
                    block_pcs.count(bb.fallthrough_pc) == 0;
                break;
            case ee::e_ee_flow::FLOW_CALL:
                // The callee executes outside this translated function.
                exits_to_dispatcher = true;
                break;
            case ee::e_ee_flow::FLOW_JUMP:
                exits_to_dispatcher = exits_to_dispatcher ||
                    control->jump_target == 0 ||
                    block_pcs.count(control->jump_target) == 0;
                break;
            case ee::e_ee_flow::FLOW_RETURN:
            case ee::e_ee_flow::FLOW_EXCEPTION:
                exits_to_dispatcher = true;
                break;
            default:
                break;
            }
        }
        else if (bb.successors.empty() ||
                 (bb.fallthrough_pc != 0 && block_pcs.count(bb.fallthrough_pc) == 0))
        {
            // Straight-line end of the discovered function: the emitted
            // continuation is a host-dispatcher exit.
            exits_to_dispatcher = true;
        }

        if (exits_to_dispatcher)
            dispatch_exit_blocks.insert(bb.start_pc);
    }

    for (const auto& bb : fn.blocks)
    {
        live_in[bb.start_pc] = {};
        live_out[bb.start_pc] = {};
    }

    // Iterate to fixpoint.
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (size_t i = 0; i < fn.blocks.size(); ++i)
        {
            const auto& bb = fn.blocks[i];
            const auto& insns = block_insns_vec[i];

            // live_out[B] = U live_in[succ]
            std::set<uint8_t> new_out;
            for (uint32_t succ : bb.successors)
            {
                auto it = live_in.find(succ);
                if (it != live_in.end())
                    new_out.insert(it->second.begin(), it->second.end());
            }
            if (dispatch_exit_blocks.count(bb.start_pc) != 0)
                new_out.insert(all_arch_gprs.begin(), all_arch_gprs.end());
            if (new_out != live_out[bb.start_pc])
            {
                live_out[bb.start_pc] = new_out;
                changed = true;
            }

            // live_in[B] = (live_out[B] - killed[B]) U read_before_write[B]
            const auto& written = block_killed_map[bb.start_pc];
            const auto& rbw = block_rbw_map[bb.start_pc];
            std::set<uint8_t> new_in;
            for (uint8_t r : live_out[bb.start_pc])
                if (written.count(r) == 0) new_in.insert(r);
            for (uint8_t r : rbw) new_in.insert(r);
            if (loop_headers.count(bb.start_pc) != 0u)
            {
                // A loop-budget exit can occur at this block *before*
                // it executes. Make all GPRs architecturally observable
                // on incoming edges, not merely those used by the loop.
                new_in.insert(all_arch_gprs.begin(), all_arch_gprs.end());
            }
            if (new_in != live_in[bb.start_pc])
            {
                live_in[bb.start_pc] = new_in;
                changed = true;
            }
        }
    }

    begin_function(func_name);

    if (!fn.blocks.empty())
    {
        // Re-enter at the block named by cpu.m_pc when a callee returns to a
        // continuation inside this translated function. Zero remains accepted
        // as a legacy initial-PC sentinel; every other unknown PC must go back
        // to the host dispatcher rather than restarting the function.
        uint32_t entry_block_pc = fn.entry_pc;
        if (block_pcs.count(entry_block_pc) == 0)
            entry_block_pc = fn.blocks[0].start_pc;

        const std::string pc_ptr = state_field(6);
        const std::string guest_pc = newtemp();
        m_out += "  " + guest_pc + " = load i32, ptr " + pc_ptr + "\n";
        m_out += "  switch i32 " + guest_pc + ", label %dispatch_unknown [\n";
        if (fn.entry_pc != 0)
        {
            m_out += "    i32 " + std::to_string(fn.entry_pc) +
                     ", label %" + block_label(entry_block_pc) + "\n";
        }
        m_out += "    i32 0, label %" + block_label(entry_block_pc) + "\n";
        for (const auto& bb : fn.blocks)
        {
            if (bb.start_pc == entry_block_pc || bb.start_pc == 0)
                continue;
            m_out += "    i32 " + std::to_string(bb.start_pc) +
                     ", label %" + block_label(bb.start_pc) + "\n";
        }
        m_out += "  ]\n";
        m_out += "dispatch_unknown:\n";
        const std::string exit_ptr = state_field(7);
        m_out += "  store i32 3, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 3\n";
    }
    else
    {
        m_out += "  br label %" + block_label(0) + "\n";
    }

    std::set<uint32_t> defined_pcs;
    std::set<uint32_t> referenced_pcs;
    for (size_t i = 0; i < fn.blocks.size(); ++i) {
        const auto& bb = fn.blocks[i];
        defined_pcs.insert(bb.start_pc);
        if (bb.fallthrough_pc) referenced_pcs.insert(bb.fallthrough_pc);
        if (bb.target_pc) referenced_pcs.insert(bb.target_pc);
        for (uint32_t s : bb.successors) referenced_pcs.insert(s);
        for (const auto& ins : block_insns_vec[i]) {
            if (ins.branch_target) referenced_pcs.insert(ins.branch_target);
            if (ins.jump_target) referenced_pcs.insert(ins.jump_target);
            if (ins.has_delay_slot) referenced_pcs.insert(ins.pc + 8);
        }
    }
    referenced_pcs.insert(0);

    for (size_t i = 0; i < fn.blocks.size(); ++i) {
        const auto& bb = fn.blocks[i];
        emit_block(block_insns_vec[i], i == fn.blocks.size() - 1, fn.entry_pc,
                   live_in[bb.start_pc], live_out[bb.start_pc],
                   bb.fallthrough_pc, bb.is_terminator,
                   loop_headers.count(bb.start_pc) != 0u, &insn_map);
    }

    // External / unresolved targets return to the host dispatcher. Returning
    // through the zero sentinel loses the guest target PC and makes direct
    // branches/calls into other translated functions look like a normal return.
    for (uint32_t pc : referenced_pcs) {
        if (pc == 0 || defined_pcs.count(pc)) continue;
        m_out += block_label(pc) + ":\n";
        const std::string pc_ptr = state_field(6); // s_ee_cpu_state::m_pc
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
        const std::string exit_ptr = state_field(7); // m_exit_reason
        m_out += "  store i32 3, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 3\n"; // EE_EXIT_DISPATCH
    }

    m_out += block_label(0);
    m_out += ":\n";
    m_out += "  ret i32 0\n";

    m_out += "\n";
    end_function();

    if (m_out.find("call i32 @ee_vu0_ir_fmac(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_q(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_misc(") != std::string::npos)
    {
        append_vu0_macro_ir(m_out, (m_execution_pilots & 2u) != 0u);
        m_out += k_vu_fmac_ir;
        m_out += k_vu_fmac4_ir;
        m_out += k_vu_q_status_ir;
        m_out += k_vu_fixed_ir;
    }
    if (m_out.find("call i32 @ee_cop1_rsqrt_bits(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_quotient(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_root(") != std::string::npos)
    {
        m_out += k_ee_cop1_rsqrt_ir;
    }
    if (m_out.find("@ee_cop1_mac_bits(") != std::string::npos)
    {
        m_out += k_ee_cop1_mac_ir;
    }
    if (m_out.find("@ee_cop1_add_bits(") != std::string::npos)
    {
        m_out += k_ee_cop1_add_ir;
    }
    if (m_out.find("@ee_cop1_mul_bits(") != std::string::npos)
    {
        m_out += k_ee_cop1_mul_ir;
    }
    m_ctx.ir(optimize_ir(m_out, m_opt_level));
}

} // namespace llvm
