# A6.15.0 — Host-native floating-point admission design

Status: preparatory source audit and design only, queued independently of A6.14 acceptance. Baseline PR #22, queued 899f4fafbd9c405e3a9b4e98a63cbe8831025bf8. PCPYH qualification remains mandatory; do not start production A6.15 implementation before closing A6.14. See [roadmap](A6_14_20_NATIVE_LOWERING_ROADMAP.md).

## Existing coverage and actual remaining gap

The current native-efu-x86-64-v9r1 policy inherits mixed packed ADD, direct native MUL and guarded non-fused MAC; native FP itself is not a new capability. Do not duplicate those experiments.

| Source | Current contract | Opportunity / disposition |
| --- | --- | --- |
| include/ee/ee_fmac_policy.h; CMakeLists.txt | Strict ABI 20; V5 0x80000018; V6 0x80000019; V7 0x8000001a; V8r1 0x8000001d; V9r1 0x8000001e. CMake selects cumulative definitions. | New named opt-in identity only after measured candidate; reserve no ABI number in this design. |
| src/llvm/ee_direct_mul_ir.h | Native multiply for exponent 64..189 or guest exponent-zero, signed-zero sanitization and mixed-lane V5 result/flag merge. | Do not reopen unless evidence shows a narrower guard or proven expanded domain is profitable. |
| src/llvm/ee_native_add_ir.h; ee_mixed_add_ir.h | Native ADD/SUB in exponent 25..253. Packed V7+ also handles zero identity and merges refused lanes. Scalar mixed helper exists but is not the V7 selection. | Compare existing scalar mixed helper only if warranted; no packed ADD rewrite. |
| src/llvm/ee_native_mac_ir.h | Scalar and packed non-fused MAC admit operands with exponent 100..154 or exponent-zero. Reject opposite-sign near cancellation (product and ACC exponent difference <=1), latch. Packed helper rejects whole group if any lane fails, including any latched lane. | First candidate: lane-local admission and merge, not FMA. |
| src/runtime/ee_vu_fmac4_ir.h; src/llvm/ee_vu_fmac_ir.h | Prior MAC returns bits, overflow, underflow and intermediate product sticky contribution. Product overflow/latch dominate sum and suppress appropriate underflow. | Reuse prior result on each refused lane, preserve all tuple fields. |
| tests/tools/compare_native_fma.py; test_combined_arithmetic.py | Existing isolated FMA candidate and current production guard, including exact exponent interval check. | Reuse historical experiment as control, not proof of target admission or semantic equivalence. |

## A6.15.1 first bounded candidate — packed non-fused MAC admission

Scope: helper-level, no architectural residency or synchronization changes. Compare the actual V9r1 packed MAC with a separate experimental helper accepting lanes individually rather than rejecting all four. Use exactly the existing operand exponent/zero predicates, per-lane latch and rounded-product cancellation predicate. Do not widen the exponent range in the same experiment.

1. Derive lane eligibility from raw exponent fields and latch before host FP. Replace ineligible operands with safe zero bits; retain signs for eligible guest exponent-zero inputs. Form native product with ordinary non-fused fmul, no fast-math, and classify cancellation from the product bits as today. Use a per-lane final admission mask. Never evaluate a raw exponent-255 lane as binary32.
2. All admitted: return the same native bits and zero event tuple as the current all-admitted V9r1 helper. None admitted: exact previous fallback with original inputs, operation and latch. Mixed: evaluate the previous policy's prior helper once and select each field (bits, overflow, underflow, intermediate sticky) independently by admission. Refused lanes must equal the prior result. The candidate's admitted lanes must match an independent scalar native reference with the same guard and rounding contract. Retain existing callers' final lane masks and ACC/VF writeback; do not assume inactive lane observability without inspecting the callers.
3. Use separate counters in the experimental fixture only: all, none, mixed, rejected exponent, latch, cancellation (overlap defined explicitly). Compare native code size and guard-inclusive matched timing for all/mixed/none cases and real emitted COP2/VU1 MAC instructions before proposing production wiring. Mixed may add work because the existing outlined fallback evaluates all four lanes; reject unless a demonstrated benefit compensates for this cost. No per-instruction runtime counters in production without separate authorisation.
4. Numerical changes in admitted lanes of previously refused groups are intentional cross-policy changes, not exact V9r1 equivalence. Keep V9r1 untouched. Record bit-level, absolute and relative differences from strict/V5/V9r1, separate sign/zero/flag classification and cancellation cases. Do not infer a universal ULP bound or waive control-state correctness.

