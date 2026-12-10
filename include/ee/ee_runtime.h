#pragma once
#include "ee_state.h"
#include "ee_cycle_scheduler.h"
#include "ee_perf_events.h"
#include <cstdint>
#include <cstddef>

namespace ee {

enum class e_ee_vu0_sync_mode : uint32_t
{
    CATCH_UP_TO_EE_CYCLE = 0,
    FINISH_TO_E = 1,
    WAIT_TO_E_OR_M = 2
};

enum class e_ee_vu0_sync_result : uint32_t
{
    COMPLETE = 0,
    UNAVAILABLE = 1,
    INVALID_ARGUMENT = 2,
    FAILED = 3
};

enum class e_ee_vu0_transfer_direction : uint8_t
{
    FROM_VU0,
    TO_VU0
};

constexpr uint32_t EE_VU0_DATA_MEMORY_SIZE = 0x1000u;
constexpr uint32_t EE_VU0_MICRO_MEMORY_SIZE = 0x1000u;
constexpr uint32_t EE_VU0_MICRO_MEMORY_MASK = EE_VU0_MICRO_MEMORY_SIZE - 1u;

enum e_ee_vu0_micro_flags : uint32_t
{
    EE_VU0_MICRO_FLAG_I = 1u << 0,
    EE_VU0_MICRO_FLAG_E = 1u << 1,
    EE_VU0_MICRO_FLAG_M = 1u << 2,
    EE_VU0_MICRO_FLAG_D = 1u << 3,
    EE_VU0_MICRO_FLAG_T = 1u << 4
};

// Decode identities from the PCSX2 VU0 primary/secondary opcode tables.
// These values classify encodings only; none imply that execution is implemented.
enum class e_ee_vu0_micro_opcode : uint16_t
{
    UNKNOWN = 0,

    LQ, SQ, ILW, ISW, IADDIU, ISUBIU,
    FCEQ, FCSET, FCAND, FCOR, FSEQ, FSSET, FSAND, FSOR,
    FMEQ, FMAND, FMOR, FCGET,
    B, BAL, JR, JALR, IBEQ, IBNE, IBLTZ, IBGTZ, IBLEZ, IBGEZ,
    IADD, ISUB, IADDI, IAND, IOR,

    MOVE, LQI, DIV, MTIR, RNEXT, MFP, XTOP, XGKICK,
    ESADD, EATAN_XY, ESQRT, ESIN,
    MR32, SQI, SQRT, MFIR, RGET, XITOP,
    ERSADD, EATAN_XZ, ERSQRT, EATAN,
    LQD, RSQRT, ILWR, RINIT, ELENG, ESUM, ERCPR, EEXP,
    SQD, WAITQ, ISWR, RXOR, ERLENG, WAITP,

    ADD_X, ADD_Y, ADD_Z, ADD_W,
    SUB_X, SUB_Y, SUB_Z, SUB_W,
    MADD_X, MADD_Y, MADD_Z, MADD_W,
    MSUB_X, MSUB_Y, MSUB_Z, MSUB_W,
    MAX_X, MAX_Y, MAX_Z, MAX_W,
    MINI_X, MINI_Y, MINI_Z, MINI_W,
    MUL_X, MUL_Y, MUL_Z, MUL_W,
    MUL_Q, MAX_I, MUL_I, MINI_I,
    ADD_Q, MADD_Q, ADD_I, MADD_I,
    SUB_Q, MSUB_Q, SUB_I, MSUB_I,
    ADD, MADD, MUL, MAX, SUB, MSUB, OPMSUB, MINI,

