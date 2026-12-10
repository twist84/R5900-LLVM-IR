# A6.13j.1 — Native VU0 microprogram feasibility

Source basis: f4e3ee9c1c503406575bc3661aa78df4a221dcea. This is an independent preparation batch while A6.13i.5 awaits production results. No native microprogram execution is enabled.

## Existing boundaries

| Area | VU0 | Existing VU1 IR |
| --- | --- | --- |
| Code/data size | 4 KiB each, 512 pairs; mapped memory bit 14 must not alias ordinary RAM | 16 KiB each, 2048 pairs, 1024 quadwords |
| PC | byte PC with 0xfff wrap, TPC is 9-bit slot | 0x3fff wrap and 2048-entry admission bitsets |
| Invocation | bounded scheduler slice, live EE CPU and VU0 state | whole native invocation with disjoint ABI buffers and staged commit/rollback |
| Registers | VF resides in EE CPU, VI/ACC and pending pipelines in VU0 state | VI/VF/ACC arrays, local storage, private scoreboard |
| Synchronization | E/M stops, exact catch-up budget, pending branch/VI/FMAC/CLIP/Q publication | E delay and bounded CFG; VU1 kick/P/EFU support |

Sources: include/ee/ee_runtime.h:31–33,115–176; src/runtime/ee_vu0.cpp:1630–2104,2106–2140; src/runtime/ee_vu1_ir.h:10–54; src/runtime/ee_vu1_ir.cpp:1298,2266–2290,2331–2492.

A direct call to the VU1 lifter or a padded VU1 code image is not valid VU0 admission. The masks, mapped memory, register layout, pending-pipe state, M boundary, and restart contract differ. Reuse arithmetic IR helpers and verified opcode semantics where appropriate, not the existing VU1 entry ABI or state identity.

## Read-only decode prerequisite

Add ee_vu0_peek_micro_instruction(const state*, byte_pc, out), sharing the existing fetch decoder. It observes current code bytes at an explicit wrapped, aligned address without advancing PC or executing anything. Original fetch advances only on success. Unknown opcode classification and raw I-bit lower word are unchanged. No snapshot cache or code identity is introduced. Existing fetch tests remain; new cases cover explicit wrap, unchanged PC, invalid arguments, unchanged output fields on misalignment, and modified microcode bytes.

This is a small prerequisite for conservative preflight, not a native speedup or a promise that the decoder recognizes an executable pair. The fetch implementation now delegates to the shared decoder; inspect optimized code before accepting any hot-path cost. No existing exported signature changes; one new decode entry point. Full build and tests pending hosted CI.

## Native pilot sequence

1. Establish read-only preflight for a narrow region of upper NOP and explicitly audited lower integer ops; reject all unproven flags, branches, memory, pending-pipe state and unsupported encodings. Stop at slice boundary, not arbitrary end-of-program. Code identity must be checked against actual memory before reuse.
2. Prototype native arithmetic for admitted pairs with existing scheduler in control. Preserve VI0, low-16-bit writes, VI backup/retirement, PC/TPC progression, cycle and instruction limits, M/E handling. Keep interpreter as fallback before any effects. Never restart a partially executed slice.
3. Differential comparison of full defined architectural and pending-pipe state after each bounded slice, launch, resume and termination. Include budget zero/one, wrap, malformed/unknown pair, code mutation, pending Q/FMAC/VI, E/M, branch-in-delay, VU1 mapped memory rejection. Extend scope only on measured benefit.
4. Explore shared VU1 arithmetic IR, lane/flag helpers and parameterized memory addressing after the restricted pilot passes. Do not share scheduler or ABI through unchecked layout assumptions.

No changes to parent integration, native admission, arithmetic policy, runtime scheduler, or interpreter opcode semantics. No local full compilation or timing evidence claimed.

## A6.13j.2 — Restricted IALU prefix inventory

