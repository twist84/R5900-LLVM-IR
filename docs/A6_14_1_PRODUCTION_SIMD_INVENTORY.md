# A6.14.1 — Production SIMD lowering inventory

Baseline: PR #22, d460bec8c6fe74d905300c9770379568a0bfc33b. Source inspection, not native codegen or retail performance qualification. A6.13j remains suspended pending workload evidence; rejected residency experiments and already qualified arithmetic families are not reopened.

## Production source inventory

Counts below are source lines containing literal LLVM operation spellings, not emitted instruction counts. A loop can emit many operations, a specialization can remove them, and LLVM can eliminate or combine them. No dynamic execution frequency is implied.

| Source | extractelement | insertelement | shufflevector |
| --- | ---: | ---: | ---: |
| src/llvm/module_builder_mmi.cpp | 7 | 7 | 17 |
| src/llvm/ee_vu0_macro_ir.h | 14 | 8 | 14 |
| src/llvm/module_builder_memory.cpp | 2 | 2 | 0 |
| src/runtime/ee_vu1_ir.cpp | 8 | 4 | 5 |

| Production family / source | Current lowering | Disposition |
| --- | --- | --- |
| MMI logical, wrapping add/sub, signed/unsigned saturation, comparisons, min/max/abs, packed immediate shifts, interleave and permutation (module_builder_mmi.cpp:107–149, 850–1355) | Vector lane operations, saturation intrinsics, shuffle and select; some scalar half-pair logical operations. | Already substantially packed; no blanket rewrite. |
| MMI PLZCW (153–179) | Extract two words, scalar sign normalization/ctlz/sub, zext and combine into low i64. | Candidate; generic x86-64 and v3 lack packed LZCNT, so do not assume a vector ctlz is faster. Preserve high 64 bits and zero register. |
| MMI PMFHL/PMTHL (181–322 and following) | Four scalar i64 bank loads; LW/UW assemble four lanes; SLW reconstructs signed i64 pairs and clamps; LH/SH loop over eight words; SH widens each signed word to i64, clamps and truncates before insert. PMTHL performs partial bank writes. | First candidate: PMFHL.LH/SH shared packing; LW/UW, SLW and PMTHL retain baseline initially. |
| MMI multiply/MAC/divide and HI/LO (approximately 330–680) | Packed arithmetic where supported, scalar bank extraction/insertion around side effects; divide requires special semantics. | Audit separately; preserve HI/LO layout and divide edge semantics, do not repeat qualified divide work. |
| Packed GPR bridge (module_builder_mmi.cpp:20–104; module_builder_registers.cpp:193–251,343; module_builder_block.cpp:112; module_builder_instruction.cpp:463) | Two i64 halves with block-local vector cache keyed by SSA halves; extracts on packed result, bitcasts across widths, cache clears at boundaries. MMI emitter eagerly acquires both operands before decoding subfamily. | Record opportunities, not a new residency experiment. Check optimized output before touching cache/operand acquisition; retain scalar writes, zero register, barriers and alternate entry correctness. |
| Quadword memory (module_builder_memory.cpp:375–460) | Direct vector load/store and vector phi on read; scalar halves at GPR/fallback bridge. Existing fallback, trace and ordered bus paths. | Do not reopen qualified outlining; avoid changes to fastmem or callbacks in this phase. |
| COP2 macro arithmetic (ee_vu0_macro_ir.h:102–272, 343–344, 382–498, specialization from 598) | Packed VF/ACC loads, lane masks, broadcasts, result select, sticky reductions and scalar Q source extraction. | Distinguish required reductions and scalar Q from avoidable packing. Existing min/max/abs, flags and FP policies retained. COP2 sync elision belongs to A6.16, not this phase. |
| VU1 (ee_vu1_ir.cpp:1176–1518,1576–1699,1792–1808,1926–2062) | Packed VF/ACC paths and optional backing cache; remaining lane arrays and mask/flag merges, including scalar fallback. | Candidate inventory only. No new residency or publication changes; mask merges and scalar flags require separate qualification. |

