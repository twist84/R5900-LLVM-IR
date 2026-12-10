"""Qualify actual emitted VU1 MAC liveness against the strict interpreter.

Reuse existing fixture state and O0/O3 differential. Static ELF object
metrics are not runtime timings or dynamically executed instructions.
"""
import argparse
import hashlib
import json
import pathlib
import re
import sys

from compare_fmac_codegen import discover_tools, run
from qualify_vu1_residency import compile_metrics

CASES = ("normal", "branches", "direct-branches", "acc-branches",
         "flags", "mac-history", "q", "p")


def guest_metrics(ir):
    guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
    calls = [line for line in guest.splitlines()
             if "call { i32, i32 } @vu_flags_reduce(" in line]
    dead = guest.count("; p5q dead MAC packing")
    status_only = sum(line.endswith(", i1 false)") for line in calls)
    live_packed = sum(line.endswith(", i1 true)") for line in calls)
    if dead != status_only or live_packed + status_only != len(calls):
        raise RuntimeError("MAC reduction call/marker mismatch")
    return dict(packed_producers=len(calls), eliminated_packed=dead,
                live_packed=live_packed,
                mac_stores=len(re.findall(r"(?m)^\s*store i32 [^\n]+, ptr %mac, align 4$", guest)),
                status_stores=len(re.findall(r"(?m)^\s*store i32 [^\n]+, ptr %status, align 4$", guest)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    fixture = args.fixture.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    report = {"clang": run([clang, "--version"]),
              "objdump": run([objdump, "--version"]),
              "qualification": "strict VU1 pilot-off/on; static metrics; existing MCJIT differential",
              "rows": [], "ir_pairs": []}
    report_path = out / "results.json"

    for case in CASES:
        states = []
        metrics = []
        for pilot in (False, True):
            stem = case + ("-dead-mac" if pilot else "-default")
            ir = out / (stem + ".ll")
            expected = run([fixture, ir, case] + (["--dead-mac"] if pilot else []))
            words = [int(x) for x in expected.split()]
            if len(words) != 160 + 16384:
                raise RuntimeError(f"{stem}: unexpected state length {len(words)}")
            states.append(words)
            (out / (stem + "-state.txt")).write_text(expected, encoding="utf-8")
            row = guest_metrics(ir.read_text(encoding="utf-8"))
            metrics.append(row)
            for arch in ("x86-64", "x86-64-v3"):
                for opt in (0, 3):
                    report["rows"].append(dict(case=case, pilot=pilot, arch=arch, opt=opt,
                        ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                        **row, **compile_metrics(clang, objdump, ir, arch, opt)))
                    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
        if states[0] != states[1]:
            raise RuntimeError(f"{case}: interpreter state changed with pilot")
        baseline, candidate = metrics
        removed = candidate["eliminated_packed"]
        if (baseline["eliminated_packed"] != 0 or
                baseline["packed_producers"] != candidate["packed_producers"] or
                baseline["mac_stores"] - candidate["mac_stores"] != removed or
                baseline["status_stores"] != candidate["status_stores"]):
            raise RuntimeError(f"{case}: inconsistent emitted MAC/STATUS changes")
        if case in ("normal", "branches", "acc-branches") and removed != 0:
            raise RuntimeError(f"{case}: straight-line or indirect proof unexpectedly admitted")
        if case in ("direct-branches", "mac-history") and removed == 0:
            raise RuntimeError(f"{case}: fixture did not exercise MAC elimination")
        report["ir_pairs"].append(dict(case=case, baseline=baseline, candidate=candidate))

    differential = pathlib.Path(__file__).resolve().parents[1] / "smoke" / "test_vu1_integer_ir_runtime.py"
    variants = [variant for case in CASES for variant in (case, case + "-dead-mac")]
    log = run([sys.executable, differential, fixture, *variants])
    (out / "differential.txt").write_text(log, encoding="utf-8")
    if "VU1 integer LLVM interpreter differential: PASS" not in log:
        raise RuntimeError("missing interpreter differential completion marker")
    report["fixture_differential_executions"] = len(variants) * 2
    report["status"] = "passed"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
