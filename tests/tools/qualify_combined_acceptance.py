"""Matched production IR code size, pipeline and AOT acceptance report."""
import argparse
import csv
import hashlib
import itertools
import json
import pathlib

from compare_fmac_codegen import discover_tools, object_metrics, run
from test_vu1_cross_policy import POLICIES

MODULES = ("combined-ee", "vu1-conversions", "vu1-acc", "vu1-q", "vu1-p")
TARGETS = ("x86-64", "x86-64-v3")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=pathlib.Path, required=True)
    parser.add_argument("--admission", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    clang, _, objdump = discover_tools()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    admission = json.loads(args.admission.read_text())
    if (admission["positive"], admission["negative"]) != (6, 30):
        raise RuntimeError("incomplete cross-policy admission")
    expected = set(itertools.product(("q", "p"), (0, 3), (False, True)))
    rows, pipeline, totals = [], [], []
    reference_timing = {}
    for policy, abi in POLICIES.items():
        source = args.artifacts / ("vu1-policy-" + policy) / "combined"
        report = json.loads((source / "pipeline-results.json").read_text())
        if len(report) != len(expected) or {
                (row["case"], row["opt"], row["readiness"]) for row in report} != expected:
            raise RuntimeError(f"{policy}: incomplete pipeline coverage")
        for row in report:
            if row["policy"] != policy or row["state_words"] != 16544:
                raise RuntimeError(f"{policy}: unexpected pipeline identity/layout")
            key = row["case"]
            timing = (row["steps"], row["cycles"])
            if reference_timing.setdefault(key, timing) != timing:
                raise RuntimeError(f"{policy}: timing differs for {key}")
            if policy == "strict" and row["interpreter_differing_words"] != 0:
                raise RuntimeError("strict interpreter state differs")
            if key == "p" and policy == "v9" and row["callbacks"] != 1:
                raise RuntimeError("V9 EFU callback contract differs")
        pipeline.extend(report)
        for module in MODULES:
            ir = source / (module + ".ll")
            text = ir.read_text()
            # P dispatch is selected only under the newest policy.
            if module == "vu1-p" and (
                    ("call i64 @efu_selected(ptr %efu," in text) != (policy == "v9")):
                raise RuntimeError(f"{policy}: incorrect EFU selection")
            digest = hashlib.sha256(ir.read_bytes()).hexdigest()
            for target in TARGETS:
                for opt in (0, 3):
                    directory = out / policy / target / ("O" + str(opt))
                    directory.mkdir(parents=True, exist_ok=True)
                    obj = directory / (module + ".o")
                    run([clang, "--target=x86_64-unknown-linux-gnu",
                         "-march=" + target, "-O" + str(opt), "-ffp-contract=off",
                         "-x", "ir", "-c", ir, "-o", obj])
                    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                    sections = run([objdump, "--section-headers", obj])
                    obj.with_suffix(".asm").write_text(assembly)
                    obj.with_suffix(".sections.txt").write_text(sections)
                    rows.append(dict(policy=policy, abi=abi, module=module,
                                     target=target, opt=opt, ir_sha256=digest,
                                     **object_metrics(assembly, sections)))
    for target in TARGETS:
        for opt in (0, 3):
            baseline = None
            for policy in POLICIES:
                group = [row for row in rows if row["policy"] == policy
                         and row["target"] == target and row["opt"] == opt]
                assert len(group) == len(MODULES)
                total = dict(policy=policy, target=target, opt=opt,
                             instructions=sum(row["instructions"] for row in group),
                             text_bytes=sum(row["text_bytes"] for row in group))
                if baseline is None:
                    baseline = total
                for metric in ("instructions", "text_bytes"):
                    total[metric + "_reduction_pct"] = (
                        100.0 * (1.0 - total[metric] / baseline[metric]))
                totals.append(total)
    with (out / "modules.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    with (out / "totals.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(totals[0]))
        writer.writeheader()
        writer.writerows(totals)
    result = dict(clang=run([clang, "--version"]),
                  objdump=run([objdump, "--version"]),
                  modules=rows, totals=totals, pipeline=pipeline,
                  admission=admission,
                  scope="static fixture code size; not dynamic instruction count or retail speed")
    (out / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(totals, sort_keys=True))


if __name__ == "__main__":
    main()