## Selected first optimisation: PMFHL.LH/SH

PMFHL reads LO0, HI0, LO1, HI1 in that order; each i64 supplies two little-endian i32 words. Current LH/SH emitter creates eight independent scalar results. SH performs per-lane trunc to i32, sext to i64, two signed comparisons, two selects and trunc to i16, plus insertion; LH directly truncates each selected word. These are emitter-source operations, not measured machine instructions.

For A6.14.2, construct two <2 x i64> vectors in architectural bank order and bitcast each to <4 x i32>. LH: truncate each four-lane vector to <4 x i16> and concatenate with a constant shuffle. SH: clamp signed i32 lanes to [-32768,32767] with vector signed min/max or equivalent exact compares/selects, truncate to i16, concatenate. Prefer 128-bit halves rather than forcing 256-bit operations on generic x86-64. Evaluate whether LLVM recognizes signed saturating narrowing (e.g. PACKSSDW on x86) with the target-neutral IR. Do not assume it will. No x86-specific intrinsic without evidence. Reuse existing bank loads and packed GPR setter; no new cache, ABI, callback, or arithmetic policy. Both modes write all 128 bits of rd, suppress architectural GPR0 writes and leave every HI/LO bit unchanged. Preserve low/high word order on the supported little-endian target.

Selection is based on clearly scalarized production code, narrow scope, independent integer semantics, and existing production fixture coverage; actual profitability and retail importance are unknown. If O3 already generates equivalent native code, reject rather than pursue speculative expansion. PLZCW and SLW remain secondary candidates; no selected change to qualified floating-point arithmetic.

## Qualification and acceptance for A6.14.2

Use tests/smoke/mmi_hilo_ir_fixture.cpp and tests/smoke/test_mmi_hilo_ir_runtime.py: existing LH/SH, rd zero, PMTHL-then-PMFHL and all other bank modes, O0/O3. Extend only missing directed boundaries: signed words INT32_MIN, -32769, -32768, -32767, -1, 0, 32766, 32767, 32768, INT32_MAX, mixed distinct lanes across all four banks, plus randomized bit patterns, zero register and partial bank writes. Compare full defined state and return/exit; retain all prior modes. Generate matched actual production IR and native objects at O0/O3 for generic x86-64 and x86-64-v3; report body instruction count, executable bytes, packing operations, calls, spills, and state loads/stores. Use existing tools/audit_ee_packed_native.py provenance checks where applicable and tools/audit_ee_lowering_cost.py for IR context; IR counts alone are not acceptance. Retain both original and candidate evidence, report target-specific outcomes, and reject O3 regressions absent a measured compensating benefit. Timing, when available, must use the same fixture state and separate setup overhead. Retail priority remains provisional until observed instruction frequency is available.

No code changed, no tests or new object generation performed in this source-inventory batch. Next A6.14.2: implement and qualify the PMFHL.LH/SH candidate, keeping other families unchanged.

## A6.14.2 — Packed PMFHL.LH/SH implementation and qualification wiring

Replace only the LH/SH scalar narrowing loop with two packed four-word vectors, exact signed i32 clamp for SH and vector truncation plus concatenation for both. Reuse existing GPR setter and HI/LO loads; no new intrinsic declaration, target-specific operation, policy, residency, scheduler or parent change. Signed comparison after i32-to-i64 extension is equivalent to signed i32 comparison; LH truncation discards the same low sixteen bits. Other PMFHL modes and PMTHL unchanged.