Add a read-only bounded prefix function, not an executable native admission decision. Only exact unflagged upper NOP and canonical IADD/ISUB/IAND/IOR/IADDI/IADDIU/ISUBIU pairs qualify. Reserved/alias register fields are deliberately excluded (not a statement that the interpreter rejects these encodings). The immediate masks preserve all 5-bit signed and 15-bit unsigned payload bits. The current interpreter issues one cycle for these pairs, with zero-latency IALU scheduling; a subsequent native executor must still preserve VI0, low-halfword writes, backup and aging, TPC, cycle and issue limits. Prefix bounds are explicit cycle and pair budgets, 512-pair revolution and remaining uint64 cycle headroom. Reject inactive engine, pending E/M/branch/VI backup/IALU/Q, invalid ring indices, live VF memory issues, and any unretired upper FMAC or CLIP. No cached identity, mutation, native dispatch or scheduler modification. Reinspect bytes before any later execution. Existing fetch/execute remain authoritative. Directed tests exercise all seven operations, wrap, both budgets, overflow, pending pipeline/control state, aliases, unknown/memory/branch/flagged pairs and code mutation. Full compilation and regression execution outstanding in CI; source review only. Next A6.13j.3: lower the admitted integer operations into a native prototype, preserving per-pair backup and retirement state; measure before enabling dispatch.

## A6.13j.3 — Restricted IALU native lowering prototype

Add a development-only fixture and qualification driver, not an installed native executor. The fixture uses the real prefix inventory and read-only decoder, emits i16 add/sub/and/or, preserves the high 16 bits of each VI sidecar and ignores VI0 writes/reads. Entry requires inactive backup; the generated chain tracks known backup age/register, preserves the old low halfword across consecutive writes and refreshes the two-cycle window. Each pair updates cycle, byte PC and TPC. Existing preflight excludes control/flag/pipeline work, so no replacement scheduler or retirement logic is introduced. The resulting function is safe only for the exact admitted fixture snapshot and is not registered with the runtime or cached.

Strict CI will generate eight modules (two sequences, prefixes 1/2/4/8), compile 32 native objects/shared libraries with O0/O3 and x86-64/v3, and compare 512 native executions against real interpreter-produced state bytes (8800 bytes, initialized padding, 16 initial states per object). Includes all seven instructions, same/different destination, VI0, high halfword, two zero writes aging backup, immediate boundaries, wrap, source/destination alias and variable input registers. Retain native objects, disassembly, state samples, IR and metrics in strict-combined-arithmetic/vu0-ialu. This is development-only Linux ELF qualification; no production ABI, scheduler, policy or parent change. Native dispatch remains prohibited until code identity, entry-state and differential checks are demonstrated, and the prototype is measured. Local full build is unavailable; source review only, all execution/metrics pending CI. Next A6.13j.4: inspect native results, add guarded identity/admission and more differential boundaries only if warranted.

## A6.13j.4 — Exact code identity and entry-state revalidation

Add an explicit, bounded descriptor for up to 512 pairs. Capture exactly the requested eligible prefix without mutation, using ordered lower/upper words and the original byte PC (including wrap). The guard reruns the real preflight against current state and remaining cycle/pair budgets and compares every captured word; it rejects changed yet individually eligible opcodes, wrong entry PC, invalid descriptor sizes and matching but ineligible code. Unrelated memory edits and changing eligible input VI values/cycles do not invalidate the identity. This is an exact comparison, not a collision-prone hash or a full native cache key. Capture/validation require disjoint output/state and exclusive ownership; no scheduler callback or concurrent code mutation may intervene before a future native call. The descriptor is separate from architectural state and adds no existing ABI layout changes.

