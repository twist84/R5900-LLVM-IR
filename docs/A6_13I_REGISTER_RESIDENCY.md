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
