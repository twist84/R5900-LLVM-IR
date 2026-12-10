# A6.19.1 — Native VU1 execution region and compiled-entry inventory

Source reviewed at published `90627940224d37e7eb388e59113e5c39eaa305ce`; documentation queue base `41cd26ad575e2eacbdccde9cd3225facd22987e2`. Prior A6.18 closure identifies no new repeated unoutlined fallback in the sampled modules. Exact published CI run 48655337809 passed 9/9. This batch is an inventory and bounded candidate selection, not a new lowering, dynamic profile, or performance result.

## Existing execution model

| Source (published revision) | Current implementation | Consequence |
| --- | --- | --- |
| src/runtime/ee_vu1_ir.h:13–34; ee_vu1_ir.cpp:2396–2507 | Straight-line lift first; dynamic lift only if straight-line lift refuses. Dynamic modules describe the entire admitted invocation, not individually callable guest blocks. | Do not add a second whole-program compiler or claim straight-line fusion is new. |
| ee_vu1_ir.cpp:2520–2675 | Bounded discovery of (PC, delayed NPC, ending); up to 16384 states; direct and alternate successors; link continuations and incomplete/indirect paths. | A byte-PC-only predecessor proof is insufficient unless incoming states and termination are accounted for. |
| ee_vu1_ir.cpp:290–312, 315–475, 2890–2922 | Known entry jumps directly to its pair; proven single successors branch directly; proven two-target edges select using the incoming delayed NPC; incomplete and indirect edges retain the exact reached-PC switch and fail guard. | Replacing all switch dispatch with direct chaining would duplicate existing work. Do not count unreachable dispatcher code as dynamic overhead. |
| ee_vu1_ir.cpp:320–426 | Each dynamic pair owns budget check, step increment, readiness, scalar retirement, flag time, upper/lower emission and readiness publication. | Keep these in original order, including delay pairs and wrapped PCs. |
| ee_vu1_ir.cpp:349–354, 1158–1190, 1385–1480, 1528–1575 | Dynamic VF/ACC uses nonescaping local allocas to permit SROA/mem2reg, but emitter clears its VF lane/vector and ACC caches at each pair. Existing stores and partial-vector cache update semantics are distinct from residency. | A single-predecessor region may permit explicit cross-pair SSA forwarding, but LLVM may already produce equivalent code. Measure before enabling anything. |

## Existing compiled entries and identity

- ee_vu1_aot.h:29–45, 91–125, 168–175: static export table, per-PC vectors of registered programs, owned byte/range records, native function pointers and library handles. This already reuses compiled code across invocations; it is not a per-launch compiler. Runtime memo shadow records input/output evidence only; it is not a compiled-code cache.
- ee_vu1_ir.cpp:2925–2970: emitted metadata includes ABI, entry, steps, cycles and next PC; straight-line code embeds ordered wrapped bytes, dynamic code embeds a full rotated image.
- ee_vu1_aot.cpp:258–383: validate all pending exports before registration, re-lift embedded code and validate step/cycle/next-PC metadata. Derive dynamic exact reached-byte ranges with adjacent coalescing and wrap handling. FNV-1a code identity is based on embedded bytes and is deliberately not native binary identity.
- ee_vu1_aot.cpp:645–837: canonical VI0/VF0 and initialized state required. Each candidate must pass exact wrapped bytes (straight-line) or exact reached ranges (dynamic), plus optional expected hash. First matching candidate executes. Native rejection breaks the scan, restores PATH1 suffix and discards staged state/data; accepted result validates step/cycle/PC/constant-register constraints before publication. Do not retry a different candidate after native refusal or make hash equality sufficient.
- ee_vu1_aot.cpp:170–177: dynamic library handles are closed by backend destruction. Static table callers own their code lifetime. No eviction or executable replacement is introduced.
- tools/build_vu1_aot.py:142–238 and tools/export_hot_vu1_ir.py:22–153: capture, IR, object and library digest evidence and packaged export tables already exist in development tooling. These are artifact provenance, not a new in-process JIT cache.
- ee_vif1.cpp:134, 649–685, 1272–1303, 1927–1929: device code revision and staged transaction snapshots/commit exist; worker uses resident staged code (ee_vu1_worker.cpp:205–239). A device revision alone cannot prove the identity of an arbitrary supplied snapshot, nor is it presently part of try_run's admission contract. No parent transport or revision changes are authorised.