The development fixture now captures and validates the descriptor at lift time and checks decoded words against it. No compiled entry is installed or invoked by the scheduler; the Python differential still executes only its own known snapshots. The new directed runtime tests cover wrap, exact lower/upper bytes, first/last changed words, restoration, unrelated edits, alternate PC, budgets, pending state, overflow, malformed identity, forged ineligible code and null arguments. This is a correctness-first guard that repeats decode and code reads; actual guard cost is unmeasured, so no production cache or speedup is claimed. Local full compilation remains unavailable. CI must validate both queued batches before promotion; native emitter results from j.3 are not yet available. Next: inspect prototype/guard qualification, measure entry guard amortization and evaluate scheduler integration boundaries before any dispatch.

## A6.13j.5 — One-pass code identity guard

Share the unchanged entry-state readiness checks between decoded preflight and the identity guard. Validation now checks both exact words and the restricted raw encoding in one traversal, without decoding unused instruction fields or rereading the prefix. The original decoded preflight stays authoritative for capture and serves as an independent oracle for the raw classifier. The explicit primary/secondary selectors and reserved-field masks mirror its seven canonical lower integer operations; unflagged upper NOP remains mandatory. Preserve original entry-PC alignment, count bounds, remaining budgets, cycle headroom, all pending pipeline restrictions and rejection of forged descriptors. The guard still requires exclusive code/state ownership and is not a complete native cache identity.

Add a directed 573,440-case selector matrix (128 primary selectors x 64 secondary selectors x ten payload patterns x seven upper words), comparing the live exact-word guard against the original decoded one-pair preflight. Also check unaligned matching entry, overflow and unchanged execution position. Existing wrap, mutated code, pending state, budget and malformed identity regressions remain. The change removes one full traversal from validation source code; this is not a measured latency, code-size or throughput claim. Actual matrix execution, native fixture comparison and timing remain pending CI. No native scheduler dispatch, ABI layout, arithmetic policy, workflow or parent integration changes. Next inspect j.3–j.5 CI evidence and measure guard amortization before deciding whether a native scheduler pilot is warranted.

## A6.13j.6a — Matched native prefix guard amortization benchmark

Extend the existing development-only Linux fixture to load its own previously qualified native probe library and time five paths: reconstructed two-pass guard, current one-pass guard, native body alone, guard plus native body, and the actual interpreter slice. The old guard reconstruction uses the original decoded preflight and separate exact-word comparison on a valid captured descriptor, not the old binary or a new public validator. Each of the sixteen O3 scenario/length/target configurations times batches of 128 identical aligned initial states, one warm-up round plus nine measured rounds with rotated mode order. State resets, library loading, code generation and full-state comparison are outside the timed interval. Every batch checks return values and all 8800 state bytes against the unchanged initial snapshot (guards) or real interpreter snapshot (execution). Report min/median/max ns per prefix, not a throughput or retail prediction; fixture compiler and native compiler may differ, and CI host noise/cache locality limit inference. No performance threshold or claim of measured improvement until artifact inspection. Linux-only dlopen use is restricted to the test fixture, with CMAKE_DL_LIBS linked to that target; no production dependency, scheduler change, runtime cache or dispatch is introduced. Existing 512 planned differential executions and 32 native object metrics remain. Source/ancestry review only; compiled qualification and timing pending CI. Current j.3/j.4 artifact was not yet available at initial check. Next retrieve both qualification and amortization evidence and decide whether restricted integration is warranted rather than enabling on assumption.

## A6.13j.6b — Qualified native bodies and extended prefix measurements

Retrieved strict-combined-arithmetic artifact 16433658241 from successful run 48606564921 at e5022a86c0a876e134333e394715df23f654d2af. Archive SHA-256 f366ab0597171d6d7f782f9bb29cdecbcc85fd9e386a287e43ef2a65066c36e5. vu0-ialu/results.json reports passed, 512 full-state comparisons and 32 native objects, Ubuntu Clang 21.1.8. All 32 rows report zero calls, conditional branches, jumps and stack-register references. O3 object metrics are identical between x86-64 and x86-64-v3 for these two integer sequences:

