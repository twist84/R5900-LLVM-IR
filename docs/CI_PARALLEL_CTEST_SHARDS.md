# Parallel CTest CI shards

The [Build and test workflow](../.github/workflows/ci.yml) builds once on Linux, retaining its release configuration, LLVM Python binding and `ee-recomp-linux` tool artifact. It uploads the configured build and Python virtual environment in a tarball preserving executable bits and symlinks.

Seven independent test jobs with `needs: build` use the same archive:

- `game-0` through `game-3`: one native integration test each (`game_runner_end_to_end_0` through `game_runner_end_to_end_3`).
- `fast-0`, `fast-1`, `fast-2`: all other configured CTest tests, sorted and partitioned by index modulo three.

Each job checks out source, restores the build at the same workspace path and invokes CTest without rebuilding. [The selector](../tools/ci/ctest_shard.py) uses the JSON listing, checks mandatory game tests and exhaustive nonoverlapping coverage, and selects exact names. The matrix uses `fail-fast: false`; every shard uploads JUnit and LastTest.log. The workflow passes only if all seven shards pass.

Verified pre-merge [Build and test 45663177622](https://github.com/twist84/MIPS-To-LLVM-IR-To-C/actions/runs/45663177622): 57 + 57 + 56 fast tests and four game tests = **174/174 passed**. Native WebGPU, SIF DMA and OpenPS2BIOS ROM0 have separate workflows. The [Original ps2autotests workflow](PS2AUTOTESTS.md) independently builds its two tools and runs six observational groups covering all 55 original ELFs; its score is not part of the CTest count.

Run a shard locally after building:

```bash
python3 tools/ci/ctest_shard.py --build-dir build --shard fast-0
python3 tools/ci/ctest_shard.py --build-dir build --shard game-0
```

## Standalone qualification tiers

Ordinary commits run the strict Linux production build, targeted native
regressions, strict P/Q and native-library admission, retained VU1 pilot
differentials without timing matrices, and Linux ELF symbol strides.
The synthetic graph/decoded region tests remain part of the pipeline test.

- `ARITHMETIC:` or `[ARITHMETIC]`: add all five non-strict policy
  producers, matched combined modules and cross-policy admission.
- `EXPERIMENTS:` or `[EXPERIMENTS]`: add historical candidate
  comparisons and isolated pilot timing/object qualification, including
  rejected candidates; also enables arithmetic.
- `WINDOWS:` or `[WINDOWS]`: add Windows ELF symbol-stride validation.
- `ALL:` or `[ALL]`, or manual dispatch: all previous standalone jobs
  and experimental measurements.
- `DOCS:` or `[DOCS]`: skip baseline and optional validation; never
  publish a mixed code queue under this prefix.

Both PR title and exact head commit subject are considered. The published
A6 measurements remain tied to their original revisions; do not interpret
skipped suites as qualification of the new revision. Select ARITHMETIC
for changes to arithmetic or policy identity, EXPERIMENTS for new pilot
measurements, and ALL before full acceptance. All earlier qualification
commands are retained for explicit reproduction.