    ADDA_X, SUBA_X, MADDA_X, MSUBA_X, ITOF0, FTOI0, MULA_X, MULA_Q,
    ADDA_Q, SUBA_Q, ADDA, SUBA,
    ADDA_Y, SUBA_Y, MADDA_Y, MSUBA_Y, ITOF4, FTOI4, MULA_Y, ABS,
    MADDA_Q, MSUBA_Q, MADDA, MSUBA,
    ADDA_Z, SUBA_Z, MADDA_Z, MSUBA_Z, ITOF12, FTOI12, MULA_Z,
    MULA_I, ADDA_I, SUBA_I, MULA, OPMULA,
    ADDA_W, SUBA_W, MADDA_W, MSUBA_W, ITOF15, FTOI15, MULA_W,
    CLIP, MADDA_I, MSUBA_I, NOP
};

// Bit fields shared by lower and upper VU micro-op encodings. xyzw uses
// bit 3 for X, bit 2 for Y, bit 1 for Z and bit 0 for W.
struct s_ee_vu0_micro_op_fields
{
    uint8_t m_opcode;
    uint8_t m_ft;
    uint8_t m_fs;
    uint8_t m_fd;
    uint8_t m_it;
    uint8_t m_is;
    uint8_t m_id;
    uint8_t m_xyzw;
    e_ee_vu0_micro_opcode m_operation;
};

// VU micro-instructions are 64-bit pairs: lower word at +0, upper word at +4.
// m_pc is a byte address in the 4 KB micro-program memory. Flags are decoded
// from the upper word and normalized to e_ee_vu0_micro_flags. Each half also
// carries the primary/secondary opcode identity; classification does not
// imply that the micro-op has an execution implementation.
struct s_ee_vu0_micro_instruction
{
    uint32_t m_pc;
    uint32_t m_lower;
    uint32_t m_upper;
    uint32_t m_flags;
    s_ee_vu0_micro_op_fields m_lower_fields;
    s_ee_vu0_micro_op_fields m_upper_fields;
};

// Callback supplied by the host's VU0 scheduler. It must execute the requested
// synchronization policy, update cpu/vu0 state, and return an e_ee_vu0_sync_result.
// The user pointer is separate from m_user, which remains the EE memory context.
using t_ee_vu0_sync_callback = uint32_t (*)(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint32_t mode,
    uint32_t pc
);

// Flags passed to the host VU0 micro-engine for one bounded execution slice.
enum e_ee_vu0_execute_flags : uint32_t
{
    EE_VU0_EXECUTE_STOP_AT_E = 1u << 0,
    EE_VU0_EXECUTE_STOP_AT_M = 1u << 1,
    EE_VU0_EXECUTE_EXACT_CYCLES = 1u << 2
};

// Execute at most max_cycles of VU0 work. The callback must update m_cycle,
// m_vpu_status and m_m_bit as execution proceeds. STOP_AT_E always applies
// to scheduler calls; STOP_AT_M is used only by WAIT_TO_E_OR_M. EXACT_CYCLES
// forbids the engine from running past a catch-up budget.
using t_ee_vu0_execute_callback = uint32_t (*)(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint64_t max_cycles,
    uint32_t flags,
    uint32_t pc
);

// PCSX2's interlocked COP2 paths also catch VU1 up after waiting for VU0.
using t_ee_vu0_vu1_catch_up_callback = uint32_t (*)(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint32_t pc
);

// Schedule the EE event used to resume a still-running VU0.
using t_ee_vu0_schedule_event_callback = void (*)(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint32_t delta_cycles,
    uint32_t pc
);

// Reusable timing-policy adapter. It supplies the PCSX2-style catch-up,
// finish-to-E and wait-to-E-or-M orchestration around a host VU micro-engine.
// The engine and VU1 callbacks remain host-provided; no fake engine is implied.
struct s_ee_vu0_scheduler
{
    void* m_user = nullptr;
    t_ee_vu0_execute_callback m_execute = nullptr;
    t_ee_vu0_vu1_catch_up_callback m_vu1_catch_up = nullptr;
    t_ee_vu0_schedule_event_callback m_schedule_event = nullptr;
    uint32_t m_max_run_calls = 65536;
};

// Can be assigned directly to s_ee_runtime::m_vu0_sync. user points to an
// s_ee_vu0_scheduler. Returns UNAVAILABLE when required host callbacks are absent.
uint32_t ee_vu0_scheduler_sync_callback(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint32_t mode,
    uint32_t pc
);

// Host callback for CTC2 operations with external effects (FBRST and CMSAR1).
// It must perform the requested action or return UNAVAILABLE/FAILED without
// committing a partial action.
using t_ee_vu0_control_callback = uint32_t (*)(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint32_t register_index,
    uint32_t value,
    uint32_t pc
);

// Optional host-owned EE hardware-register dispatcher. The address is the
// translated physical bus address, and width is one of 1, 2, 4, 8, 16.
// The caller zero-initializes *value. Return true only when the device
// actually handled the access; false means unmapped/unimplemented.
// A 128-bit access is a SINGLE callback, never 2 separate 64-bit accesses,
// so FIFO and other side-effectful registers can behave correctly.
using t_ee_mmio_read_callback = bool (*)(
    void* user, uint32_t physical_address, uint32_t width, s_ee_u128* value
);
using t_ee_mmio_write_callback = bool (*)(
    void* user, uint32_t physical_address, uint32_t width, const s_ee_u128* value
);

// Host-only ordered event for a reached native-translated guest instruction.
// An attempt ordinal is NOT an EE cycle timestamp. Never use this record
// as a GS scanout scheduler input without external timing validation.
struct s_ee_instruction_trace_entry
{
    uint64_t m_attempt = 0u;
    uint32_t m_pc = 0u;
    uint32_t m_opcode_word = 0u;
    // 0=native reached, 1=annulled branch-likely slot,
    // 2=RAM interpreter committed, 3=host HLE boundary.
    // None is a cycle timestamp; kind=3 does not advance a slot.
    uint32_t m_kind = 0u;
    uint64_t m_reference_slot = 0u;
    // For kind=3 only, the normalized EE HLE service number.
    uint32_t m_hle_service = 0u;
};

// Most-recent matching guest stores, recorded immediately before each
// translated STORE. Source values are SSA operands, not claimed post-store
// memory content. The host owns the ring; zero capacity means disabled.
struct s_ee_guest_store_trace_entry
{
    uint32_t m_pc = 0u;
    uint32_t m_opcode = 0u;
    uint32_t m_effective_address = 0u;
    uint32_t m_affected_address = 0u;
    uint32_t m_width = 0u;
    uint32_t m_source_lane = 0u;
    uint64_t m_source_value = 0u;
    uint64_t m_base_value = 0u;
    uint32_t m_sp = 0u;
    uint32_t m_fp = 0u;
    uint32_t m_ra = 0u;
};

// Pure observation only. Implementations may compare externally validated
// reference issue timestamps, but cannot enable hardware time themselves.
// Returning false latches a host-side failure, never a guest exception.
using t_ee_timing_observer = bool (*)(
    void* user, uint32_t pc, uint32_t opcode, uint32_t kind,
    uint32_t service, uint64_t attempt, uint64_t reference_slot
);

struct s_ee_runtime
{
    // Opaque EE memory/runtime context; retained as the first ABI member.
    void* m_user;