## Host execution contract

Record target triple, CPU/features, compiler version, LLVM data layout, and non-fused FP codegen; require the same effective rounding and exception-mask contract across AOT and ORC. Check host floating environment at the qualified execution boundary (including thread-specific state where relevant), rather than introducing environment changes on every instruction. Test round-to-nearest-even, alternative rounding modes and FTZ/DAZ settings to identify dependency; refuse unsupported environments or require a separately qualified host contract. Guest flags must come from the guest semantic path, never host status flags. Host exception flags/side effects must be considered when evaluating speculative sanitized arithmetic; do not promise arbitrary host-environment equivalence. No global fast-math, reassociation, contract or no-signed-zero flags.

Exponent zero means guest zero on input but the existing add underflow path may retain a fraction payload on output. Preserve signed zero by operation (SUB first flips RHS sign). Exponent 255 is guest finite; fallback retains raw bits. Preserve all intermediate product/latch fields and architectural flag timing even if final result is ordinary. No assumption that zero product means no flags without the admitted-domain proof.

## Later stages, not part of first candidate

- A6.15.2: if mixed MAC has sufficient benefit, qualify actual emitted scalar/packed COP1/COP2/VU1 boundaries and policy wiring. If it does not, reject and record rather than create a policy just for an experiment. Consider guard simplification or another independently justified family.
- A6.15.3: only then assess guarded FMA as its own experiment, with explicit target feature contract and independently qualified numerical/flag domain. Existing compare_native_fma.py is a control. Fused rounding differs from separate product rounding; a finite final sum does not prove intermediate range/sticky equivalence. Check product overflow, underflow, sign, latch and cancellation before admission. Reject generic lowering to libcall or unqualified expansion; no emitter-host CPUID as a proxy for execution target.
- A6.15.4: if a production policy is justified, allocate a collision-free semantic identity and ABI after auditing all consumers (EE/VU translators, metadata, runtime query, AOT loader/cache, ORC and parent generation/provenance). Negative tests for stale identity, cross-policy native libraries and missing capabilities. Parent changes need explicit authorisation; no silent compatibility/default changes.

## Acceptance matrix

Use actual production IR from scalar and packed fixtures at emitter O0/O3 and generic x86-64/v3, matching compiler and target settings; retain IR hashes, symbols, object sizes, disassembly, calls, stack references, admission counts and repeat timings. Include every exponent boundary, all signed zero and exponent-zero payload classes, exponent-255 patterns, product/ACC latch masks 0..15, lane permutations, mixed eligibility, subtraction and near cancellation, active masks 0..15, VF0 and ACC writes, broadcast and Q operands. Compare all observable defined state within policy; exact refusal fields, control state, guest PC/reason, callback trace and preservation of inactive lanes. Use strict/V5 and V9r1 as independent reference anchors; only explicitly documented numeric differences allowed for the new policy. Require ps2autotests and matched retail replay at A6.20 before default selection or throughput claims. Static object reduction is not a performance measurement.

No implementation, compilation, new policy identifier/ABI, test execution, parent change or new native performance claim in A6.15.0. Next publish/qualify PCPYH, close A6.14, then execute the isolated A6.15.1 candidate against existing V9r1 helpers.

## A6.15.0a — Baseline-only MAC admission qualification harness

Previous A6.14 production run 48621953089 completed successfully. Its build log now explicitly confirms 8,512 matched PMFHL state comparisons, 41,920 PSLLVW/PSRLVW native executions and 20,960 PSRAVW native executions; PLZCW artifact reports 3,040 matched comparisons. Published queue is 7ca4dc77809ac96f4cbd33179aadd3c850a9d041. PCPYH awaits new run 48623826088; no final A6.14 closure yet.