Extend the existing production fixture test to 80 patterns (six original directed, ten rotated signed boundary patterns, 64 deterministic random), all 19 modes at emitter O0/O3: 3,040 candidate executions and, when baseline supplied, 3,040 baseline executions with complete exposed EEState-byte equality and existing independent reference assertions. Add matched codegen driver: actual baseline/candidate fixture binaries, LH/SH, O0/O3 and x86-64/v3, 16 objects, retain IR hashes, disassembly, symbol/section tables, whole-object and guest-symbol metrics. Static counts are not dynamic execution or throughput. CI builds the exact pre-change baseline in a separate detached worktree (extra build cost), runs both paths, and retains native-pmfhl. No assumed instruction selection, no measured speedup, no fresh compiled tests locally. Acceptance pending hosted execution and review of native metrics; reject if no benefit or O3 regresses. Retain baseline comparison until acceptance, then remove temporary duplicate-build wiring as appropriate.

## A6.14.3 — Packed PMFHL.LW/UW word selection

Replace the scalar truncation/insertion loop with two existing four-word bank vectors and one constant shuffle. In little-endian word order [LO0.low, LO0.high, HI0.low, HI0.high, LO1.low, LO1.high, HI1.low, HI1.high], LW selects [0,2,4,6], UW [1,3,5,7]. Existing i64 loads, packed writeback, GPR0 suppression, observer path and bank layout unchanged. SLW and PMTHL unchanged. No claim of fewer native instructions from emitter source alone; constructing vectors still uses existing two-half bridge.

Local isolated LLVM shuffle smoke check passed 8,016 comparisons (both masks, generic x86-64/v3, O0/O3, distinct lanes, all ones and random words); this validates the masks, not the production emitter or full state. Extend existing matched production object driver from 16 to 32 objects across LW/UW/LH/SH, with explicit candidate O0 shuffle-mask assertions and existing narrowing assertions. Existing 3,040 matched fixture-state comparisons already cover all modes, zero destination, partial writes, boundary and random patterns. Same pinned baseline and CI workflow; no additional duplicate build. Full production compilation, state differential and native profitability remain pending CI. Accept each family only on matched evidence; no new residency, scheduler, native dispatch, arithmetic policy or parent change. Next A6.14.4: assess SLW packed reconstruction and clamp, including generic target limitations.

## A6.14.4 — SLW reconstruction assessment; retain scalar production

Compared isolated LLVM kernels taking the same four scalar i64 HI/LO halves and storing two i64 results. Baseline: exact current scalar reconstruction (mask low 32 bits of both halves, shift HI by 32, OR, signed i64 clamp). Packed i64: build4i32 for each bank, shuffle [0,2,4,6], bitcast to <2 x i64>, signed vector comparisons/selects. Packed i32: shuffle low words [0,4] and high words [2,6], fit iff high equals arithmetic shift of low by 31; otherwise choose INT32_MAX XOR arithmetic shift of high by 31; sign-extend selected i32 results to i64. Scalar i32 uses the same sign test per bank. No guest policy or ABI change in the experiment.

Local Clang 17.0.0 (Swift LLVM 10999b6d034fe318f3d56c83bddb6572593a8bb0), GNU objdump, generic x86-64 and x86-64-v3, O0/O3, PIC objects. Each of 16 compiled kernel configurations passed 2,144 exact two-result comparisons against independently reconstructed signed i64 saturation (12 x 12 directed pairs, plus 2,000 random quadruples, varied ignored upper words). 34,304 comparisons total including baseline. Static instructions / symbol bytes:

| Kernel | x86-64 O0 | x86-64 O3 | x86-64-v3 O0 | x86-64-v3 O3 |
| --- | ---: | ---: | ---: | ---: |
| Scalar baseline | 34/167 | 19/82 | 34/167 | 19/82 |
| Packed i64 | 42/184 | 36/159 | 15/76 | 15/78 |
| Packed i32 sign test | 22/90 | 20/86 | 15/71 | 16/74 |
| Scalar i32 sign test | 25/75 | 23/72 | 25/75 | 23/72 |