| Pairs | Arithmetic O0 insns/bytes | Arithmetic O3 insns/bytes | VI backup O0 insns/bytes | VI backup O3 insns/bytes |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 21/106 | 12/67 | 20/104 | 11/59 |
| 2 | 37/192 | 11/66 | 35/188 | 9/58 |
| 4 | 73/388 | 16/79 | 60/343 | 12/68 |
| 8 | 128/714 | 20/93 | 109/645 | 14/80 |

These are actual fixture-emitted bodies, not interpreter-relative code-size reductions or guard-inclusive throughput measurements. The j.5/j.6a benchmark is currently running on published head 0f85817f; no timing results available yet. Do not infer native scheduler readiness from compact bodies alone.

Extend the fixture to 16/32/64-pair repeated sequences, maintaining both existing eight-pair workloads and their original prefix encodings and wrap behaviour. Add six high/boundary uint32 seeds to the original sixteen for varied VI words and initial 64-bit cycle values. Expected qualification grows to fourteen modules, 56 native objects, 1,232 full-state comparisons and 28 O3 timing configurations (161,280 measured path invocations excluding warm-up). These are repeated synthetic instruction sequences executed against the real interpreter, not observed retail prefix distributions. Longer prefixes test amortization and code-size scaling; do not select a production minimum or maximum prefix length until guard-inclusive timings and actual workload evidence are available. The fixture only changes under BUILD_TESTING; no production or workflow changes. Source diff and ancestry reviewed; expanded fixture execution remains pending CI. Next evaluate j.6a results, then extended timings, and decide whether to implement a guarded scheduler pilot or close the restricted IALU experiment.

## A6.13j.7 — Guarded performance evidence and opt-in full-slice adapter

Retrieved strict-combined-arithmetic artifact 16436045588, run 48608002723 at 0f85817f810bc5236ea2ae7a8ae574e33d9b9838. Archive SHA-256 973a9eece1ea9a55578955da69b2ac196ecd90077edff84ff68b82699deef0ba. All 512 differential comparisons passed, 32 object rows and 16 timing configurations retained. O3 x86-64-v3 arithmetic median ns per prefix:

| Pairs | Old guard | New guard | Native body | Guarded native | Interpreter | Interpreter / guarded native |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 20.039 | 17.297 | 5.094 | 18.555 | 46.734 | 2.519 |
| 2 | 31.859 | 20.656 | 5.320 | 21.133 | 87.906 | 4.160 |
| 4 | 52.992 | 26.375 | 5.789 | 28.492 | 167.969 | 5.895 |
| 8 | 97.836 | 38.430 | 6.492 | 40.617 | 322.875 | 7.949 |

Across all configurations guarded native is 2.519–8.082 times faster in these warm fixtures. Eight-pair arithmetic v3 guard median drops 60.7%. No cache lookup, compilation, scheduler lookup or retail frequency is included. Longer-prefix results remain pending at 14c8ed8e. Select a conservative explicit adapter, not automatic registration or a retail claim.

Add ee_vu0_execute_ialu_native_slice as a separate opt-in entry point with caller-owned trusted compiled function and exact descriptor. It admits only a complete requested cycle slice (pair_count == max_cycles), known flags, available instruction budget, current valid code/state and exclusive ownership. All admitted pairs are unflagged and consume one cycle; no intermediate E/M/branch or pending pipeline publication is allowed. A miss delegates to the existing interpreter before any native effect. Unexpected native return fails without replay; no general rollback or untrusted entry authentication is promised. Existing callback/engine layout, default scheduler, launch path and parent are unchanged. No native cache, loader, automatic dispatch or production default is added.