Add tests/tools/qualify_mac_admission_baseline.py, a standalone development-only harness. Compile the actual current V9r1 helper selectors with their cumulative definitions, not a recreated arithmetic helper. Test MADD/MSUB with arbitrary four-lane latch bits. Independently derive operand-range and rounded-product cancellation admission, compare each lane to the installed scalar guard, require packed admission iff all lanes pass, require exact full result tuple against the existing prior helper for any refused group and against admitted scalar outputs plus zero event tuple for all-admitted groups. The independent admission uses an exact binary64 product followed by binary32 packing only after raw-bit admission; this assumes round-to-nearest-even host execution. The comparison is helper-level, not architectural state or retail throughput.

Corpus per operation: 80 directed mask/reason combinations (all 16 masks for each of five refusal classes), 480 single-position exponent/sign/payload combinations, and 256 deterministic random groups, total 816 groups. Eight compiled configurations (two operations, generic/v3, O0/O3) plan 6,528 group comparisons and 26,112 scalar admission comparisons. Keep IR hash, object metrics, disassembly and all sixteen mask counts. Invoke from repository root with python3 tests/tools/qualify_mac_admission_baseline.py --output mac-admission-baseline on a qualified x86-64-v3 Linux host. No CI workflow change, no production candidate, no timing claim; the new tool has not been compiled or executed in this preparatory batch. Validate it before adding a mixed candidate. Future timing must measure baseline/candidate separately from the qualification wrappers. PCPYH acceptance remains first; A6.15.1 is gated on A6.14 closure.

## A6.15.1 — Mixed-lane non-fused MAC: reject on measured cost

Production evidence source: run 48623826088, published 7ca4dc77809ac96f4cbd33179aadd3c850a9d041, efu-combined artifact 16442658133. ZIP SHA256 6f31aca5481fa8b1a422da7a57ecdfd7ddeb537bf9ee5973e80ddb81ee3d14d0 and CRC verified. Extracted transitive 12-symbol helper/declaration closure from efu-combined/combined-ee.ll (SHA256 a8e5fba306e91ef6ccee0b382766e92517bd4bc9f4007e6827fada8ab70234c3). Compiled actual emitted V9r1 arithmetic helper bodies with local Clang 17.0.0 (Swift LLVM 10999b6d034fe318f3d56c83bddb6572593a8bb0), generic x86-64/v3, O0/O3, PIC, non-fused. Original Windows-target module layout was not carried into the extracted Linux helper experiment. AMD EPYC 9V74 cloud CPU. Direct repository checkout failed DNS resolution; baseline qualification used locally reconstructed equivalent wrappers/corpus against the artifact, not a literal execution of the queued source-based selector harness.

Baseline: all 6,528 whole-vector tuples and 26,112 scalar admission checks passed; all 16 masks present for both operations on all four target/opt combinations. Candidate transforms the existing packed guard into a per-lane predicate, sanitizes refused inputs before FP, preserves separate rounded product, applies per-lane cancellation, and merges every tuple field against one existing prior helper call when needed. Candidate 6,528 full result tuples and exact admission masks passed. Across repeated configurations, 2,776 all-admitted, 1,028 none-admitted, 2,724 mixed groups. 128 lane-result differences relative to V9r1 (18 MADD and 14 MSUB per target/opt configuration), maximum observed magnitude-encoding distance one, no sign/zero/overflow/underflow/sticky differences in this corpus. No FMA emitted. No universal numeric bound or full architectural qualification claimed.

| Operation | Generic O0 insns/bytes | Generic O3 | v3 O0 | v3 O3 |
| --- | --- | --- | --- | --- |
| MADD | 159/744 -> 212/1011 | 107/475 -> 152/673 | 139/738 -> 182/962 | 85/371 -> 123/536 |
| MSUB | 159/745 -> 215/1027 | 108/484 -> 153/682 | 139/738 -> 183/966 | 86/376 -> 124/540 |