No target-neutral vector promotion: both packed variants regress generic O3 instruction and byte counts; the scalar sign test reduces bytes at the expense of four instructions. Capable-target improvements are insufficient to justify a new target-specific dispatch/policy or a generic regression. Isolated counts include argument/result bridge, not production guest CFG, state accesses or timing. Retain existing production SLW; no speedup claim.

Extend the existing production state differential with 144 SLW-specific pairs spanning signed i32 boundaries and i64 extremes, nonzero ignored upper words, and matching PMTHL inputs. Total 224 patterns x 19 modes x two emitter optimisation levels = 8,512 planned candidate executions and matched baseline state comparisons. Add unchanged SLW as a control to the production native object driver (40 objects across five modes, both targets and O0/O3, baseline/candidate). Same pinned baseline, no further build matrix or workflow change. Source/ancestry reviewed; production tests and metrics still pending hosted CI. Revisit SLW only with production evidence or a separately qualified target policy. Next A6.14.5: assess PLZCW or another independently justified non-residency integer family.

## A6.14.5 — PLZCW adjacent-bit transition lowering

Isolated compiled LLVM comparison (Clang 17.0.0, Swift LLVM 10999b6d034fe318f3d56c83bddb6572593a8bb0, GNU objdump, PIC) takes two i64 GPR halves and returns the new low half. Baseline reproduces existing vector construction/extraction, scalar sign normalization and defined ctlz minus one. Direct scalar extraction retains arithmetic; packed uses <2 x i32> ctlz; transition uses ctlz((word XOR (word << 1)) OR 1, true). In bit positions 31 through 1 the XOR identifies the first unequal adjacent bits, so the leading zero count equals the leading sign-run length minus one; OR 1 caps at 31 and guarantees nonzero even for zero/all ones. Shift is ordinary modulo-i32 LLVM shl without overflow flags. Upper 64 bits are not operands. 124 directed word values (all sign-run lengths and complements, zero, all ones) crossed with one another plus 2,000 deterministic random low halves and random ignored upper halves = 17,376 reference comparisons per configuration, all 278,016 comparisons passed across 16 configurations (four variants, two architectures, two optimization levels). Reference uses sign-normalized Python bit_length.

| Kernel | x86-64 O0 insns/bytes | x86-64 O3 | x86-64-v3 O0 | x86-64-v3 O3 |
| --- | ---: | ---: | ---: | ---: |
| Baseline | 25/76 | 22/61 | 18/48 | 14/38 |
| Direct scalar extraction | 24/68 | 22/61 | 18/48 | 14/38 |
| Adjacent-bit transition | 20/50 | 14/40 | 18/46 | 12/36 |
| Packed CTLZ | 45/186 | 42/188 | 27/123 | 26/119 |

Select transition as target-neutral production candidate, reject packed CTLZ (generic and v3 expansion too large). Preserve low-only GPR setter, aliases, GPR0, HI/LO, observer behavior and other instructions. Existing eager operand acquisition remains untouched; no new residency, target requirement, ABI, FP policy or scheduler change. Isolated static counts do not prove full production benefit.

Add production matched state and codegen qualification in tests/tools/qualify_plzcw.py, reusing existing extended MMI fixture and independent reference assertions. 380 patterns, four destination cases, two emitter opt levels = 3,040 planned candidate/baseline exposed-state byte comparisons; eight matched actual native objects for ordinary destination across generic/v3 O0/O3. Reuse the pinned baseline worktree and existing native-pmfhl artifact; no second baseline core build. Hosted qualification and profitability pending; no full production compilation performed locally. Reject if production O3 evidence does not support candidate. Next assess independent packed integer family or close A6.14 on measured evidence; no repeated SLW or packed CTLZ experiments without new evidence.

## A6.14.6 — Variable word shifts: retain scalar lowering

