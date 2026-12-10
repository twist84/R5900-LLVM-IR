"""Measure bit-256 AOT dispatch and transactional XGKICK boundaries."""
import argparse
import hashlib
import json
import pathlib
import statistics

from compare_fmac_codegen import discover_tools, run


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    fixture = args.fixture.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, _ = discover_tools()
    report = {"clang": run([clang, "--version"]), "rows": []}
    for pilot in ("off", "on"):
        run([fixture, "mac-kick-emit", out / (pilot + ".ll"), pilot])
    for arch in ("x86-64", "x86-64-v3"):
        for opt in (0, 3):
            libraries = []
            for pilot in ("off", "on"):
                ir = out / (pilot + ".ll")
                lib = out / f"{pilot}-{arch}-O{opt}.so"
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-ffp-contract=off", "-O" + str(opt), "-shared", "-fPIC",
                     "-x", "ir", ir, "-o", lib])
                libraries.append(lib)
            data = json.loads(run([fixture, "mac-kick-qualify", *libraries]))
            assert data["checks"] == 4
            assert len(data["samples"]) == 14
            assert {(s["repeat"], s["pilot"]) for s in data["samples"]} == {
                (r, p) for r in range(7) for p in range(2)}
            assert all(s["elapsed_ns"] > 0 for s in data["samples"])
            n = data["invocations_per_sample"]
            assert n == 512
            paired = {}
            for sample in data["samples"]:
                paired.setdefault(sample["repeat"], {})[sample["pilot"]] = sample["elapsed_ns"]
            ratios = [100 * (1 - row[1] / row[0]) for row in paired.values()]
            report["rows"].append(dict(arch=arch, opt=opt, **data,
                paired_median_reduction_pct=statistics.median(ratios),
                median_ns_per_call={str(p): statistics.median(
                    s["elapsed_ns"] / n for s in data["samples"] if s["pilot"] == p)
                    for p in (0, 1)},
                library_sha256=[hashlib.sha256(p.read_bytes()).hexdigest() for p in libraries]))
            (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