GNU objdump instruction counts include any trailing alignment instructions in the symbol disassembly range; bytes from nm -S symbol sizes. Guard-inclusive native loop timings, O3, fixed corpus grouped by independent admission mask, 7 alternating baseline/candidate repeats of approximately 200,000 calls each after warmup, median ns/call (includes identical indirect call, input loads and checksum loop). Separate product and sum, ordinary host environment, unpinned cloud CPU, no alternative rounding or FTZ/DAZ test:

| Operation / target | All admitted | None admitted | Mixed |
| --- | --- | --- | --- |
| MADD generic | 4.976 -> 6.782 | 41.722 -> 46.998 | 30.016 -> 37.040 |
| MADD v3 | 4.846 -> 6.234 | 26.889 -> 31.758 | 15.054 -> 19.466 |
| MSUB generic | 5.133 -> 8.186 | 41.844 -> 46.438 | 30.350 -> 35.248 |
| MSUB v3 | 4.582 -> 5.936 | 25.974 -> 35.262 | 16.734 -> 20.234 |

Reject: all 12 measured timing configurations regress, and all static wrapper sizes increase. Mixed fallback computes the prior full vector anyway. More admitted lanes alone do not buy lower execution cost. No production integration, new identity or ABI; do not repeat this candidate without a distinct cheaper fallback design and actual workload evidence.

Retain reproducibility driver tests/tools/qualify_mac_mixed.py, which reuses the baseline harness corpus/wrappers and consumes actual emitted V9r1 combined IR (extract from cited artifact; invoke with --module and --output). The local measurements used equivalent standalone scripts; the refactored queued driver itself has not yet been executed. No CI wiring. Next A6.15.2: assess a distinct cheaper all-admitted guard or advance to the separately gated FMA experiment if no independently justified guard improvement remains; no mixed-lane promotion.

## A6.15.2 — Exact packed zero-sanitization mask

Use the same emitted V9r1 closure and corpus as A6.15.1 (artifact 16442658133; original combined EE IR SHA256 a8e5fba306e91ef6ccee0b382766e92517bd4bc9f4007e6827fada8ab70234c3). Two alternatives measured locally using Clang 17.0.0 and GNU objdump/nm: combine the cancellation sign predicate with the biased exponent distance using a sign-bit tag, or select a signed-zero preservation mask before ANDing the operand. The sign-tag predicate is exactly equivalent over all 131,072 exponent/sign classes but increases packed O3 wrapper size on both targets; reject. The scalar zero-mask version also increases O3 scalar probe size (MADD 78/270 -> 81/283; MSUB 79/276 -> 82/293 instructions/bytes); retain scalar source unchanged.

Select packed-only zero masking. For exponent zero, x & 0x80000000 equals the former selected signed-zero result; otherwise x & 0xffffffff equals x. This is algebraically exact for every defined input, including signed zero, arbitrary exponent-zero payload and exponent-255 (still refused before FP). No range, latch, cancellation, arithmetic, rounding, fallback, flags, intermediate sticky, target contract, or policy change. Local comparison against identical extracted helper closure: 6,528 matched full packed tuples and admissions, 26,112 unchanged scalar control comparisons across eight configs; each baseline/candidate also passes the independent admission and prior/native tuple checks. All 16 masks covered, no mismatches. Separate sign-tag and combined scalar/packed mask probes also passed their corresponding matched corpora. No FMA added.

| Operation | Generic O0 insns/bytes | Generic O3 | v3 O0 | v3 O3 |
| --- | --- | --- | --- | --- |
| MADD | 158/744 -> 160/759 | 106/475 -> 96/421 | 138/738 -> 139/741 | 84/371 -> 84/365 |
| MSUB | 158/745 -> 159/755 | 107/484 -> 97/427 | 138/738 -> 139/741 | 85/376 -> 85/369 |

Counts use GNU objdump --disassemble=baseline (excludes trailing alignment outside the symbol) and nm -S sizes; differs by one instruction from earlier whole-disassembly count convention. Small O0 increases accepted for O3 static improvement. O3 native loop median ns/call, 9 interleaved repeats of approximately one million calls each, existing corpus grouped by admission, unpinned cloud host:

| Operation / target | All | None | Mixed |
| --- | --- | --- | --- |
| MADD generic | 5.192 -> 4.774 | 39.875 -> 39.327 | 28.684 -> 26.898 |
| MADD v3 | 4.448 -> 4.364 | 25.502 -> 26.168 | 15.912 -> 16.656 |
| MSUB generic | 5.948 -> 5.370 | 42.836 -> 43.738 | 29.560 -> 27.019 |
| MSUB v3 | 4.706 -> 4.819 | 26.642 -> 26.366 | 16.009 -> 16.231 |

Generic admitted path improves 8.1–9.7%; v3 near parity with small regressions and improvements. No claim of significant v3 timing gain or retail benefit. Promote packed-only candidate on exact equivalence and generic O3 reduction (ten instructions, 54/57 bytes); existing semantic identities unchanged.

Add development comparison tests/tools/qualify_mac_zero_mask.py to existing V9r1 CI job after combined module emission. It restores only the previous three sanitizer expressions in the actual candidate emitted helper closure, compiles both with matched flags, uses existing independent checks and exact cross-variant tuples/admission, and retains objects/IR/results in efu-combined. No additional core build or job. Local measurements used equivalent standalone wrappers/scripts against retained production artifact; new committed CI driver and full production modules still require hosted qualification. Parent remains untouched. Next A6.15.3: distinct target-gated FMA assessment only if evidence supports it; no policy/ABI change in this batch.

## A6.15.3 — Guard-preserving FMA: reject this candidate

Local helper-level experiment against the retained actual V9r1 emitted closure (artifact 16442658133, combined-ee.ll SHA256 a8e5fba306e91ef6ccee0b382766e92517bd4bc9f4007e6827fada8ab70234c3), with A6.15.2 packed-only sanitizer applied. Clang 17, generic x86-64 and x86-64-v3, O0/O3, PIC, explicit llvm.fma.v4f32 on the admitted packed MAC path only, original non-fused rounded product retained for exact cancellation guard. MSUB uses negated first multiplicand. Same latch, raw-bit admission, prior fallback and tuple. Generic artifact deliberately links libm for experiment only; no generic production FMA admission. Local CPU supports FMA. No changes to actual production policy or code.

4912 groups per configuration (816 previous corpus + 4096 directed random exponent-near-product/sign/latch groups). Eight configurations, 39,296 group comparisons, 25,088 admitted groups (100,352 fused lane results checked against libm fmaf), 14,208 refused groups exact full tuple, all admission decisions equal independent existing guard. 15,084 admitted lane results differ from separate rounding across configurations, maximum observed magnitude encoding distance 1, relative difference 1.192027e-7; no observed sign/zero or O/U/intermediate sticky differences. This is not a universal bound or strict/V5/architectural qualification. Host default rounding/environment only.

| Operation | Generic O0 insns/bytes | Generic O3 | v3 O0 | v3 O3 |
| --- | --- | --- | --- | --- |
| MADD | 160/759 -> 196/980 | 96/421 -> 142/668 | 139/741 -> 141/760 | 84/365 -> 85/370 |
| MSUB | 159/755 -> 198/992 | 97/427 -> 141/678 | 139/741 -> 141/760 | 85/369 -> 86/375 |

Generic candidate has unresolved fmaf in all four object configurations, v3 has one native FMA in each wrapper. Non-fused baseline has neither. Retaining rounded multiply for the guard means FMA does not replace the two arithmetic instructions with one. GNU objdump symbol-only counts and nm -S sizes. v3 O3 native-loop timing (seven alternating repeats, approximately 500,000 calls per repeat per group, identical indirect-call/checksum loop, unpinned cloud CPU), median ns/call:

| Operation | All admitted | None admitted | Mixed |
| --- | --- | --- | --- |
| MADD | 4.159 -> 4.181 | 26.903 -> 24.975 | 14.773 -> 15.251 |
| MSUB | 4.635 -> 4.343 | 27.956 -> 27.693 | 16.386 -> 17.580 |