Measured isolated scalar and packed candidates for PSLLVW, PSRLVW and PSRAVW using Clang 17.0.0 (Swift LLVM 10999b6d034fe318f3d56c83bddb6572593a8bb0), GNU objdump, PIC objects. Inputs are four i64 source halves (two counts, two values), output two i64 lanes. Baseline truncates each source/count to i32, masks count with 31, shifts and sign-extends. Packed candidate builds two <2 x i64> vectors, truncates to <2 x i32>, masks count lanes, applies vector shift and sign-extends to <2 x i64>. No new target-specific intrinsic. All 24 configurations executed 2,900 cases each: 900 directed cross-products of counts {0,1,31,32,63,0xffffffff} and words {0,1,0x80000000,0x7fffffff,0xffffffff} per lane, plus 2,000 deterministic random quadruples. Nonzero ignored upper words included. Independent Python bitwise reference compared both i64 results; 69,600/69,600 passed.

| Operation / variant | x86-64 O0 insns/bytes | x86-64 O3 | x86-64-v3 O0 | x86-64-v3 O3 |
| --- | ---: | ---: | ---: | ---: |
| PSLLVW scalar | 15/42 | 10/25 | 15/42 | 7/23 |
| PSLLVW packed | 27/108 | 21/95 | 14/57 | 10/49 |
| PSRLVW scalar | 15/42 | 10/25 | 15/42 | 7/23 |
| PSRLVW packed | 23/87 | 18/77 | 14/57 | 10/49 |
| PSRAVW scalar | 15/42 | 10/25 | 15/42 | 7/23 |
| PSRAVW packed | 23/87 | 18/77 | 14/57 | 10/49 |

Retain scalar production for all three. Both targets regress O3 instruction count and executable symbol size with packed operations. These isolated measurements include the scalar/vector ABI bridge and do not establish guest-function timing or prove that a future packed-resident chain would behave identically. No residency experiment or target-specific dispatch justified.

Extend the existing independent production regression to cover all 1,024 masked count pairs with noncanonical high count bits, distinct signed values and ignored upper words. Total 1,048 patterns × 30 existing modes × two emitter optimisation levels = 62,880 planned native executions, including alias, zero, repeated and cross-block variants. Wire both existing variable-shift test invocations into the standalone build using its already-built word fixture and existing Python environment; no additional core build. No production code, arithmetic policy, scheduler, parent, cache or ABI change. Full production execution pending hosted CI. Next review PCPYH and pixel conversion for distinct opportunities, or close A6.14 when the actual matched artifacts are available.

## A6.14.7 — PCPYH and pixel conversion assessment

Local isolated LLVM kernels compiled using Clang 17.0.0 (Swift LLVM 10999b6d034fe318f3d56c83bddb6572593a8bb0), GNU objdump and nm, PIC, generic x86-64/v3, O0/O3. Each kernel receives two scalar i64 halves and writes two i64 results. PCPYH baseline masks each low halfword and multiplies by 0x0001000100010001; candidate constructs <8 x i16> and shuffles [0,0,0,0,4,4,4,4]. Pixel baseline is the existing four lane-wise mask/shift pairs plus OR reduction; candidate exchanges mask/shift order with corresponding transformed masks. All 24 configurations passed 67,602 cases each (zero, all ones, 64 distinct bit pairs, all 65,536 halfword values with complementary lanes and 2,000 random pairs): 1,622,448 isolated exact two-result comparisons. PEXT5 includes nonzero ignored upper input words; PPAC5 exhausts spread pixel values and tests arbitrary random input. Independent Python reference uses the architectural lane masks.

| Operation / variant | x86-64 O0 insns/bytes | x86-64 O3 | x86-64-v3 O0 | x86-64-v3 O3 |
| --- | ---: | ---: | ---: | ---: |
| PCPYH scalar | 11/55 | 8/32 | 11/55 | 8/32 |
| PCPYH shuffle | 11/47 | 7/29 | 10/46 | 6/28 |
| PEXT5 baseline and reordered | 27/122 | 19/95 | 23/117 | 20/103 |
| PPAC5 baseline and reordered | 27/122 | 19/95 | 23/117 | 20/103 |

