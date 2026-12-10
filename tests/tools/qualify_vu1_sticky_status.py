"""Matched bit-256 baseline versus bit-256+1024 straight-line sticky reduction."""
import argparse
import hashlib
import json
import pathlib
import re
import sys

from compare_fmac_codegen import discover_tools, run
from qualify_vu1_residency import compile_metrics

CASES = ("integer", "normal", "wrap", "stores", "acc", "conversions", "flags", "q")


def counts(ir):
    guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
    return dict(status_loads=guest.count("load i32, ptr %status, align 4"),
                status_stores=len(re.findall(r"(?m)^\s*store i32 [^\n]+, ptr %status, align 4$", guest)),
                dead_mac=guest.count("; p5q dead MAC packing"),
                projected=guest.count("; projected FMAC current STATUS"),
                sticky_calls=guest.count("call i32 @vu_status_sticky("),
                full_calls=guest.count("call { i32, i32 } @vu_flags_reduce("))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    fixture = args.fixture.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    report = dict(clang=run([clang, "--version"]), objdump=run([objdump, "--version"]),
                  ir_pairs=[], rows=[])
    for case in CASES:
        states, texts, pairs = [], [], []
        for pilot, option in ((False, "--dead-mac"), (True, "--sticky-status")):
            stem = case + ("-sticky" if pilot else "-baseline")
            ir = out / (stem + ".ll")
            expected = run([fixture, ir, case, option])
            words = [int(x) for x in expected.split()]
            assert len(words) == 160 + 16384
            states.append(words)
            (out / (stem + "-state.txt")).write_text(expected, encoding="utf-8")
            ir_text = ir.read_text(encoding="utf-8")
            texts.append(ir_text)
            metrics = counts(ir_text)
            pairs.append(metrics)
            for arch in ("x86-64", "x86-64-v3"):
                for opt in (0, 3):
                    report["rows"].append(dict(case=case, pilot=pilot, arch=arch, opt=opt,
                        ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                        **metrics, **compile_metrics(clang, objdump, ir, arch, opt)))
        assert states[0] == states[1], case
        baseline, candidate = pairs
        assert baseline["dead_mac"] == candidate["dead_mac"], case
        assert baseline["projected"] == baseline["sticky_calls"] == 0, case
        for field in ("status_loads", "status_stores"):
            assert baseline[field] == candidate[field], (case, field)
        if case in ("integer", "flags", "q"):
            assert texts[0] == texts[1], case
            assert candidate["projected"] == 0, case
        else:
            projected = candidate["projected"]
            assert projected == candidate["sticky_calls"] == baseline["dead_mac"] > 0, case
            assert baseline["full_calls"] - candidate["full_calls"] == projected, case
        report["ir_pairs"].append(dict(case=case, baseline=baseline, candidate=candidate))
        (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    differential = pathlib.Path(__file__).resolve().parents[1] / "smoke" / "test_vu1_integer_ir_runtime.py"
    variants = [case + suffix for case in CASES for suffix in ("-dead-mac", "-sticky-status")]
    log = run([sys.executable, differential, fixture, *variants])
    (out / "differential.txt").write_text(log, encoding="utf-8")
    assert "VU1 integer LLVM interpreter differential: PASS" in log
    report["fixture_differential_executions"] = len(variants) * 2
    report["status"] = "passed"
    (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