## First bounded superblock experiment — A6.19.2

Select explicit VF/ACC SSA forwarding across proven single-predecessor edges in dynamic programs. Start with a planning/census test and a paired IR/codegen fixture, not a new runtime ABI or new code cache.

1. Build an independent incoming-edge inventory from complete direct discovery only. Refuse indirect/incomplete graphs, ambiguous delayed NPC or E state, entry backedges, link continuations and any additional predecessor. Count distinct possible predecessor PCs and entry as a synthetic predecessor. Include wrap and terminating states, and distinguish actual nonretiring edges from unreachable next blocks.
2. For a first implementation bound regions to at most eight executed pairs, exclude cycles within a region and branch, E, Q/P, XGKICK and history observations from its interior. Treat I-bit literal data according to actual decode; no approximate decoder. Retain exact current pair admission and emit order; choose region order by execution edges, never numeric PC order. Do not depend on a value originating in an unreachable or non-dominating LLVM block.
3. Preserve all architectural stores, lane masks, ACC overflow latches, same-pair read-before-write, readiness and budget checks. Carry only VF/ACC SSA caches with proved dominance; clear at each region boundary. Retain existing local-allocation staging and exit publication. Pilot-off IR must remain unchanged. No change to existing bit-1 partial-vector policy; initially compare baseline and candidate with the same existing pilot flags. Allocate a new opt-in bit only after checking all existing masks and fixture/CLI support.
4. Existing direct edge machinery is the baseline. Compare affected direct-flow fixture, branch join, loop, alternate path, wrap, E delay, partial masks, read-before-write, indirect refusal and rollback with unchanged existing state/data/issue/callback assertions. Verify candidate dominance with LLVM compilation at O0/O3. Count eligible edges, reused values, loads/extracts in IR, actual native instructions, symbol/text bytes, calls and stack references at generic and v3. Compare guard-inclusive invocation timing with identical warm inputs and state restoration. Check affected fixtures separately and aggregate; do not sum synthetic speedups.
5. If O3 already forwards the values or stack/size/timing regress, stop this candidate. Do not promote a region merely for reducing textual IR. Consider bounded budget coalescing separately only if it preserves the exact first exhausted-pair boundary and callback sequence, or a measured residual indirect dispatch path; neither is selected yet.

Existing regression entry points: tests/smoke/ee_vu1_ir_fixture.cpp, tests/smoke/ee_vu1_aot_fixture.cpp (wrap mutation, exact-code mismatch, rejection and worker parity), tests/smoke/test_vu1_aot_runtime.py and tests/smoke/test_vu1_integer_ir_runtime.py. Reuse existing qualification artifacts and avoid duplicating full matrices.

## Cache work — deferred selection

Obtain fresh parent-side entry/identity distributions, reached-range sizes, candidate vector length, match ordinal, misses, code changes/reuse, exact guard cost, registration/compile and executable lifetime cost. The historical five entries and 98% pair concentration are not a current PR #22 profile. Existing program counters and load diagnostics are the first source; add counters only if unavailable, and only with explicit parent integration authorisation where required.

If a measured bottleneck justifies lookup acceleration, preserve first-match precedence even with overlapping ranges, expected hash filtering, byte comparisons and native refusal semantics. Keep immutable entry identity bound to entry PC, exact admitted code, policy, ABI, emitter/generation, target features and executable owner. Do not skip exact admission on a hash hit. Do not introduce JIT allocation/eviction or reuse based on snapshot address/revision without an audited ownership and invalidation contract. Existing VU0 cache remains deferred pending its own workload evidence.

## Disposition

A6.19.1 complete as source inventory only. A6.19.2 will qualify the region proof and assess actual codegen before production selection. No compilation, runtime tests, new native execution mode, default change, ABI change, or parent change in this batch.

## A6.19.2a — Bounded region planning proof

Add a standalone region planner taking complete direct-flow graph facts: reached byte-PC nodes, terminal-only nodes, caller-classified barriers, direct/alternate successors and invocation entry. Validate all targets and single-entry reachability, including disconnected cycles; count distinct incoming arcs even from barriers and add the synthetic invocation edge. Only unconditional single-successor edges into nonbarrier, nonterminal, nonentry nodes with exactly one predecessor may forward. Traverse execution-order chains, split at eight pairs, refuse residual cycles and return empty invalid plan on malformed/incomplete graph. A join can head a new region but cannot consume an incoming SSA value. No numeric-PC ordering assumption.