The existing Linux fixture adds adapter timing as a sixth mode plus seven matched adapter/fallback checks per O3 configuration (196 planned checks for 28 configurations). Check null entry/identity, shortened budget, changed code, M marker, instruction cap and invalid flags against the real interpreter. All six modes check full state outside timed regions. The adapter is only exercised in the fixture with its own compiled native code; caller must bind code, ABI, target and lifetime before use. Extended CI qualification and adapter performance remain pending. Next inspect extended measurements and adapter differential results; then evaluate actual runtime workload coverage before deciding cache and scheduler wiring.

## A6.13j.8a — Opt-in workload coverage instrumentation

Add a separate caller-owned profile and profiled interpreter slice entry, not a native cache or a change to the default callback. The profiler examines entry state before the existing interpreter clears M or advances any architectural state, uses the current decoded preflight and the same effective instruction cap, and then delegates exactly once to the original interpreter. Null profile delegates directly. Record saturating counts for valid/invalid, exact/nonexact, inactive/zero-budget, budget beyond revolution or instruction cap, state rejection, zero/partial/full prefix, eligible prefix pairs, full-slice pairs, interpreter return status and actual consumed cycles. Store prefix-length and full-slice-length histograms (0–512) and full-slice wrapped entry-slot counts. Entry slots are not unique code identities; no compilation, cache hits or native coverage are inferred. A state rejection is a subset of zero-prefix calls; budget counters can overlap. Invalid/inactive/zero-budget calls are not included in prefix histograms; valid exact/nonexact totals include inactive and zero-budget calls. Failed slices may consume cycles, which are tracked separately. Full-slice candidate pairs are prospective opportunities, not actual native runs. The profile does not instrument the first launch pair or calls that bypass this wrapper. The parent host must explicitly route its execution callback through this wrapper and retain/report the profile; parent integration is not part of this commit. Large finish-to-E requests (0x7fffffff cycles) cannot be full-slice candidates even if their first pairs qualify. Compare both CPU and VU0 state and result against original interpreter for bounded exact, long wait, zero, invalid, M state, inactive, instruction cap and null profile cases; validate counts, histograms, actual cycle consumption and saturation. No timed performance assertion, production cache, automatic native dispatch, default scheduler or state layout change. Source/ancestry reviewed; runtime test execution pending CI. Next retrieve j.6b/j.7 results, then measure actual retail coverage before choosing a cache strategy or broaden admission only when supported.

## A6.13j.8b — Extended qualification and workload boundary

Retrieved strict-combined-arithmetic artifact 16438030248, run 48612651869 at bdc612ff0ba0e43c7f1e7e4a82936db51d8b43af. SHA-256 3aa0047bedbaba845f40cb00ad5b0510de8dbbae6a35ced3eed4df96a72ccda9 matches GitHub; archive CRC and all 56 recorded IR hashes verified. Published PR #22 head 1700f4fa42c7bbf310b1ff210ca495a66daf0e62, run 48614628366: nine of nine jobs successful, including vu0_runtime; producing run also nine of nine. Ubuntu Clang 21.1.8, 14 modules, 56 actual native objects, 1,232/1,232 full-state comparisons, 28 O3 timing configurations, status passed. The qualification driver requires successful fixture exit and valid timing output; fixture executes seven adapter/reference cases per configuration (196 total), comparing return and VU0 bytes. One-pair instruction cap case is not a forced rejection; do not equate every comparison with an independently proven fallback. Timed successful adapter executions compare full VU0 bytes against the interpreter. Profile runtime regression passed, not retail profiling.

| Pairs | Arithmetic O0 insns/bytes | Arithmetic O3 insns/bytes | VI backup O0 insns/bytes | VI backup O3 insns/bytes |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 21/106 | 12/67 | 20/104 | 11/59 |
| 2 | 37/192 | 11/66 | 35/188 | 9/58 |
| 4 | 73/388 | 16/79 | 60/343 | 12/68 |
| 8 | 128/714 | 20/93 | 109/645 | 14/80 |
| 16 | 255/1432 | 20/95 | 217/1294 | 13/80 |
| 32 | 509/2868 | 23/102 | 433/2592 | 13/80 |
| 64 | 1017/5740 | 23/102 | 865/5188 | 13/80 |

