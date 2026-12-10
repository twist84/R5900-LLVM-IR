# A6.18.1 — Cold-path outlining inventory

Start from actual combined EE/VU0 and VU1 generated IR, not speculative changes to arithmetic semantics. Existing native MAC fallback calls use noinline on prior helpers; direct ADD fallback similarly outlines strict helpers; scalar and packed Booth correction helpers are already noinline. Existing shared VU0 failure exits and quadword store outlining have dedicated differential qualification. Avoid reopening these without evidence of a new repeated region.

Reuse all five modules from each existing combined-arithmetic policy job (strict, approximate, aggressive, mixed-add, estimate, native EFU). After existing O0/O3 object compilation, record reachable definitions, direct callsites and their enclosing blocks, indirect calls (not traversed), explicit inline/noinline/cold attributes, and repeated internal fallback-label callsites not already explicitly noinline. Record actual native named text-symbol sizes and object/IR SHA-256. No added compilations or new artifact job. Census lives beside each retained module. Unit self-check covers multiple callsites, already-outlined helpers, indirect call, multi-line signature and unreachable control. The census counts static sites once per reachable body: no implied inlining multiplicity, execution frequency, actual machine instruction count or fallback coldness. Label classification is a heuristic, not semantic admission; review source and real codegen before selecting any transform.

Selection gate: prioritize repeated substantial fallback bodies where exact caller/callee state contracts and observed frequency justify shared outlining; benchmark total executable text, guest symbol bytes, actual native calls and hot-path latency against an otherwise identical baseline. Require exact state and callback ordering, no new hot-path calls without benefit. Do not outline a whole hot FMAC helper merely because its body is large. Next A6.18.2: inspect cross-policy census and choose one bounded candidate, or close if no useful uncovered region. Continue A6.19 superblocks/compiled cache. No production, ABI, policy, default or parent change. Source reviewed, hosted execution pending.

## CI correction

Run 48654469149 failed in the census self-check across approximate/aggressive/mixed-add/estimate/native-EFU jobs after successful compilation of the first combined module. The signature regex greedily consumed subsequent function definitions while parsing a multiline signature. Restrict continuation lines to indented signature text, match the first opening body brace at line end, and anchor the body terminator to a standalone closing brace. Locally reproduced the old parser dropping candidate/unused and verified the corrected regex finds all four definitions, plus consecutive aggregate-return/multiline and ordinary signatures. Existing reachability, callsite and symbol assertions retained. Corrective push authorised; full hosted rerun pending. No production changes.

## A6.18.2 — Hosted inventory and liveness disposition

Exact published revision `90627940224d37e7eb388e59113e5c39eaa305ce`, tree `71c771243d6dc11d0efc424591abc0458627ec9e`. [Run 48655337809](https://github.com/twist84/R5900-LLVM-IR/actions/runs/48655337809) (317) completed successfully, 9/9 jobs. PR #22 remains open at this revision; parent #211 remains at 484515480be9d37f88a0c3def2b26131dd1d9d2c and was not modified.

Downloaded all six combined-policy artifacts, independently recomputed SHA-256 against the census records for all 30 retained IR modules and all 60 O0/O3 objects, with no mismatches. Static direct callsite totals:

| Policy | Artifact ID | Modules | Direct sites |
| --- | ---: | ---: | ---: |
| Strict | 16459199541 | 5 | 1926 |
| Approximate | 16460131154 | 5 | 1051 |
| Aggressive | 16460111055 | 5 | 1061 |
| Mixed-add | 16460800439 | 5 | 1061 |
| Estimate | 16460451526 | 5 | 1071 |
| Native EFU | 16460836287 | 5 | 1090 |
| Total | | 30 | 7260 |

All 163 fallback-labelled direct sites target existing explicitly noinline helpers; zero repeated non-noinline fallback candidates. Observed helpers include scalar/packed Booth correction, strict ADD, prior MAC, prior MUL and estimate quotient/RSQRT fallbacks. No worthwhile new region identified by this bounded census. It does not establish dynamic coldness, actual inlining multiplicity, or absence of uncovered inline-only regions in retail modules. Close A6.18 without a speculative production change or additional synthetic qualification; revisit only on new measured workload evidence.

Strict artifact 16459199541: sticky-status, dead-lanes, lane-window results all report passed. 32/32/16 fixture differential executions and 64/64/32 compiled objects respectively. Sticky STATUS bit 1024 projects 137 packed reductions across five affected fixture pairs; unchanged architectural STATUS load/store counts. Bit 2048 eliminates 14 destination lanes and six ACC latch lanes in lane-liveness; bit 4096 compared against bit 2048 increases this to 18 and eight in lane-window, with unchanged STATUS traffic.

O3 totals across all matched fixtures for each report (not dynamic counts):

| Pilot | Target | Instructions | Guest symbol bytes | Total text bytes | Stack-reference instructions | Calls |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 1024 | x86-64 | 65370 -> 64977 | 279116 -> 281874 | 291404 -> 294162 | 3397 -> 2525 | 67 -> 67 |
| 1024 | x86-64-v3 | 47877 -> 47469 | 212413 -> 212627 | 220349 -> 220563 | 4297 -> 4643 | 67 -> 67 |
| 2048 | x86-64 | 41865 -> 41813 | 187873 -> 187674 | 200161 -> 199962 | 2257 -> 2248 | 74 -> 74 |
| 2048 | x86-64-v3 | 24527 -> 24508 | 113809 -> 113683 | 121745 -> 121619 | 4446 -> 4441 | 74 -> 74 |
| 4096 | x86-64 | 12579 -> 12578 | 53717 -> 53727 | 59061 -> 59071 | 755 -> 755 | 24 -> 24 |
| 4096 | x86-64-v3 | 7935 -> 7943 | 35222 -> 35253 | 38694 -> 38725 | 1388 -> 1388 | 24 -> 24 |

Bit 2048 affected fixture alone: generic instructions 4464 -> 4412 and guest bytes 19470 -> 19271; v3 2657 -> 2638 and 12121 -> 11995. Retain bit 256 and 2048 opt-in; retain 1024 as a mixed-codegen candidate for matched retail evaluation, not a default or throughput claim. Bit 4096 is qualified but not selected for retail combined configuration: negligible generic gain, v3 growth, unchanged stack counts. Retain existing implementation and regressions. Bit 512 remains rejected. No timing evidence in these three reports; no claim of speedup or retail acceptance.

Next A6.19.1: inventory actual VU1 native entry/block dispatch, whole-program and CFG admission, code identity and existing AOT generation/lifetime contracts. Identify the smallest bounded superblock opportunity and distinguish existing compiled-entry reuse from a new cache. Obtain actual retail frequency/identity evidence before selecting cache changes; do not duplicate current execution regions. Preserve exact guest entry, wrapping, delay slots, Q/P, callbacks, budget, failure and transactional publication. No parent integration without explicit authorisation.

This closure changes documentation only; independent artifact inspection, no fresh compilation or runtime test.