Existing pipeline smoke invokes a separate backward predecessor-scan oracle: 293 planned graph comparisons including 24 chain lengths, wrap, diamond, join, backedge, barrier, incomplete graph, malformed and absent targets, disconnected cycle, self-loop, repeated identical arc, malformed terminal and invalid entry, plus 256 deterministic reachable graphs. Oracle walks backward to a boundary and derives depth modulo eight, independently of the candidate's forward chain construction. Verify all predecessor/depth entries and invalid plans, with explicit split/wrap/join controls. No new CI job.

This is graph-level qualification only. No decoder classification, production lifter integration, emitted SSA forwarding, native codegen, performance claim or new ABI. Next A6.19.2b consumes actual decoded discovery facts and verifies graph/observation barriers before emitter use. Hosted build/run pending.

## A6.19.2b — Actual decoded region admission

Expose a diagnostic-only region plan in the existing C++ lifter admission report, computed only when a caller requests diagnostics and dynamic emission has succeeded. Reuse the existing reached PC/NPC/E graph and direct/alternate edges. Terminal-only pairs are separate; ambiguous NPC/E nodes, branches and actual discovered delay successors, link continuations, E pairs and unsupported region vocabulary are barriers. Refuse any incomplete, indirect or link-bearing graph for this first experiment. The narrow whitelist is ordinary/special vector ADD/MADD/MUL/SUB/MSUB and NOP with exact lower NOP or I-bit literal; no Q/I arithmetic, lower memory, scalar pipeline, flag/history or callback operations. Literal I is not decoded as a lower instruction. The whitelist is additional conservative filtering, not a replacement for production emit validation.

Extend the existing pipeline smoke with 14 planned decoded lifter cases (ordinary chain, branch-looking I literal, five lower observation/scalar cases, Q upper, wrap, direct branch delay, conditional ambiguous NPC/join, indirect/link refusal, straight-line and unsupported). Each compares diagnostic-enabled IR byte-for-byte against the ordinary lifter, and checks selected boundaries. No production SSA forwarding, guest entry ABI change or additional CI job. Source-reviewed only; no fresh compiled or executed evidence. The graph proof is not yet an LLVM dominance proof: the emitter still creates dispatcher and terminal next blocks, including statically unreachable edges. A6.19.2c must account for actual IR predecessors and emission order before carrying SSA values; otherwise refuse the affected regions.

## A6.19.2c — Isolated emitted SSA forwarding

Internal bit 8192, isolated from other register pilots, scalar readiness and all Q/P-bearing dynamic graphs. The production CLI mask range remains unchanged. Reuse the decoded graph plan. Valid region interiors have exactly one proven direct predecessor; exclude them from the fallback switch, retaining every region head and the original fail guard. Even statically unreachable terminal next blocks can dispatch only to heads. Emit regions in execution-edge order, including wrap, and verify coverage before changing emission. Retain the four existing VF/ACC caches only at region interiors; all other pairs reset them as before. Architectural stores, per-pair budgets, readiness, retirement, failure and publication remain unchanged. No exported entry ABI or arithmetic-policy change.

Extend the existing strict qualification job with six matched cases: MAC history, wrapped RAW/partial/MAC chain, flags, straight-line normal, indirect branches and direct branches. Plan 48 ELF objects at generic/v3 O0/O3 and 24 MCJIT/interpreter executions. Check exact expected state, each forwarded pair's actual single LLVM incoming branch destination, pair/budget/store counts, no-change controls, wrapped forwarding and reduced vector loads. Record static native codegen metrics. Source review only; no local compilation, native execution, timing or retail gain established. A6.19.2d reviews actual hosted measurements and considers timing and AOT rollback qualification only if O3 results justify continuation.

## A6.19.2c.1 — Pre-publication fixture review

Correct the wrapped fixture's use of the upper encoder before its local declaration. Move the unchanged encoder above the first use. Existing direct-branches fixture includes BAL; it is a link-bearing refusal control, not positive superblock evidence. Require its pilot output to be byte-identical, alongside normal and indirect branches.