Both target metrics identical; all 56 rows have zero calls, branches, jumps and stack references. O0 scales roughly linearly, O3 bodies plateau by 32 arithmetic / 8 backup pairs (102/80 bytes). This is repeated synthetic code, not a general upper bound on native code growth. Guard and adapter code are not included in these body metrics.

O3 x86-64-v3 arithmetic medians (ns per prefix, warm matched fixtures, 128 states per batch and nine measured rounds, reset/comparison excluded):

| Pairs | Two-pass guard | One-pass guard | Native body | Guarded native | Interpreter | Full adapter |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 11.188 | 6.578 | 2.344 | 8.062 | 25.117 | 9.156 |
| 2 | 17.602 | 7.828 | 2.266 | 8.758 | 44.984 | 10.484 |
| 4 | 30.906 | 11.508 | 2.422 | 12.438 | 86.141 | 14.320 |
| 8 | 54.531 | 15.180 | 2.508 | 16.273 | 164.312 | 18.148 |
| 16 | 106.570 | 28.406 | 2.578 | 29.891 | 340.828 | 31.297 |
| 32 | 216.891 | 48.742 | 2.742 | 50.070 | 680.320 | 52.266 |
| 64 | 424.633 | 97.641 | 2.734 | 99.992 | 1308.305 | 108.992 |

Full adapter interpreter/adapter median ratio ranges by prefix across both workloads and targets: 1=2.743–2.999x, 2=4.291–4.669x, 4=6.015–6.598x, 8=8.509–9.054x, 16=10.753–11.267x, 32=13.016–13.473x, 64=12.004–13.742x. Guarded native range 3.115–14.020x. Minimum measured profitable length is one pair, even including adapter; all one-pair min interpreter samples exceed max adapter samples. One two-pair configuration or more has overlapping observed ranges, so medians are not universal latency guarantees. No excessive O3 body growth in these workloads; 64 pairs not uniformly better than 32. Guard cost dominates longer synthetic prefixes. No cache lookup, generation, loader, missed-admission dispatch or retail distribution included; no production minimum or maximum selected.

### Decision and next evidence

Suspend standalone A6.13j development here, not the broader native lowering roadmap. Current adapter is full-slice-only with caller-owned trusted entry, and large finish-to-E requests cannot qualify. Explicit parent authorization is required to route a matched retail replay through the existing interpreter-only profiling wrapper; collect exact/nonexact budgets, actual consumed cycles, prefix/full-slice length and slot histograms, rejection reasons, and profiled versus unprofiled matched execution. Entry-slot counts alone do not establish unique code or reuse; if full-slice coverage warrants it, capture ordered code identities, counts/reuse and code mutation, including launch/bypass blind spots, before cache design. Estimate saved host time weighted by observed full-slice counts and measured guarded cost; subtract lookup, misses, compilation, loader and invalidation overhead, qualify actual target and workload before selecting bounds.

Any future compiled-entry cache must bind exact ordered code words, wrapped entry PC, length, admitted semantics, emitter/generation and ABI version, target triple/features and policy identity; own executable allocation and descriptor lifetime, ensure exclusive ownership across validation and execution, invalidate on code mutation or revalidate exact bytes on every hit, bound capacity and account for hits, misses, refusal, compile cost and evictions. Preserve caller state, cycle/instruction budgets and fallback-before-effects; never replay after an unexpected committed native return. No cache or scheduler registration is justified by synthetic timing alone. No parent changes, automatic native dispatch, new synthetic tests or reopening rejected residency/qualified arithmetic. This documentation-only batch performs artifact and source verification, no fresh compilation or test run. Next batch **A6.14.1 — Systematic production SIMD lowering inventory and selection of the first instruction-family optimisation.**