    // VU0 architectural/scheduler state and optional host synchronization hook.
    // A missing state or callback fails closed; it is never treated as a no-op.
    s_ee_vu0_state* m_vu0_state;
    void* m_vu0_user;
    t_ee_vu0_sync_callback m_vu0_sync;

    // Optional host-side VU0/VU1 control actions for CTC2 special registers.
    void* m_vu0_control_user;
    t_ee_vu0_control_callback m_vu0_control;

    // Installed by the host, never implicitly emulated by the recompiler.
    // No device callbacks means reads return zero and writes are ignored.
    void* m_mmio_user = nullptr;
    t_ee_mmio_read_callback m_mmio_read = nullptr;
    t_ee_mmio_write_callback m_mmio_write = nullptr;

    // Host diagnostic guard against translated guest loops that never
    // return to the dispatcher. Zero limit disables the guard; all new
    // fields are appended to preserve the existing runtime ABI prefix.
    // The host resets remaining before entering one native guest function.
    uint32_t m_loop_safepoint_limit = 0u;
    uint32_t m_loop_safepoint_remaining = 0u;

    // Optional, host-only trace of translated guest STORE instructions.
    // A zero-initialized runtime never traces. Keep these fields appended
    // to preserve all existing ABI offsets.
    uint32_t m_guest_store_trace_word = 0u;
    uint32_t m_guest_store_trace_remaining = 0u;
    bool m_guest_store_trace_enabled = false;

    // Optional PC-bounded diagnostic for guest V0 assignments.
    // Remaining == 0 disables the trace; appended for ABI compatibility.
    uint32_t m_guest_v0_trace_first_pc = 0u;
    uint32_t m_guest_v0_trace_last_pc = 0u;
    uint32_t m_guest_v0_trace_remaining = 0u;

    // Diagnostic count of reached, decodable guest EE instructions. This
    // includes executed delay slots but not annulled branch-likely slots,
    // and does not promote one instruction to one EE cycle (R5900 is
    // superscalar and instructions can stall). Appended for ABI stability.
    uint64_t m_guest_instruction_attempts = 0u;

    // Opt-in host scheduling mode for translated loop-header safepoints.
    // Default false keeps the existing terminal LOOP_BUDGET diagnostic.
    // A HOST_YIELD never creates a clock tick, VBlank or guest exception.
    uint32_t m_loop_safepoint_yield_enabled = 0u;

    // Optional bounded instruction-PC trace. No host callbacks, clocks or
    // guest state writes; zero initialization is fully disabled. Append only
    // after the existing runtime ABI, so older translated IR remains valid.
    s_ee_instruction_trace_entry* m_instruction_trace = nullptr;
    uint32_t m_instruction_trace_capacity = 0u;
    uint32_t m_instruction_trace_count = 0u;
    uint32_t m_instruction_trace_first_pc = 0u;
    uint32_t m_instruction_trace_last_pc = 0xffffffffu;
    uint32_t m_instruction_trace_overflow = 0u;

    // Deterministic instruction-slot count matching the *simplified*
    // ps2-web-recomp interpreter's basic pending+branch accounting:
    // reached instruction = one slot; annulled branch-likely delay slot
    // still consumes its reserved slot. Excludes syscall overhead and
    // pipeline stalls. NOT authoritative R5900 cycles, NOT a GS clock.
    // Append only: the compiled runtime ABI prefix must remain stable.
    uint64_t m_reference_instruction_slots = 0u;

    // Hardware-time timeline: unavailable until a separately validated
    // R5900 instruction/issue timing producer publishes actual EE cycles.
    // Appended to preserve all existing translated runtime field offsets.
    c_ee_cycle_scheduler m_ee_cycle_scheduler{};

    // Number of recognized host EE HLE transitions, not issue cycles.
    // Appended after all existing translated ABI fields.
    uint64_t m_hle_timing_boundaries = 0u;