Add a link-free conditional loop to the existing matched fixture. Its loop head has initial and backedge predecessors, so it starts a fresh region; the following dependent VF and full/partial ACC operations exercise forwarding on every iteration. Preserve previous-VI branch semantics and existing full interpreter/native comparison. Check at least four forwarded pairs and fewer vector loads in this fixture. Extend structural census to require identical reached pair-PC sets, unique pair labels and adjacency of each actual predecessor in emission order; retain existing single incoming edge, budget and store checks. Save partial results after each matched pair for diagnosis.

Seven matched cases now plan 56 native objects and 28 O0/O3 MCJIT differential executions (replacing the prior 48/24 plan, no new job). No change to production lowering, defaults, ABI or parent. This is source review and a test-fixture correction, not evidence of native correctness or profitability. The exact queued revision still needs hosted compilation and execution before A6.19.2d selection.

## A6.19.2d — Hosted qualification and disposition

Published HEAD `8bab324ea26b8d35d67a195a6beb28e2622c4e18`, tree `6d580236e263c6d03a115d1b8f86775a8971652c`: exact-head [run 48662474358 (#318)](https://github.com/twist84/R5900-LLVM-IR/actions/runs/48662474358) completed successfully, all nine jobs passed. Existing pipeline CTest passed (293 graph and 14 decoded cases required by its fixture assertions). Strict combined artifact 16463968062, region-ssa/results.json, status passed; 28 MCJIT/interpreter differential executions and 56 native objects. All 14 emitted IR files' SHA-256 values match the report; all 56 expected object paths present. Full-state differential completion marker verified. No object hashes were recorded by the qualification script; byte comparisons below use the actual downloaded objects.

| Case | Forwarded boundaries | Baseline vector loads | Pilot vector loads |
| --- | ---: | ---: | ---: |
| MAC history | 22 | 124 | 111 |
| Wrapped | 25 | 133 | 115 |
| Link-free loop | 8 | 88 | 75 |
| Flags | 4 | 75 | 70 |
| Normal | 0 | 0 | 0 |
| Indirect branches | 0 | 53 | 53 |
| Direct branches with BAL | 0 | 53 | 53 |
| Total | 59 | 526 | 477 |

All matched emitted dynamic pair counts (641 total), pair budgets (641 total) and IR stores (6946 total) unchanged. Three refusal/straight-line controls retain identical IR. Static suite sums, baseline → pilot:

| Host / opt | Instructions | Guest symbol bytes | Stack references |
| --- | --- | --- | --- |
| x86-64 O0 | 69992 → 70054 | 323886 → 324302 | 19521 → 19559 |
| x86-64-v3 O0 | 57210 → 57260 | 274935 → 275365 | 18777 → 18815 |
| x86-64 O3 | 27376 → 27376 | 120980 → 120980 | 2690 → 2690 |
| x86-64-v3 O3 | 18073 → 18073 | 82620 → 82620 | 3356 → 3356 |

O3 aggregate text bytes unchanged (133204 generic, 90508 v3), as are reported branches, calls and SIMD instruction counts. Independently compared actual ELF executable sections for every matched O3 pair: 14/14 byte-identical. All allocated and relocation section contents also match in those 14 pairs. Entire object files are not byte-identical; do not confuse section comparison with complete binary identity. O0 executable section differences occur in the four affected cases per target, with aggregate instruction/size/stack regressions. The emitted-IR load reduction is not an O3 native reduction.

**Disposition: qualified, not selected.** LLVM's existing optimization already produces equivalent native code for this sample. Keep pilot 8192 internal and off; no further SSA forwarding expansion, production CLI exposure, timing matrix or AOT rollback pilot required on this evidence. Do not claim retail speedup or universal equivalence for untested workloads/compilers. Keep the proof and fixture as evidence; remove the repeated standalone region matrix in a later explicitly scoped cleanup if desired, preserving regression coverage. No new runtime changes in this batch.

A6.19 closed for explicit superblock forwarding. New compiled-entry cache remains deferred: existing compiled entries are already reused; obtain actual parent workload candidate/miss/reuse distributions and guard/registration cost before selecting cache work. Next A6.20 is matched parent-side combined retail qualification, requiring explicit parent integration authorization, exact revision/policy/artifact provenance and matched gameplay input/stop conditions. Parent PR #211 remains untouched at `484515480be9d37f88a0c3def2b26131dd1d9d2c`. No runtime measurement or new parent evidence obtained here.
