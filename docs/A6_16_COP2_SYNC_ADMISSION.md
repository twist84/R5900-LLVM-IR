# A6.16 — COP2 synchronization elision admission specification

**Status:** proposed, no code change. Baseline PR #22 `bdc612ff0ba0e43c7f1e7e4a82936db51d8b43af`. See [native lowering roadmap](A6_14_20_NATIVE_LOWERING_ROADMAP.md).

## Contract and scope

The installed `t_ee_vu0_sync_callback` accepts opaque user context, CPU/VU0 state, mode and guest PC; it may update state or return failure. `src/llvm/ee_vu0_macro_ir.h` currently loads the VU state and callback, refuses absent runtime/state/callback, invokes the callback with mode 1, and returns the captured pointer only on success. `src/runtime/ee_vu0.cpp` implements scheduler behavior including idle normalization of m_running, catch-up, finish-to-E and wait-to-E-or-M, VU1 catch-up and event scheduling. A callback identity, an idle VU status bit or a previous successful call is not a general purity guarantee. Never treat missing callback as an identity sync.

First pilot: opt-in, intra-function straight-line regions of supported COP2 macro instructions, no general cross-function elision. A retained synchronization is required wherever proof fails. Do not change synchronization mode, fail PC/reason, accounting, guest delay-slot semantics, or observation behavior.

## Admission facts (all required)

| Fact | Required proof |
| --- | --- |
| Entry and dominance | All actual entry/resume paths reach the same established successful sync or explicit qualified region-entry fact; unknown/alternate entries, unproven joins and loop backedges reset facts. |
| VU0 state | No micro launch, resume, control write or other path can make VU work pending; no pending E/M/Q/flag/pipeline work requiring this synchronization; mode-specific work is already satisfied. Idle alone is insufficient. |
| Callback contract | Explicit host capability/contract proves the exact installed callback, context and mode are observationally redundant in this region, including return value, host publication, normalization, counters, timing, events and VU1 side effects. Absent/opaque callbacks and unqualified modes retain existing behavior. |
| Lifetime and observations | CPU/VU state pointers, callback, context and capability stay valid; no asynchronous or callback-driven mutation, replacement, re-entry or external publication can invalidate facts. Guard/capability identity is bound to generation/admission where required; no inferred LLVM memory-effect attributes. |
| CFG transfer | Unknown calls, memory/device callbacks, observer or trace hooks, exception/interrupt/service boundaries, COP2 control/start, and other unproven effects kill the fact. A join retains only a fact proven on every incoming reachable edge. Architectural flag and operand acquisition still follow the original order. |

Establish the region fact once, not with a new idle branch before every instruction. Initial implementation should retain ordinary macro synchronization at the establishing point, and use a narrowly qualified host contract at the region entry. Do not elide on a speculative static fact that ignores runtime observation hooks. A host capability must be explicit, mode-specific, and invalidatable; do not silently extend an existing ABI or infer it from a function pointer.

## Refusal and fallback

Keep one reusable outlined sync-then-continue path per compatible helper/region shape, preserving the original null checks, captured pointer behavior, callback invocation, failure status and exact guest PC. The fallback must run at every original required observation point; never coalesce opaque callbacks, retry a committed effect, or replace multiple required calls with one. If a fact is killed, re-establish only by the original sync path plus a newly proven contract. Default strict/V5/current aggressive behavior unchanged. New behavior is explicit opt-in until combined acceptance.

## Qualification and measurements

Compare baseline and candidate actual emitted modules for straight-line chains, joins, alternate entries, backedges, delay slots and boundary exits. Include idle with m_running normalization, active/pending micro, different sync modes, CMSAR/start/control changes, failed/missing/replaced callback/state, opaque callbacks mutating state or external counters, observation/trace installation, memory/device effects and VU1/event scheduling. Require exact defined CPU/VU0 state, timing/ordering contract, guest exit/PC/reason and required callback trace. For qualified no-effect calls, compare traces modulo only the explicitly admitted omitted invocations; all other calls and side effects remain identical. Record omitted versus executed calls and rejection reasons; include baseline/candidate helper counts, code size, native instruction counts and guard overhead. A6.20 must measure real retail callback counts and frame throughput with the parent host contract enabled. No default selection, claimed purity, or throughput gain until proven.

## Implementation order

1. Inventory actual emitted sync sites, modes and parent callback/observer contracts; classify CFG fact kills and existing cold failure paths.
2. Add conservative fact propagation and explicit capability design, with no elision on unknown entries.
3. Qualify one mode and region family; add outlined fallback, emitted IR tests and runtime differential.
4. Measure guard amortization and dynamic callback reductions; expand only on evidence. Keep FMA, numerical policy, residency and cache changes in their own batches.