    // Optional host timing-observation sink. The stock runner installs
    // neither a sink nor a validated EE cycle source. New fields append
    // after the existing native runtime ABI prefix.
    void* m_timing_observer_user = nullptr;
    t_ee_timing_observer m_timing_observer = nullptr;
    uint32_t m_timing_observer_failed = 0u;

    // Host-only diagnostic ring, appended after all existing runtime fields
    // so already cached native guest IR retains its ABI offsets.
    s_ee_guest_store_trace_entry* m_guest_store_trace_recent = nullptr;
    uint32_t m_guest_store_trace_capacity = 0u;
    uint32_t m_guest_store_trace_count = 0u;
    uint32_t m_guest_store_trace_next = 0u;

    // Host-only idle-loop probe (appended; existing offsets unchanged).
    // When a translated loop header's PC is armed here, its first visit in
    // a native call records the remaining safepoint budget and its second
    // visit (one completed iteration later) returns HOST_YIELD instead of
    // spinning. The host then charges the remaining budgeted iterations of
    // a verified pure, idempotent poll loop. All zero disables the probe.
    uint32_t m_idle_probe_pcs[4] = {0u, 0u, 0u, 0u};
    uint32_t m_idle_probe_state = 0u;      // 0 armed, 1 first visit, 2 yielded
    uint32_t m_idle_probe_hit_pc = 0u;
    uint32_t m_idle_probe_remaining = 0u;  // budget at the first visit

    // Optional VCALLMS/VCALLMSR launch callback. Signature matches the
    // synchronization callback, but its fourth argument is a slot address.
    // Append to preserve cached EE IR offsets. Missing engine fails closed.
    t_ee_vu0_sync_callback m_vu0_start = nullptr;

    // Core-global COP0 performance registers, not part of per-thread GPR
    // context. Appended to preserve the runtime and translated CPU ABI.
    uint32_t m_perf_control = 0u;
    uint32_t m_perf_counter[2]{};

    // Count/Compare/IP7 belong to the core, not a saved thread context.
    // Compatibility idle units are supplied by the same host event budget
    // used for timers and scanout. They are not calibrated EE cycles.
    uint64_t m_cop0_clock_idle = 0u;
    uint64_t m_cop0_clock_last = 0u;
    uint32_t m_cop0_clock_count = 0u;
    uint32_t m_cop0_clock_compare = 0u;
    bool m_cop0_clock_ip7 = false;
    bool m_cop0_clock_initialized = false;

    // Separate accounting cursor for explicitly approximate performance
    // counting; the validated producer continues using explicit deltas.
    uint64_t m_perf_compat_last = 0u;
    bool m_perf_compat_fault = false;


    // Host-only diagnostic for the latest taken exception. Cause.BD may
    // refer to an earlier exception while EXL is set. HLE callbacks need
    // the actual nested trap's delay-slot status, alongside cpu.m_pad.
    bool m_last_exception_in_bd_slot = false;

    // Opt-in direct physical RAM, not a TLB mapping. The owner must keep
    // this little-endian span alive and stable throughout native execution.
    // Only naturally aligned word operations may use it. A zero size or
    // null pointer disables the path; aliases and devices remain on bus ABI.
    uint8_t* m_fastmem_word_base = nullptr;
    uint32_t m_fastmem_word_size = 0u;
    // Independent descriptor for byte, halfword and doubleword accesses.
    // Same lifetime and direct physical RAM restrictions as word fastmem.
    uint8_t* m_fastmem_other_scalar_base = nullptr;
    uint32_t m_fastmem_other_scalar_size = 0u;
    // Independent aligned 128-bit physical RAM experiment.
    uint8_t* m_fastmem_quad_base = nullptr;
    uint32_t m_fastmem_quad_size = 0u;

    // Opt-in EE native-attempt timing shadow; never a scheduler timebase.
    uint64_t m_pcsx2_shadow_eighth_cycles = 0u;
    uint64_t m_pcsx2_shadow_attempts = 0u;
    uint32_t m_pcsx2_shadow_failed = 0u;