Promote only PCPYH candidate: target-neutral constant shuffle, existing packed GPR setter, same two independent banks, aliases and zero suppression. Pixel alternatives have equal static counts and sizes, so retain existing production implementations. Results are isolated compiled kernel metrics, not production guest code or retail timing.

Add PCPYH to existing extended MMI fixture and independent reference; the pinned pre-change core builds with the identical candidate fixture driver copied into its detached worktree (only test source overlay, no baseline production source modified). Existing fixture source and test remain compatible with both cores. Matched qualification covers 514 patterns (zero/all ones, all single-bit and single-cleared-bit inputs, 256 random), three instructions, four destination modes, two emitter optimisation levels = 12,336 planned full exposed state comparisons; 24 production objects for ordinary destinations, generic/v3 O0/O3, original and candidate. Reuse existing native-pmfhl artifact and baseline build. Hosted production evidence pending; reject PCPYH if no benefit in production. No ABI/policy/scheduler/parent change. Next A6.14 acceptance review of the actual matched artifacts; avoid further speculative MMI lowering unless measurements justify it.

## A6.14.8 — Interim production acceptance, PCPYH pending

Reviewed actual native-pmfhl artifacts 16440827542 (run 48620306276, published 7bbee3d922adc57861548a6ca5799856e8a65421) and 16444615307 (run 48621953089, published b03d3d98376548dcd1109acbfc23b3ca131461a5). Archive SHA256 matched GitHub metadata (79ea100c5d2113fb412e34bb49f1f7dc04f64877c1bf47eb56bc949bf8d4ae3a and f5aa2069e88203ffba8fd19775b0440ff21da00a0958b473d2391b00efcf9831); both CRC checks passed. All 32 and 48 recorded IR SHA256 values and corresponding ELF object headers verified. First run completed 9/9 jobs; latest build steps 12–14 (MMI tests, matched qualification, artifact upload) completed successfully while the overall workflow remains in progress. Raw latest build log download returned 404 BlobNotFound during the active run; PMFHL 8,512 and variable shift 62,880 counts are derived from the successfully completed test invocations and source loop bounds, not independently read from log text. PLZCW results.json explicitly reports passed, 380 patterns, 3,040 matched comparisons. Compiler Clang 21.1.8, disassembler LLVM 22.1.2 (PMFHL).

Latest production guest-symbol metrics (baseline -> candidate, instructions/bytes):

| Family | Generic O0 | Generic O3 | v3 O0 | v3 O3 |
| --- | --- | --- | --- | --- |
| LW | 59/289 -> 60/293 | 106/473 -> 106/473 | 60/294 -> 60/295 | 108/487 -> 105/475 |
| UW | 59/289 -> 61/299 | 106/473 -> 106/473 | 60/294 -> 60/295 | 108/486 -> 105/475 |
| LH | 79/365 -> 65/317 | 116/522 -> 112/508 | 73/349 -> 63/311 | 110/501 -> 108/487 |
| SH | 145/624 -> 61/297 | 166/769 -> 107/483 | 142/614 -> 60/294 | 126/589 -> 106/479 |
| SLW control | 81/407 -> 81/407 | 124/554 -> 124/554 | 81/407 -> 81/407 | 111/515 -> 111/515 |
| PLZCW | 70/293 -> 69/279 | 119/499 -> 115/487 | 64/269 -> 65/271 | 116/487 -> 114/485 |

Accept LH/SH and PLZCW on matched static production evidence; retain LW/UW on v3 O3 improvement and generic O3 equality, explicitly accepting minor O0 increases (LW/UW and PLZCW v3). This is a development code-size decision, not a claim of runtime speedup. Calls unchanged (four in each guest symbol); stack-reference instructions unchanged at O3 for all six families, and SH O0 drops from 33 to 21 on both targets. SLW unchanged as expected. Earlier PMFHL artifact agrees with all latest shared measurement counts. No target-specific dispatch, residency, default policy, ABI, scheduler or parent change. No throughput measurement.

