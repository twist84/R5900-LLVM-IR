# A6.14–A6.20 — Systematic native lowering roadmap

Baseline: [PR #22](https://github.com/twist84/R5900-LLVM-IR/pull/22), `bdc612ff0ba0e43c7f1e7e4a82936db51d8b43af`. Proposed implementation order agreed in the continuation discussion. This is a plan, not evidence that new lowering has shipped.

Objective: smaller, faster native guest execution. Keep strict and V5 as differential anchors; select performance policies only with explicit identities and qualified target contracts. Preserve architectural state and guest entry/resume, integer semantics, callbacks, DMA/IRQ ordering, VU1 publication/cancellation, and guest-visible synchronization. Cycle-exact hardware timing is not a goal. No global fast-math or implicit change to existing policies.

## Implementation batches

| Phase | Scope | Exit evidence |
| --- | --- | --- |
| A6.13j completion | Qualify the existing full-slice adapter and profiling; inspect extended native measurements; request explicit parent host integration for retail workload coverage; select compiled-entry cache/admission only if coverage warrants it. | Guard-inclusive measurements, exact state differential, actual coverage, explicit ABI/target/lifetime requirements. |
| A6.14 | Systematic end-to-end SIMD: audit production MMI, COP2 and packed GPR/VF/ACC paths for unnecessary scalarization, extracts/inserts, duplicate loads and mask merges. Preserve memory layout, register zero, partial writes and observer semantics. Prefer target-independent vector IR and constant/vector select; use intrinsics only where justified. | Matched production IR and native objects, exact differential at all affected boundaries, smaller/faster selected paths. |
| A6.15 | Distinct opt-in host-native FP policy: packed input sanitization, native vector arithmetic, packed result sanitization, architectural flag reduction. Explicit rules for exponent-zero inputs, signed zeros, overflow, exponent-255 guest values, intermediate product sticky/latch, and numerical differences. Guarded FMA only when target and semantic admission are proven. | New policy/ABI provenance, exact refusal and control state, documented numerical envelopes, target-capable and generic objects, real improvement. |
| A6.16 | COP2 synchronization elision, separate from residency. See [admission specification](A6_16_COP2_SYNC_ADMISSION.md). | CFG and callback-effect proof, exact observable trace on retained paths, callback-count and cost reduction on admitted regions. |
| A6.17 | Architectural liveness: use CFG dominance and observation boundaries for VF/ACC, GPR/FPR and flag residency. Begin independent work alongside A6.16; defer removal of stores across synchronization until its proof is available. | Real emitted chain differential, backing-store and spill measurements; preserve exit, callback, alternate-entry, Q/P and flag publication semantics. |
| A6.18 | Systematic fallback outlining: review repeated arithmetic, memory and non-elided synchronization slow paths after hot paths stabilize. Reuse existing helpers without changing callback ordering or failure PCs. | Matched object and symbol bytes, call counts, differential success; no new hot-path calls without measured benefit. |
| A6.19 | Capture-driven native microprogram compilation: extend existing VU1 capture infrastructure and incorporate VU0 where workload evidence justifies it. Exact code identity, target, policy, ABI, cache lifetime, mutation invalidation and fallback; retain entry/resume and worker cancellation. | Actual observed program coverage, safe deduplication/admission, matched replay and cache hit/fallback/compile accounting. |
| A6.20 | Combined production acceptance. | Actual emitted instruction counts and executable bytes, helper and sync invocation counts, state loads/stores and stack references, callback/barrier observations, qualification and matched retail replay. |

A6.13j and A6.14 may proceed independently where their source boundaries allow; do not delay all new work for a parent retail run. A6.15 follows packed lowering, A6.16 follows clean COP2 regions, A6.17 uses A6.16 facts only where applicable, then A6.18–20. Parent pin updates, native admission integration, and retail runs require explicit authorization. Continue the current detached-commit queue and non-force CI-gated publication workflow.

## Avoid reopening completed work

Packed min/max/abs, V8r1 reciprocal/RSQRT estimates, V9r1 native EFU and accepted selective outlining are baseline coverage. Do not repeat isolated experiments without a missing class or measured regression. A6.13i FCSR/post-sync acquisition experiments did not justify new production residency; existing VU1 bit-1 pilot remains opt-in. Treat static instruction and byte counts as measurements, not throughput or implied additive speedups.

## Host-native policy constraints

Strict and V5 remain unchanged. Specify input and result classification in raw integer bits before host floating operations; avoid host exceptional operands and undefined behavior. Signed-zero handling is per guest operation, not a blanket canonicalization. Exponent 255 may encode finite guest values and must not be silently interpreted as IEEE infinity/NaN. Preserve intermediate product flags and overflow latch even when not visible as an ordinary register. Delay flag computation or writeback only when liveness and timing contracts prove observation equivalence.

FMA requires native target capability (or separately measured correct expansion), no required intermediate product visibility, qualified cancellation/exponent domain, explicit refusal to an existing appropriate path, and production generation identity binding the target. Do not promote an emitter-host CPUID result to AOT/ORC admission. The existing FMA experiment is a starting point, not permission to enable it globally.

## Acceptance

Retain comparable strict, V5 and selected candidate modules at O0/O3 and generic/capable host targets. Measure compiled bodies and full objects, static versus dynamic counts separately, and preserve exact integer/control and within-policy state comparisons. Document permitted cross-policy FP differences rather than weakening tests. Run ps2autotests and matched Super Dragon Ball Z replay with same input, stop point, cache provenance and pacing settings. Count actual sync/helper invocations, cache hits/misses/fallbacks and compile time; separately attribute CPU/VU worker time and gameplay frames. Keep experimental defaults opt-in until explicit acceptance. Target 59.94/60 Hz, 72 Hz headroom; no predicted retail gain without measurement.