    // Optional host scheduler budget checked at translated guest loop
    // headers. The deadline is expressed in reference-compatible instruction
    // slots, not hardware R5900 cycles. UINT64_MAX disables the check. The
    // legacy enable field remains reserved for native ABI stability.
    uint32_t m_event_budget_yield_enabled = 0u;
    uint64_t m_event_budget_slot_deadline = UINT64_MAX;
};

// ps2-web-recomp SDBZ 985c0ac: control transfers reserve two slots,
// including annulled likely slots; recognized syscall HLE defaults to 300.
// This compatibility budget is not hardware issue/retirement timing.
// Keep the original diagnostic ordinals intact and check arithmetic.
inline constexpr uint64_t k_reference_syscall_cost = 300u;

inline bool ee_reference_compatibility_cycle(const s_ee_runtime& rt, uint64_t& out)
{
    const uint64_t slots = rt.m_reference_instruction_slots;
    if (slots > UINT64_MAX - rt.m_cop0_clock_idle ||
        rt.m_hle_timing_boundaries >
            (UINT64_MAX - slots - rt.m_cop0_clock_idle) / k_reference_syscall_cost)
    {
        return false;
    }
    out = slots + rt.m_cop0_clock_idle +
        rt.m_hle_timing_boundaries * k_reference_syscall_cost;
    return true;
}

// Never infer cycles from these observations or implicitly install
// c_ee_cycle_scheduler. A rejected event is latched for the host to detect
// at the next architectural safepoint.
inline void ee_observe_timing_event(
    s_ee_runtime& runtime, uint32_t pc, uint32_t opcode,
    uint32_t kind, uint32_t service,
    uint64_t attempt, uint64_t reference_slot)
{
    if (runtime.m_timing_observer != nullptr &&
        runtime.m_timing_observer_failed == 0u &&
        !runtime.m_timing_observer(
            runtime.m_timing_observer_user,
            pc, opcode, kind, service, attempt, reference_slot))
    {
        runtime.m_timing_observer_failed = 1u;
    }
}


// Record host HLE handoff without advancing guest instruction/slot
// ordinals. Only the reference compatibility clock charges its documented
// approximate syscall cost. The trace is optional and bounded.
inline void ee_record_hle_timing_boundary(
    s_ee_runtime& runtime, uint32_t pc, uint32_t opcode,
    uint32_t service)
{
    if (runtime.m_hle_timing_boundaries != UINT64_MAX)
    {
        ++runtime.m_hle_timing_boundaries;
    }

    if (runtime.m_instruction_trace != nullptr &&
        pc >= runtime.m_instruction_trace_first_pc &&
        pc <= runtime.m_instruction_trace_last_pc)
    {
        if (runtime.m_instruction_trace_count <
            runtime.m_instruction_trace_capacity)
        {
            s_ee_instruction_trace_entry& entry =
                runtime.m_instruction_trace[runtime.m_instruction_trace_count++];
            entry.m_attempt = runtime.m_guest_instruction_attempts;
            entry.m_pc = pc;
            entry.m_opcode_word = opcode;
            entry.m_kind = 3u;
            entry.m_reference_slot = runtime.m_reference_instruction_slots;
            entry.m_hle_service = service;
        }
        else
        {
            runtime.m_instruction_trace_overflow = 1u;
        }
    }
    ee_observe_timing_event(
        runtime, pc, opcode, 3u, service,
        runtime.m_guest_instruction_attempts,
        runtime.m_reference_instruction_slots);
}


// Outside a branch delay slot, all four transfer forms only catch VU0 up to
// the EE cycle. In a delay slot, reads finish to E while writes wait to E or M.
e_ee_vu0_sync_mode ee_vu0_transfer_sync_mode(
    e_ee_vu0_transfer_direction direction,
    bool in_delay_slot
);

#ifdef __cplusplus
extern "C" {
#endif

// Guest memory access helpers. The prototype maps bounded EE RAM,
// scratchpad, and VU0 memories, and can dispatch 0x10000000..0x12ffffff
// hardware bus addresses through host-provided MMIO callbacks. It does NOT
// implement the TLB, alignment exceptions, VU1, or actual hardware devices.
// The lifter calls these rather than dereferencing host pointers.
uint8_t  ee_mem_read8 (s_ee_runtime* rt, uint32_t addr);
uint16_t ee_mem_read16(s_ee_runtime* rt, uint32_t addr);
uint32_t ee_mem_read32(s_ee_runtime* rt, uint32_t addr);
uint64_t ee_mem_read64(s_ee_runtime* rt, uint32_t addr);
void     ee_mem_read128(s_ee_runtime* rt, uint32_t addr, s_ee_u128* out);

void     ee_mem_write8 (s_ee_runtime* rt, uint32_t addr, uint8_t  v);
void     ee_mem_write16(s_ee_runtime* rt, uint32_t addr, uint16_t v);
void     ee_mem_write32(s_ee_runtime* rt, uint32_t addr, uint32_t v);
void     ee_mem_write64(s_ee_runtime* rt, uint32_t addr, uint64_t v);
void     ee_mem_write128(s_ee_runtime* rt, uint32_t addr, const s_ee_u128* v);

// Quadword instruction transfers historically use two ordered 64-bit bus
// operations. Fuse only complete aligned main-RAM spans; preserve both
// scalar accesses everywhere else. These are not the 16-byte MMIO helpers.
// Traced stores must retain their per-lane trace/write ordering in the caller.
void ee_mem_read128_pair(s_ee_runtime* rt, uint32_t addr, s_ee_u128* out);
void ee_mem_write128_pair(s_ee_runtime* rt, uint32_t addr, uint64_t lo, uint64_t hi);

// Guest LQ/SQ/LQC2/SQC2 are one 128-bit transaction at a hardware FIFO.
// Preserve the paired helpers' scalar semantics elsewhere and keep their
// existing ABI available to older translated modules.
uint32_t ee_mem_is_quadword_fifo(s_ee_runtime* rt, uint32_t addr);
void ee_mem_read128_guest(s_ee_runtime* rt, uint32_t addr, s_ee_u128* out);
void ee_mem_write128_words(s_ee_runtime* rt, uint32_t addr, uint64_t lo, uint64_t hi);

// Try one untraced RAM-only store. Zero means no bytes were written and
// the caller must execute the original per-lane trace and scalar stores.
uint32_t ee_mem_try_write128_ram(s_ee_runtime* rt, uint32_t addr, uint64_t lo, uint64_t hi);

// Diagnostic only: emitted immediately BEFORE a guest memory store.
// The SSA operands are sampled at the instruction, including in delay slots.
// 'affected_address' is the aligned containing word/doubleword for partial
// stores; 'effective_address' preserves the actual guest address.
void ee_trace_guest_store(
    s_ee_runtime* rt, uint32_t pc, uint32_t opcode,
    uint32_t effective_address, uint32_t affected_address,
    uint32_t width, uint64_t source_value, uint32_t source_lane,
    uint64_t base_value, uint64_t sp, uint64_t fp, uint64_t ra
);

// Reports the exact instruction which changes the low 64 bits of GPR V0.
// Called with the emitter's SSA old/new values, not the stale CPU backing
// store, and does not modify architectural CPU or memory state.
void ee_trace_guest_v0_write(
    s_ee_runtime* rt, uint32_t pc, uint32_t opcode,
    uint64_t old_value, uint64_t new_value
);

// R5900 partial-word / partial-doubleword memory operations.
// The load helpers merge into the existing GPR low 64 bits and return the
// resulting low 64 bits; the caller preserves the upper 64 bits of the GPR.
// Address is the original effective address, not the aligned word address.
// These merge semantics are independent of host memory layout and use the
// ordinary ee_mem_* callbacks so device/bounds handling remains centralized.
uint64_t ee_mem_lwl(s_ee_runtime* rt, uint32_t addr, uint64_t old_value);
uint64_t ee_mem_lwr(s_ee_runtime* rt, uint32_t addr, uint64_t old_value);
uint64_t ee_mem_ldl(s_ee_runtime* rt, uint32_t addr, uint64_t old_value);
uint64_t ee_mem_ldr(s_ee_runtime* rt, uint32_t addr, uint64_t old_value);
void ee_mem_swl(s_ee_runtime* rt, uint32_t addr, uint64_t source);
void ee_mem_swr(s_ee_runtime* rt, uint32_t addr, uint64_t source);
void ee_mem_sdl(s_ee_runtime* rt, uint32_t addr, uint64_t source);
void ee_mem_sdr(s_ee_runtime* rt, uint32_t addr, uint64_t source);

// VU0 synchronization and VI register access (ee_vu0.cpp).
uint32_t ee_vu0_sync(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                     uint32_t mode, uint32_t pc);
uint32_t ee_vu0_read_vi(const s_ee_vu0_state* vu0, uint32_t index);
void     ee_vu0_write_vi(s_ee_vu0_state* vu0, uint32_t index, uint32_t value);

// Decode a pair at an explicit byte PC without changing micro-engine state.
// Wraps at the 4 KB program boundary. Invalid arguments leave out unchanged.
// Classification is not execution admission.
uint32_t ee_vu0_peek_micro_instruction(
    const s_ee_vu0_state* vu0,
    uint32_t byte_pc,
    s_ee_vu0_micro_instruction* out
);

// Fetch one aligned 64-bit VU0 micro-instruction pair from m_micro_memory.
// m_micro_pc is a byte offset and wraps at the 4 KB program-memory boundary.
// The PC advances only after a successful fetch. Returns COMPLETE or
// INVALID_ARGUMENT; unsupported opcode handling belongs to the micro-engine.
uint32_t ee_vu0_fetch_micro_instruction(
    s_ee_vu0_state* vu0,
    s_ee_vu0_micro_instruction* out
);

// Read-only restricted IALU prefix inventory at the current running PC.
// Returns zero when no pair is eligible. Bounded by max_cycles, max_pairs,
// one micro-memory revolution and cycle overflow. No execution or cached
// code identity; callers must not treat a nonzero count as native admission.
uint32_t ee_vu0_preflight_ialu_prefix(
    const s_ee_vu0_state* vu0,
    uint64_t max_cycles,
    uint32_t max_pairs
);

// Exact, ordered code words of one admitted IALU prefix, including both
// halves and the original byte PC. Not a native executable or cache key
// for a different arithmetic contract, state layout or target.
struct s_ee_vu0_ialu_identity
{
    uint32_t m_start_pc;
    uint32_t m_pair_count;
    uint32_t m_words[EE_VU0_MICRO_MEMORY_SIZE / 8u][2];
};

// Capture exactly pair_count admitted pairs. Returns 1 on success, 0 on
// rejection; rejection leaves out unchanged. State and output must be disjoint.
uint32_t ee_vu0_capture_ialu_identity(
    const s_ee_vu0_state* vu0,
    uint32_t pair_count,
    s_ee_vu0_ialu_identity* out
);

// Recheck current state, remaining budgets and both code words of every
// pair. Returns 1 on match, 0 on rejection. Read-only. The scheduler must
// hold exclusive state/code ownership from validation through execution;
// this function does not authorize dispatch or handle concurrent writes.
uint32_t ee_vu0_validate_ialu_identity(
    const s_ee_vu0_state* vu0,
    const s_ee_vu0_ialu_identity* identity,
    uint64_t max_cycles,
    uint32_t max_pairs
);

// Conservative VU0 interpreter slice: lower integer ALU/control-flow and
// ordinary data-memory ILW/ISW, LQ/SQ, and indexed LQI/SQI/LQD/SQD
// operations paired with upper NOP only.
// VU1-mapped register memory, upper vector arithmetic and I/D/T flags remain
// unsupported; rejected pairs leave the micro-PC at the pair start.
struct s_ee_vu0_ialu_engine
{
    uint32_t m_max_instructions_per_call = 65536;
};

// Launch one real micro pair at the selected slot, retaining the running
// state for subsequent synchronization. user points to the IALU engine.
uint32_t ee_vu0_start_ialu_callback(
    void* user, s_ee_cpu_state* cpu, s_ee_vu0_state* vu0,
    uint32_t address, uint32_t pc);

uint32_t ee_vu0_execute_ialu_callback(
    void* user,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint64_t max_cycles,
    uint32_t flags,
    uint32_t pc
);

// Caller-owned, opt-in coverage counters for the restricted native IALU
// policy. All counters saturate. Histograms index prefix lengths (including
// zero) and wrapped entry slots, not unique code identities. Clear by
// value-initializing a new profile. Single-owner use only.
struct s_ee_vu0_ialu_profile
{
    uint64_t m_calls = 0;
    uint64_t m_invalid_calls = 0;
    uint64_t m_inactive_calls = 0;
    uint64_t m_zero_budget_calls = 0;
    uint64_t m_exact_calls = 0;
    uint64_t m_nonexact_calls = 0;
    uint64_t m_budget_exceeds_revolution = 0;
    uint64_t m_budget_exceeds_instruction_limit = 0;
    uint64_t m_state_rejections = 0;
    uint64_t m_no_prefix_calls = 0;
    uint64_t m_partial_prefix_calls = 0;
    uint64_t m_full_slice_calls = 0;
    uint64_t m_eligible_prefix_pairs = 0;
    uint64_t m_full_slice_pairs = 0;
    uint64_t m_complete_calls = 0;
    uint64_t m_noncomplete_calls = 0;
    uint64_t m_complete_cycles = 0;
    uint64_t m_noncomplete_cycles = 0;
    uint64_t m_prefix_lengths[EE_VU0_MICRO_MEMORY_SIZE / 8u + 1u]{};
    uint64_t m_full_slice_lengths[EE_VU0_MICRO_MEMORY_SIZE / 8u + 1u]{};
    uint64_t m_full_slice_entry_slots[EE_VU0_MICRO_MEMORY_SIZE / 8u]{};
};

// Profile prospective admission at the actual slice boundary, then execute
// the original interpreter exactly once. Null profile delegates directly.
// Profile must not alias architectural state or the engine. Does not
// compile, cache or invoke native code; launch calls are not instrumented.
uint32_t ee_vu0_execute_ialu_profiled_slice(
    s_ee_vu0_ialu_engine* engine,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint64_t max_cycles,
    uint32_t flags,
    uint32_t pc,
    s_ee_vu0_ialu_profile* profile
);

// Explicit opt-in full-slice adapter. The caller supplies a trusted native
// entry compiled for this exact immutable identity, ABI and host target,
// and owns its lifetime and exclusive CPU/VU0 state through the call.
// Missing/mismatched entries fall back before effects. A native entry
// returns the number of executed pairs; an unexpected result fails without
// replaying potentially committed effects. No loader or cache is installed.
using t_ee_vu0_ialu_native_entry = uint32_t (*)(s_ee_vu0_state*);

uint32_t ee_vu0_execute_ialu_native_slice(
    s_ee_vu0_ialu_engine* engine,
    s_ee_cpu_state* cpu,
    s_ee_vu0_state* vu0,
    uint64_t max_cycles,
    uint32_t flags,
    uint32_t pc,
    const s_ee_vu0_ialu_identity* identity,
    t_ee_vu0_ialu_native_entry entry
);

// IALU reservation queue. A schedule call records the destination mask and
// latency at the current VU cycle. Read-stall advances m_cycle to the latest
// completion among pending entries that overlap read_mask. Retire removes
// completed entries from the FIFO; flush-all advances to and retires all.
uint32_t ee_vu0_ialu_schedule_write(
    s_ee_vu0_state* vu0,
    uint32_t register_mask,
    uint32_t latency
);
uint32_t ee_vu0_ialu_retire_matured(
    s_ee_vu0_state* vu0,
    uint32_t* retired_count
);
uint32_t ee_vu0_ialu_wait_for_reads(
    s_ee_vu0_state* vu0,
    uint32_t read_mask
);
uint32_t ee_vu0_ialu_flush_all(s_ee_vu0_state* vu0);

// Synchronized VU0 transfers. The indices are decoded 5-bit fields: gpr_index
// is rt and vu_index is fs/rd. Destinations obey hardwired GPR0/VF0 semantics.
uint32_t ee_vu0_qmfc2(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                      uint32_t gpr_index, uint32_t vf_index,
                      uint32_t mode, uint32_t pc);
uint32_t ee_vu0_qmtc2(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                      uint32_t gpr_index, uint32_t vf_index,
                      uint32_t mode, uint32_t pc);
uint32_t ee_vu0_cfc2(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                      uint32_t gpr_index, uint32_t vi_index,
                      uint32_t mode, uint32_t pc);
uint32_t ee_vu0_ctc2(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                      uint32_t gpr_index, uint32_t vi_index,
                      uint32_t mode, uint32_t pc);

// Native VU0 matrix FMAC and reached VMUL/VADDy/VADDz/VADDq sequence.
// Preserve VF0, lane masks, ACC, MAC/STATUS flags and Q interlocks.
uint32_t ee_vu0_macro_fmac(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                            uint32_t instruction_word, uint32_t pc);

// Only the reached VSQRT / VRSQRT / VWAITQ scalar-Q encodings.
uint32_t ee_vu0_macro_scalar(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                              uint32_t instruction_word, uint32_t pc);

// Native-lowered VU0 indexed vector memory macros VLQI/VSQI/VLQD/VSQD.
// These operate on VI-addressed VU0 quadwords with lane masking.
uint32_t ee_vu0_macro_indexed_memory(
    s_ee_cpu_state* cpu, s_ee_runtime* rt,
    uint32_t instruction_word, uint32_t pc);

// BC2 reads VPU_STAT bit 8 directly, as the interpreter branch handlers do.
// Returns 0/1 for false/true, or 2 when VU0 state is unavailable.
uint32_t ee_vu0_get_branch_condition(const s_ee_runtime* rt);
uint32_t ee_cop0_get_branch_condition(const s_ee_runtime* rt);

// COP0 guest writes: centralize documented side effects. Writing Compare
// acknowledges Cause.IP7; this does not advance Count or produce EE cycles.
// Context writes replace PTEBase, preserve BadVPN2 and clear reserved bits.
// Config writes preserve hardware fields and mask writable configuration.
// Unaudited registers retain existing raw write behavior.
void ee_cop0_write(s_ee_cpu_state* cpu, uint32_t reg, uint32_t value);
// Synchronize core-global Count/Compare with the explicitly selected
// clock. Unavailable clocks preserve legacy static register semantics.
void ee_cop0_clock_sync(s_ee_cpu_state* cpu, s_ee_runtime* rt);
void ee_cop0_clock_write(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                         uint32_t reg, uint32_t value);

// MFPS/MTPS/MFPC/MTPC. Return 0 on success, 4 on unavailable semantics.
uint32_t ee_cop0_perf_transfer(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                               uint32_t instruction_word);
// A validated timing producer must call this in architectural order, with
// the status for the elapsed interval. The HLE compatibility source is
// accounted separately at COP0 accesses and architectural safepoints.
// False means unsupported event/overflow or unavailable timing; no mutation.
bool ee_cop0_perf_advance(s_ee_runtime* rt, uint32_t status, uint64_t cycles);

// Opt-in typed event delivery requires an independently validated source,
// disabled counters at configuration, and explicit capability declaration.
// A producer must split intervals at every PCCR/status transition. Do not
// mix this with the legacy cycle-only advance API. Scheduler reset revokes
// typed capabilities; counters must be disabled before authorizing a new source.
bool ee_cop0_perf_configure_events(s_ee_runtime* rt, uint32_t capabilities);
e_ee_perf_interval_result ee_cop0_perf_advance_events(
    s_ee_runtime* rt, uint32_t status, const s_ee_perf_event_interval* interval);

// Exception entry / return and interrupt helpers (ee_exceptions.cpp).
uint32_t ee_raise_exception(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                            uint32_t excode, uint32_t pc,
                            uint32_t in_bd_slot, uint32_t badvaddr);
uint32_t ee_exception_return(s_ee_cpu_state* cpu);
void     ee_interrupt_request(s_ee_cpu_state* cpu, uint32_t line);
void     ee_interrupt_clear(s_ee_cpu_state* cpu, uint32_t line);
uint32_t ee_check_interrupts(s_ee_cpu_state* cpu, s_ee_runtime* rt,
                             uint32_t pc, uint32_t in_bd_slot);
void     ee_timer_tick(s_ee_cpu_state* cpu, uint32_t cycles);

#ifdef __cplusplus
}
#endif

} // namespace ee