PCPYH remains unpublished in parent commit 87e1d9a8513d2f5dc2269c1fa047782ff8641ec0; PEXT5/PPAC5 remain unchanged. Do not claim final A6.14 acceptance or remove the pinned baseline CI until the next published artifact qualifies PCPYH and pixel controls, including 12,336 matched comparisons and 24 native objects. Review the latest workflow conclusion before publication. After that evidence, close A6.14 (revert only an unprofitable candidate if necessary) and remove temporary duplicate-build wiring while retaining independent production regressions. Proceed to A6.15 named opt-in host-native FP policy only after this boundary. No new implementation or test execution in this interim documentation batch.

## A6.14.9 — Final selected integer lowering acceptance and CI consolidation

Reviewed native-pmfhl artifact 16442553420 from run 48623826088, published 7ca4dc77809ac96f4cbd33179aadd3c850a9d041. Archive SHA256 d18bd86ab793e05c995a77556948b99442ea0137f92c4b60c76e7f568af714dd matches GitHub metadata; ZIP CRC passed and all 72 recorded IR SHA256 values and corresponding little-endian x86-64 ELF relocatable headers verified (40 PMFHL, 8 PLZCW, 24 PCPYH/pixel). Qualification and upload steps completed successfully; overall run still in progress at review. Compiler Ubuntu Clang 21.1.8 (6ubuntu1).

PCPYH and unchanged pixel controls explicitly passed 514 patterns x three operations x four destination modes x two emitter levels = 12,336 matched fixture-state comparisons. PLZCW again reports 3,040 passed. All prior PMFHL/PLZCW native O3 counts are reproduced. PCPYH actual production guest-symbol instructions/bytes:

| Target | O0 baseline -> candidate | O3 baseline -> candidate |
| --- | --- | --- |
| x86-64 | 59/288 -> 57/268 | 119/535 -> 115/506 |
| x86-64-v3 | 59/288 -> 56/268 | 119/533 -> 113/504 |

PCPYH calls and stack-reference instruction counts are unchanged. PEXT5/PPAC5 controls have identical full recorded guest metrics at all four target/opt combinations. Accept PCPYH. Final selected A6.14 integer lowerings: LW/UW, LH/SH, PLZCW, PCPYH (six changed instructions). Retain scalar SLW and variable shifts and original pixel conversions; previously documented O0 exceptions remain. This closes the selected A6.14 batch series on matched static codegen and semantic evidence, not the combined retail performance gate or a claim that every possible COP2/VU1 SIMD opportunity is exhausted.

Completed previous CI log explicitly confirms 8,512 matched PMFHL states and 62,880 variable-shift executions; combined with 3,040 PLZCW and 12,336 PCPYH/pixel comparisons, 86,768 qualifying comparisons/executions across the selected suites (not a single uniform full-state test). Remove the temporary pinned-baseline fetch, detached worktree, duplicate core build, and artifact upload from routine CI. Keep the matched qualification tools for repeatable evidence on demand. Move the exact existing PLZCW and pixel/broadcast input generators into the shared independent smoke test and reuse them in both matched tools, preserving seeds, patterns and destination coverage. Run candidate-only PMFHL and extended MMI regression in the same standalone job; planned 8,512 PMFHL and 18,336 extended MMI executions, plus the existing 62,880 variable shifts. Independent assertions remain in ordinary CI; full-state matched comparisons remain available through the retained tools but no longer run on every PR. No production lowering or policy change, no extra baseline build, no parent changes. Source/ancestry reviewed; consolidated CI not yet run. Publication remains gated by the currently published workflow conclusion. Next validate A6.15.0a baseline harness and start A6.15.1 isolated mixed MAC candidate.