Small mixed results and run-to-run variance, no consistent speed benefit, all symbol sizes grow, new rounding semantics. Reject guard-preserving FMA; do not allocate a policy or ABI. A distinct future FMA experiment would require a proved pre-product cancellation admission domain, intermediate event/latch preservation, explicit execution-target/FP-environment identity, and measured advantage. Do not reopen solely because host supports FMA. Retain a development-only static/correctness reproduction tool qualify_mac_guarded_fma.py consuming the existing emitted artifact or a later mask-qualified module; local equivalent standalone experiment executed, committed refactoring not executed. No CI wiring. Proceed to A6.15 closure following A6.15.2 hosted evidence, then A6.16 COP2 synchronization admission audit; no parent change or throughput claim.

## A6.15.4 — Hosted packed zero-mask acceptance and closure

Hosted source: [run 48627997322](https://github.com/twist84/R5900-LLVM-IR/actions/runs/48627997322), head `fadf94aa065db0d0ee20c096c5eca07817fc711d`, tree `6d95c8ad03091ea15e35b368cd1d5367d1860ebe`. The fmac-native-efu job and its exact committed packed zero-mask qualification step succeeded. Artifact [16446322330 (efu-combined)](https://github.com/twist84/R5900-LLVM-IR/actions/runs/48627997322/artifacts/16446322330), 828344 bytes, archive SHA256 d6c66c9fccc124256ad9d7774473277ce579d9a4385c2ddaeceae059e6acea93 matched GitHub metadata, all ZIP CRCs valid. Actual combined-ee.ll SHA256 6659530cffb06faa437402131157f2a9884534c5797837077e8c68e4a619b876 matches mac-zero-mask/results.json. All 16 retained wrapper IR SHA256s matched; independent local GNU nm/objdump inspection of all 16 retained objects reproduced each reported wrapper instruction count and symbol size and found no FMA instructions or fmaf reference. The committed driver ran under Ubuntu Clang 21.1.8 (6ubuntu1), x86_64 Linux, generic/v3 O0/O3, explicit -ffp-contract=off.

The driver restores only the three preceding packed sanitizers from actual emitted IR; both variants independently qualify against the scalar admission predicate and prior tuple on refusal. Eight matched configurations: 6528 exact packed groups (3752 refused groups), 26112 unchanged scalar controls, all 16 admission masks present in every configuration; exact cross-variant complete tuple and packed admission. No mismatches. Policy header blob f6a0a558cf92bb4e3f5e8ccf6edfb00806fe26ad unchanged relative to pre-mask f83f92c0fa08711f3f8bee73cbc4595bd3c32ca4. Hosted EE translator/metadata/runner identity native-efu-x86-64-v9r1 and VU1 ABI 0x8000001e passed; current native library admitted, 11 obsolete/opposite variants refused.

| Operation | Generic O0 insns/bytes | Generic O3 | v3 O0 | v3 O3 |
| --- | --- | --- | --- | --- |
| MADD | 156/738 -> 153/726 | 106/475 -> 96/421 | 138/738 -> 139/741 | 84/369 -> 84/363 |
| MSUB | 156/739 -> 153/727 | 107/484 -> 97/427 | 138/738 -> 139/741 | 85/374 -> 85/367 |

Generic O3 reproduces the local Clang 17 results exactly (10 fewer instructions; 11.37%/11.78% fewer wrapper bytes). Generic O0 improves on hosted compiler; v3 O0 small growth and O3 equal instruction counts with 6/7 fewer bytes. Hosted qualification has no timing measurement; local guard-inclusive timings in A6.15.2 are separate, not extrapolated to hosted or retail performance. No new runtime tests executed locally for this closure; independent artifact inspection only. At evidence inspection the overall workflow was still running; this is targeted hosted acceptance, not a claim of full CI completion.

Close selected A6.15 helper optimisation work: retain exact packed-only zero masking; mixed-lane MAC and guard-preserving FMA remain rejected. No new policy, ABI, default, parent pin, or retail performance claim. Combined production/runtime and ps2autotests acceptance remains A6.20. Next A6.16.1 production synchronization inventory and explicit host-effect audit; no implementation of elision or parent capability without separate proof and authorization.
