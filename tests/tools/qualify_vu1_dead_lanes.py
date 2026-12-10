"""Matched baseline versus bit-2048 adjacent upper lane write elimination."""
import argparse
import hashlib
import json
import pathlib
import re
import sys

from compare_fmac_codegen import discover_tools, run
from qualify_vu1_residency import compile_metrics

CASES = ("lane-liveness", "integer", "normal", "wrap", "stores", "acc", "flags", "q")


def counts(ir):
    guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
    masks = [int(x) for x in re.findall(r"; dead upper lanes (\d+)", guest)]
    acc = [int(x) for x in re.findall(r"; dead ACC latch lanes (\d+)", guest)]
    return dict(dead_masks=masks, acc_masks=acc,
                dead_lanes=sum(x.bit_count() for x in masks),
                dead_latch_lanes=sum(x.bit_count() for x in acc),
                status_loads=guest.count("load i32, ptr %status, align 4"),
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
    report = dict(clang=run([clang, "--version"]), objdump=run([objdump, "--version"]),
                  ir_pairs=[], rows=[])
    for case in CASES:
        states, texts, pairs = [], [], []
        for pilot, option in ((False, ""), (True, "--dead-lanes")):
            stem = case + ("-lanes" if pilot else "-baseline")
            ir = out / (stem + ".ll")
            expected = run([fixture, ir, case] + ([option] if option else []))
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
        assert baseline["dead_lanes"] == baseline["dead_latch_lanes"] == 0, case
        for field in ("status_loads", "status_stores"):
            assert baseline[field] == candidate[field], (case, field)
        if case == "lane-liveness":
            # Three VF overwrites (15,5,10), two ACC overwrites (15,5).
            assert candidate["dead_masks"] == [15, 5, 10, 15, 5], candidate
            assert candidate["acc_masks"] == [15, 5], candidate
        if case in ("integer", "flags", "q"):
            assert texts[0] == texts[1], case
        report["ir_pairs"].append(dict(case=case, baseline=baseline, candidate=candidate))
        (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    differential = pathlib.Path(__file__).resolve().parents[1] / "smoke" / "test_vu1_integer_ir_runtime.py"
    variants = [case + suffix for case in CASES for suffix in ("", "-dead-lanes")]
    log = run([sys.executable, differential, fixture, *variants])
    (out / "differential.txt").write_text(log, encoding="utf-8")
    assert "VU1 integer LLVM interpreter differential: PASS" in log
    report["fixture_differential_executions"] = len(variants) * 2
    report["status"] = "passed"
    (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
