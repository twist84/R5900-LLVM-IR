"""Qualify isolated cross-pair SSA pilot; preserve per-pair execution and stores."""
import argparse
import hashlib
import json
import pathlib
import re
import sys

from compare_fmac_codegen import discover_tools, run
from qualify_vu1_residency import compile_metrics

CASES = ("mac-history", "region-wrap", "region-loop", "flags", "normal", "branches", "direct-branches")


def inventory(ir):
    guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
    blocks = re.findall(r"(?m)^pair_(\d+):$", guest)
    assert len(set(blocks)) == len(blocks), blocks
    forwarded = []
    predecessors = {}
    for pc in blocks:
        body = guest.split("body_" + pc + ":\n", 1)[1].split("next_" + pc + ":\n", 1)[0]
        if "; region SSA predecessor" in body:
            forwarded.append(int(pc))
    for pc in forwarded:
        # Count actual incoming branch destinations including the switch.
        # The prior pair's unconditional next edge must be the only one.
        edges = re.findall(r"label %pair_" + str(pc) + r"(?!\d)", guest)
        assert len(edges) == 1, (pc, edges)
        edge = re.search(r"next_(\d+):\n  br label %pair_" + str(pc) + r"\n", guest)
        assert edge, pc
        predecessor = int(edge.group(1))
        assert blocks.index(str(predecessor)) + 1 == blocks.index(str(pc)), (predecessor, pc)
        predecessors[pc] = predecessor
    return dict(forwarded=forwarded, predecessors=predecessors,
                pair_pcs=sorted(map(int, blocks)), pair_count=len(blocks),
                budgets=len(re.findall(r"pair_\d+:\n[^\n]+\n[^\n]*icmp ult i32", guest)),
                vf_acc_vector_loads=len(re.findall(r"load <4 x i32>, ptr %(?:vf_local_\d+|acc_local)", guest)),
                stores=len(re.findall(r"(?m)^\s*store ", guest)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    fixture, out = args.fixture.resolve(), args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    report = dict(clang=run([clang, "--version"]), objdump=run([objdump, "--version"]),
                  ir_pairs=[], rows=[])
    for case in CASES:
        states, texts, metrics = [], [], []
        for pilot in (False, True):
            stem = case + ("-region" if pilot else "-baseline")
            ir = out / (stem + ".ll")
            expected = run([fixture, ir, case] + (["--region-ssa"] if pilot else []))
            words = [int(x) for x in expected.split()]
            assert len(words) == 160 + 16384
            states.append(words)
            (out / (stem + "-state.txt")).write_text(expected, encoding="utf-8")
            text = ir.read_text(encoding="utf-8")
            texts.append(text)
            info = inventory(text)
            metrics.append(info)
            for arch in ("x86-64", "x86-64-v3"):
                for opt in (0, 3):
                    report["rows"].append(dict(case=case, pilot=pilot, arch=arch, opt=opt,
                        ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                        **info, **compile_metrics(clang, objdump, ir, arch, opt)))
        assert states[0] == states[1], case
        base, candidate = metrics
        assert not base["forwarded"], case
        assert base["pair_pcs"] == candidate["pair_pcs"], case
        assert base["pair_count"] == candidate["pair_count"], case
        assert base["budgets"] == candidate["budgets"] == base["pair_count"], case
        assert base["stores"] == candidate["stores"], case
        if case in ("normal", "branches", "direct-branches"):
            assert texts[0] == texts[1], case
        if case == "region-wrap":
            assert 0 in candidate["forwarded"], candidate
            assert candidate["vf_acc_vector_loads"] < base["vf_acc_vector_loads"], candidate
        if case == "region-loop":
            assert len(candidate["forwarded"]) >= 4, candidate
            assert candidate["vf_acc_vector_loads"] < base["vf_acc_vector_loads"], candidate
        report["ir_pairs"].append(dict(case=case, baseline=base, candidate=candidate))
        (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    differential = pathlib.Path(__file__).resolve().parents[1] / "smoke" / "test_vu1_integer_ir_runtime.py"
    variants = [case + suffix for case in CASES for suffix in ("", "-region-ssa")]
    log = run([sys.executable, differential, fixture, *variants])
    (out / "differential.txt").write_text(log, encoding="utf-8")
    assert "VU1 integer LLVM interpreter differential: PASS" in log
    report["fixture_differential_executions"] = len(variants) * 2
    report["status"] = "passed"
    (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
