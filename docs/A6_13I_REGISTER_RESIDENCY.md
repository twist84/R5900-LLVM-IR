# A6.13i.1 — Architectural state traffic inventory

Baseline: `99dbff00ba0e8d64d11c2fef1b03739a44b51e84`, tree `50a8ebe68cd1f0873016507668eaa870c721a132`.
[Production CI 48596454961](https://github.com/twist84/R5900-LLVM-IR/actions/runs/48596454961) passed all nine jobs, including the preceding SQ/SQC2 outlining change. This inventory is a source audit, not a new emitted-module benchmark or a change in native admission.

## EE COP1

| Source | Current behavior | Candidate boundary |
| --- | --- | --- |
| module_builder.h, module_builder_registers.cpp:80–138 | Raw i32 FPR SSA map; backing slots loaded as i64 then truncated, and stored as zero-extended i64. ACC bits and overflow predicate are separate cached values. | Preserve the full-width write and both ACC values. Do not narrow the architectural store. |
| module_builder_instruction.cpp:445–459 | Valid S/W-format COP1 outside delay slots uses the write-through cache. Pilot bit 1 also admits MTC1 and MFC1 except MFC1 to GPR V0. Other instructions clear the cache. | Retain the existing predicate until observation and alias behavior have been proven. |
| module_builder_instruction.cpp:1592–1608 | LWC1 and SWC1 use guarded scalar memory access; SWC1 reads the FPR before store observation. | Do not keep prior state across a memory callback. A possible later candidate seeds a new value only after the completed LWC1 load/write. SWC1 must preserve source capture and trace order. |
| module_builder_instruction.cpp:1630–1740, 1776–2067 | FCSR is independently loaded/updated. There are 12 lexical fcsr_ptr() call sites: two read-only (CFC1/BC1), one direct CTC1 write, nine read-modify-write sites (including the shared FCC updater). | Consider write-through raw FCSR SSA first, not deferred architectural flag publication. Lexical sites are not dynamic traffic counts. |
| module_builder_instruction.cpp:1957–1981 | MAC already consumes cached ACC bits and overflow predicate when available, otherwise loads each once. | Do not duplicate the mechanism. Check mixed producer/consumer chains rather than single MAC instructions. |
| module_builder_registers.cpp:338–347, module_builder_block.cpp | reset_tracking clears COP1 alongside GPR/MMI; six lexical reset calls occur in block emission, including control-flow handling. | No cross-entry, cross-block or delay-slot SSA reuse without dominance and observation proof. |

### Observation boundary

The instruction emitter selects the COP1 tracking state before emitting the normal instruction counter. The counter in module_builder.cpp:321–347 calls the observation gate; the gate can invoke an installed timing observer with an opaque user context (lines 212–226, 249–270). Separately, GPR V0 writes can invoke a register observer (module_builder_registers.cpp:208–259). Existing scalar ALU batching explicitly excludes COP, memory, delay slots and V0 destinations (module_builder_block.cpp:26–65).

Do not infer that an internal IR helper is pure merely because it has no external import or explicit CPU argument. The existing COP1 cache behavior is baseline evidence, not a proof that its scope can be widened. Before extending FCSR or FPR reuse, audit the timing observer contract and test a callback that changes an accessible backing field through its user context. If mutation is permitted, the observed arm must reload state or invalidate the affected values; the unobserved arm may retain them only when dominance and aliasing are demonstrated. Do not batch COP1 accounting as part of this change. Keep every architectural write at its original point in the first candidate.

## VU0

The FMAC helper in src/llvm/ee_vu0_macro_ir.h:175–215 calls synchronization before reading VF sources, ACC, Q/I and flags. The VF reader returns hardwired VF0 and otherwise reads the CPU backing array. Existing specialization (lines 680–732) uses equality facts for FS/FT/FD to eliminate duplicate reads within the synchronized operation, and specializes lane masks. These facts do not extend across another instruction or callback.

The current synchronization helper captures a state pointer before invoking its callback and returns that pointer on success (lines 69–95); this is a description of this helper, not a new state-pointer stability contract. Do not generalize this to indexed-memory/control transfer paths or change synchronization semantics in a residency batch.

Prefer a matched post-sync experiment for full-mask or ACC-only operations: determine whether native optimization already eliminates old-destination, unused ACC, Q/I or flag loads after specialization. Do not assume the generic template's lexical loads survive O3. Preserve partial masks, VF0, Q pending rejection, ACC overflow latch, and failure PC/reason. No inter-instruction VF/ACC cache is proposed.

## VU1

src/runtime/ee_vu1_ir.cpp already implements scalar-lane and packed VF/ACC caches. The pair-entry path (lines 349–354) clears both because each pair may be a dispatcher target. vf_vector()/acc_vector() can assemble known lanes, and merge_cached_vector() preserves a dominating full vector after partial writes under pilot bit 1. Full/partial writeback and ACC latch publication remain separate (lines 1420–1548). Dynamic execution and the existing pilot use local vector storage; initialize_dynamic_vectors()/flush_dynamic_vectors() handle backing state (lines 1149–1229). There are separate flush sites in dynamic and static emission.

Do not introduce a second residency implementation, propagate a previous pair's raw SSA into an arbitrary dispatcher entry, or remove backing flushes. First compare existing pilot on/off for full and partial masks and repeated upper/lower dependencies; distinguish local alloca promotion from actual backing-buffer traffic. Preserve lower-before-upper commit, Q/P readiness, delayed VI publication, kick/EFU callback behavior, entry/resume and all exit paths. Include spill/stack measurements: initializing every accessed vector and flushing every statically written vector can increase entry/exit cost even when the hot pair body gets smaller.

## Ordered follow-up qualification

1. A6.13i.2: prove the observation contract and compare existing COP1 cache with a narrowly scoped write-through FCSR candidate; include repeated ACC/FPR arithmetic, CFC1/CTC1, V0 trace, LWC1/SWC1, branch/delay slots and observer mutation. Use observed/unobserved arms with identical initial state, accounting and exact final architectural state. Reject any stale-cache result or hot-path regression without a compensating measured benefit.
2. A6.13i.3: measure VU0 post-sync specialization before further edits. Include equal operands, all masks, VF0, ACC destination/source, callback state mutation/replacement where supported, pending Q and failed synchronization.
3. A6.13i.4: compare the VU1 existing pilot with the default for straight-line and alternate-entry microprograms; then select a local improvement only if native evidence warrants it. Cover upper/lower dependencies, partial writes, zero registers, ACC flags, callbacks and branch joins.
4. A6.13i.5: retain matched O0/O3 objects and disassembly for x86-64 and x86-64-v3, defined symbol bytes, executable text, load/store and stack/spill counts and differential counts; separate native instruction-chain results from standalone wrappers and retail results. Compare actual production-emitted modules before selection.

## Status

Inventory only: no production source, ABI, arithmetic policy, workflow or parent submodule changes. No new compilation, native instruction count, differential execution or throughput claim. The source-level site counts above were checked against the baseline file contents. Existing production qualification is not new qualification of a prospective residency candidate.

## A6.13i.2a — Guarded FCSR write-through candidate (rejected)

The declaration in include/ee/ee_runtime.h:246–252 describes the timing observer as "Pure observation only"; it cannot enable hardware timing and false latches a host-side failure. This is not an LLVM memory-effect annotation. The emitter passes an opaque user pointer to the callback, and the existing observer test explicitly permits installing a trace during observation. No general mutation of architectural FCSR is promised by this interface. Nevertheless, the exploratory candidate conservatively reloads after any observer/trace publication, including a callback that mutates FCSR through its user context as an adversarial stress case. No assumption about CPU-state aliasing or widening of the current FPR/ACC cache is made.

Candidate: have a modeled instruction counter report whether it entered its publication arm. Keep the previous raw FCSR in SSA, reload after publication, and write through at every original update. First read always uses backing state. Baseline reloads before every update. This is a standalone C transcription of the counter gate and representative flag transformations, not a new production IR helper or an architectural execution test. The model's trace and rejection fields are simplified; observer disable, failure-latch mutation, trace installation, trace-only, prefailed observer, null runtime and ordinary runtime with no observer are covered.

Reproduce on Linux x86-64 with Clang 17, GNU nm and objdump:
`python tools/probe_cop1_fcsr_residency.py`.
The script compiles four objects and four shared libraries with warnings as errors, comparing 2/4/8/16 unrolled update chains, both O0/O3 and x86-64/x86-64-v3, 128 seeded initial states for each of eight modes. 16,384 matched comparisons passed (32,768 wrapper calls), comparing the miniature state bytes, counters, trace, failed latch and callback presence. It does not execute production FPR arithmetic, branch/delay slots, CFC1/CTC1, V0 trace or memory operations.

Measured wrapper symbol instruction counts / bytes (excluding shared helpers and alignment padding):

| Target | Opt | Updates | Baseline | Candidate |
| --- | --- | ---: | ---: | ---: |
| x86-64 | O0 | 2 | 32 / 106 | 39 / 126 |
| x86-64 | O0 | 4 | 56 / 196 | 75 / 248 |
| x86-64 | O0 | 8 | 104 / 376 | 147 / 492 |
| x86-64 | O0 | 16 | 200 / 736 | 291 / 980 |
| x86-64 | O3 | 2 | 61 / 185 | 61 / 185 |
| x86-64 | O3 | 4 | 127 / 451 | 133 / 478 |
| x86-64 | O3 | 8 | 215 / 807 | 240 / 866 |
| x86-64 | O3 | 16 | 431 / 1629 | 461 / 1709 |
| x86-64-v3 | O0 | 2 | 32 / 106 | 39 / 126 |
| x86-64-v3 | O0 | 4 | 56 / 196 | 75 / 248 |
| x86-64-v3 | O0 | 8 | 104 / 376 | 147 / 492 |
| x86-64-v3 | O0 | 16 | 200 / 736 | 291 / 980 |
| x86-64-v3 | O3 | 2 | 61 / 185 | 61 / 185 |
| x86-64-v3 | O3 | 4 | 120 / 436 | 134 / 487 |
| x86-64-v3 | O3 | 8 | 201 / 785 | 242 / 906 |
| x86-64-v3 | O3 | 16 | 396 / 1574 | 466 / 1824 |

Reject this guarded FCSR SSA form: larger chains grew at both optimisation levels, and no compensating hot-path throughput measurement was established. No production FCSR cache, count return ABI, observation change or policy change selected. These are static wrapper sizes, not total executable size, dynamic loads, spill counts, or retail results. Production compilation and differential qualification of a future candidate remain outstanding.

Next A6.13i.2b: investigate a single observation-free chain guard or another lower-cost local residency strategy, without batching guest instruction counting or weakening state publication. If no native benefit is demonstrated, retain the existing COP1 mechanism and proceed to VU0.

## A6.13i.2b — Single observation-free chain guard (not selected)

Compare one entry guard for a chain of 2/4/8/16 representative flag updates. The unobserved path keeps FCSR in a local value; the observed/trace path forwards to the complete original per-instruction baseline. The model assumes distinct state/runtime objects, no concurrent mutation, no intermediate external callbacks in the unobserved arm, and no entry into the middle of a chain. These are model constraints, not a production runtime contract. The source retains per-instruction counter increments (volatile counters in both arms to prevent compiler aggregation) and source-level write-through FCSR assignments. Volatile counters intentionally differ from production; neither native store retention nor dynamic path lengths are asserted from the static counts.

Standalone reproducible experiment: `python tools/probe_cop1_chain_guard.py`. Clang 17.0.0, Linux x86-64, four objects and four corresponding shared libraries, warnings as errors. Eight modes include null runtime, ordinary unobserved runtime, observer mutation of both FCSR and current FPR, observer removal, failed latch, installation of trace, trace-only and prefailed observer. 16,384 comparisons passed, checking modeled architectural bytes, counts, trace, failure latch and observer presence. No production arithmetic or full architectural execution is exercised.

Both target flags gave identical symbol instruction counts / bytes in this experiment. Candidate entry includes the guard and fast body, but not the retained baseline called on the observed path. Combined counts include both symbols, excluding common publication helpers and alignment padding.

| Opt | Updates | Original | Candidate entry | Combined |
| --- | ---: | ---: | ---: | ---: |
| O0 | 2 | 32 / 106 | 61 / 212 | 93 / 318 |
| O0 | 4 | 56 / 196 | 99 / 350 | 155 / 546 |
| O0 | 8 | 104 / 376 | 175 / 626 | 279 / 1002 |
| O0 | 16 | 200 / 736 | 327 / 1178 | 527 / 1914 |
| O3 | 2 | 57 / 167 | 32 / 102 | 89 / 269 |
| O3 | 4 | 106 / 367 | 53 / 170 | 159 / 537 |
| O3 | 8 | 173 / 623 | 80 / 254 | 253 / 877 |
| O3 | 16 | 334 / 1223 | 175 / 570 | 509 / 1793 |

The O3 candidate entry symbol is smaller, but the combined 16-update footprint grows from 1223 to 1793 bytes (+46.6%). O0 combined size also grows. These are matched measurements within this experiment, not directly comparable to i.2a (different counter model). There is no measured throughput, spill, dynamic load/store, total linked text or retail benefit to justify promoting this candidate. Keep the existing COP1 implementation unchanged; record the candidate as a possible future profile-guided experiment rather than duplicate observed code in production. No arithmetic policy, runtime ABI, workflow or parent change. Next A6.13i.3: measure post-sync VU0 operand acquisition and specialization, retaining the existing synchronization boundary.

## A6.13i.3 — Post-synchronization VU0 operand acquisition (not selected)

The existing emitter specializes kind/source/mask/ACC destination and broadcast lane; its optional equality specialization reuses FS/FT/FD only after synchronization. Test explicit pruning of unused ACC, Q/I and old-destination reads and scalar Z broadcast acquisition against a template with the original unconditional source acquisitions. No new cross-instruction caching or synchronization change.

Standalone C++23 probe: `python tools/probe_vu0_operand_acquisition.py`. Clang 17, Linux, O0/O3 and x86-64/x86-64-v3, four objects and four shared libraries, warnings as errors. Both wrappers force inline the modeled acquisition/merge operation so O0 symbol sizes include the body. The probe deliberately uses wrapping unsigned integer vector addition in place of guest FMAC; it does not model MAC/STATUS/CLIP, ACC overflow latch or the complete native VU ABI. The callback mutates VF/ACC and Q before acquisition; separate and aliased CPU/VU objects, null runtime, missing state/callback, failed sync, pending Q and ordinary success are covered. The model captures the state pointer before synchronization and does not exercise pointer replacement. It compares nine source/mask/ACC configurations and FS/FT/FD combinations from {0,1,2,31}, including zero and aliasing, with seven runtime modes at each compilation configuration. 16,128 matched comparisons passed (32,256 wrapper calls), comparing return status, both modeled state buffers and callback count.

O3 defined wrapper instructions / bytes (common synchronization callback excluded):

| Configuration | x86-64 baseline | candidate | x86-64-v3 baseline | candidate |
| --- | ---: | ---: | ---: | ---: |
| full vector | 49 / 146 | 49 / 146 | 49 / 146 | 49 / 146 |
| partial vector | 52 / 169 | 52 / 169 | 50 / 157 | 50 / 157 |
| full broadcast | 50 / 155 | 57 / 168 | 50 / 155 | 57 / 168 |
| partial broadcast | 53 / 174 | 60 / 191 | 51 / 166 | 58 / 179 |
| full Q | 50 / 154 | 50 / 154 | 49 / 149 | 49 / 149 |
| partial I | 53 / 169 | 53 / 169 | 50 / 152 | 50 / 152 |
| full ACC | 45 / 132 | 45 / 132 | 45 / 132 | 45 / 132 |
| partial ACC | 51 / 172 | 57 / 185 | 49 / 160 | 55 / 177 |
| empty mask | 22 / 57 | 22 / 57 | 22 / 57 | 22 / 57 |

All O0 modeled wrappers shrink. Representative x86-64 O0 full-vector 120/542 -> 94/411, full-Q 128/589 -> 86/378, full-broadcast 126/584 -> 92/398. x86-64-v3 full-Q 127/592 -> 85/381. At O3, six of nine configurations have unchanged size and three broadcast configurations grow, so explicit pruning is not selected absent a measured compensating benefit. The modeled compiler already removes most unused acquisitions; these are static wrapper measurements, not evidence of actual production load counts or hot-path speed. No production emitter, arithmetic policy, runtime ABI, workflow or parent change. Full FMAC/flag/observer qualification and retail performance remain outside this probe. Next A6.13i.4: measure existing VU1 partial-vector residency and assess pair-boundary/local storage costs.

## A6.13i.4 — VU1 local storage residency cost (model)

Source audit: local_vectors() is true for dynamic execution regardless of pilot bit 1, or for static execution with bit 1. Dynamic done and fail both flush written vectors; failed staged state is discarded by the caller. Static finish flushes and initializes local vectors when bit 1 is set. Pair-entry SSA invalidation is retained. Do not confuse the dynamic comparison against direct backing accesses with a production pilot-off/on toggle: dynamic mode already uses local storage in both arms.

Standalone probe: `python tools/probe_vu1_residency.py`. Compare direct backing writes with initialization of three local VF vectors and ACC followed by flushing all four at return. The eight-pair integer-vector model uses repeated source/destination chains, full/partial lane writes, lower-before-upper commit, fixed/alternate entry, budgets 0/1/3/8, and an optional callback using disjoint event storage with success/failure outcomes. The callback sees a scalar argument, not the backing VF buffer. The model does not implement actual VU1 instructions, arbitrary branch joins, ACC flags, Q/P readiness, VF0 reads in these workloads, kick/EFU ABI or cancellation. No new claim about production callback aliasing is made.

Clang 17 C++23, warnings as errors, four compiled objects and shared libraries. 36,864 matched comparisons passed (73,728 wrapper calls), comparing modeled state bytes, callback count/hash and return values. The static-mode entry argument is ignored by design. Counts below are defined wrapper instructions / bytes / instructions mentioning rsp or rbp (not actual spills, stack-frame size or dynamic traffic). O0 may call out-of-line pair helpers; only wrapper symbols are counted, not total linked text.

| Opt | Workload | x86-64 direct | local | x86-64-v3 direct | local |
| --- | --- | ---: | ---: | ---: | ---: |
| O0 | static full | 94/340/66 | 140/652/90 | 94/341/66 | 140/653/90 |
| O0 | static partial | 94/340/66 | 140/652/90 | 94/341/66 | 140/653/90 |
| O0 | alternate-entry full | 95/339/67 | 141/651/91 | 95/340/67 | 141/652/91 |
| O0 | alternate-entry partial | 95/339/67 | 141/651/91 | 95/340/67 | 141/652/91 |
| O3 | static full | 136/499/10 | 142/583/49 | 136/503/10 | 140/589/48 |
| O3 | static partial | 220/914/11 | 233/1040/57 | 182/752/10 | 193/874/56 |
| O3 | alternate-entry full | 273/997/8 | 309/1182/27 | 273/997/8 | 307/1183/26 |
| O3 | alternate-entry partial | 347/1414/9 | 392/1595/28 | 310/1258/9 | 353/1441/27 |

All four O3 model workloads grow in wrapper footprint and stack-reference instruction count. This does not measure production bit-1 partial-vector SSA reuse, actual backing traffic, or throughput. Do not expand local storage on this evidence, and do not disable existing dynamic storage or the opt-in pilot. Keep production unchanged. Production emitted pilot-on/off measurements and differential execution remain outstanding. Next A6.13i.5: qualification of actual emitted VU1 modules and aggregate residency evidence; avoid summing unrelated synthetic wrapper reductions.

## A6.13i.5a — Actual emitted VU1 qualification gate

Add a development-only driver, tests/tools/qualify_vu1_residency.py, to the existing strict CI build. It invokes the real ee_vu1_ir_fixture for normal, stores, acc and acc-branches with bit 1 disabled/enabled. For dynamic acc-branches, both arms already use local vector storage, so this is a pilot comparison, not a backing-versus-local comparison. The driver requires the normal-cache reuse marker and checks both fixture interpreter outputs are identical. It retains eight emitted IR files, interpreter state dumps, 32 native ELF objects (O0/O3 and x86-64/v3), disassembly, section listings, per-object .text sizes and static instruction, branch, call, SIMD and stack-register-reference counts, plus the actual ee_vu1_program symbol size and IR hash. Counts are static object metrics, not dynamic memory traffic, spills, hot-path throughput or total linked executable size.

The existing strict interpreter differential test is run over all eight variants, providing 16 planned JIT fixture executions (plus its existing arithmetic helper comparisons), exact state including 16 KiB data, ACC, flags and control state. The existing test and CI coverage are not replaced. The output is retained inside strict-combined-arithmetic/residency by the existing artifact step; no new workflow jobs or runtime dependencies.

Local validation: Python syntax compilation succeeded; the measurement helper was exercised with a tiny synthetic ELF function at all four compiler configurations, obtaining a 7-byte guest symbol and four decoded instructions each time with the existing metric parser transcribed locally. This validates only the measurement plumbing. The repository cannot be cloned in the local environment (DNS/network unavailable), so actual production fixture compilation, measurements and execution are outstanding until this queued commit runs in CI. Do not claim completion of the full residency qualification from this batch. No production source, runtime ABI, arithmetic identity or parent change. Next A6.13i.5b: retrieve actual results, evaluate matched pilot differences and then close residency or fix failures before A6.13j. No production residency extension has been selected by the standalone experiments.

## A6.13i.5b — Retrieved production VU1 pilot qualification

CI run 48602506174 at 118365250581b8747f95a64eba166474c818edd6 passed; strict-combined-arithmetic artifact 16432661601, archive SHA-256 c00690e9ef400f56d3eee6bf6db628cfc3b9a386eb950b9306bd1f5742ea8d9d. residency/results.json reports passed, 32 measured objects and 16 fixture differential executions. Ubuntu Clang 21.1.8. The four-module totals below are matched within each compiler configuration, not retail or aggregate EE/VU0 performance.

| Target | Opt | Default text bytes | Pilot text bytes | Default instructions | Pilot instructions | Default stack references | Pilot stack references |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| x86-64 | O0 | 424833 | 427631 | 82693 | 83124 | 17310 | 17538 |
| x86-64 | O3 | 293261 | 292596 | 60827 | 60571 | 4616 | 4714 |
| x86-64-v3 | O0 | 296985 | 300218 | 54093 | 54539 | 14228 | 14521 |
| x86-64-v3 | O3 | 192493 | 192240 | 38357 | 38118 | 6419 | 6542 |

O3 v3 normal 6293 -> 6427 bytes, stores 7334 -> 7497, ACC 65303 -> 64753, ACC-branches 113563 -> 113563. O3 total text shrinks slightly, stack references increase; these are static counts, not spill or throughput measurements. Leave existing VU1 bit-1 pilot opt-in and do not extend residency on these results. COP1 and VU0 investigations remain model-only with no accepted new production residency change, so no combined production reduction or speedup is claimed. The measured VU1 fixture qualification is complete; retail performance and production COP1/VU0 qualification of any future candidate are outstanding. Continue A6.13j.
