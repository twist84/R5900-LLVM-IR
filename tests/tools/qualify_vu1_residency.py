"""Measure real VU1 fixture modules with the existing bit-1 pilot on/off."""
import argparse
import hashlib
import json
import pathlib
import re
import sys

from compare_fmac_codegen import discover_tools, object_metrics, run

CASES = ("normal", "stores", "acc", "acc-branches")


def symbol_bytes(obj, symbol):
    listing = run(["nm", "-S", "--defined-only", obj])
    matches = re.findall(r"(?m)^\s*[0-9a-fA-F]+\s+([0-9a-fA-F]+)\s+[Tt]\s+"
                         + re.escape(symbol) + r"\s*$", listing)
    if len(matches) != 1:
        raise RuntimeError(f"{obj}: expected one sized {symbol} symbol")
    return int(matches[0], 16)


def compile_metrics(clang, objdump, ir, arch, opt):
    obj = ir.with_suffix(f".{arch}.O{opt}.o")
    run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
         "-ffp-contract=off", "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "-h", obj])
    obj.with_suffix(".asm").write_text(asm, encoding="utf-8")
    obj.with_suffix(".sections.txt").write_text(sections, encoding="utf-8")
    result = object_metrics(asm, sections)
    result["guest_symbol_bytes"] = symbol_bytes(obj, "ee_vu1_program")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    fixture = args.fixture.resolve()
    clang, _, objdump = discover_tools()
    report = {"clang": run([clang, "--version"]), "objdump": run([objdump, "--version"]),
              "qualification": "strict fixture, existing interpreter differential",
              "rows": []}
    report_path = out / "results.json"
    for case in CASES:
        states = []
        for pilot in (False, True):
            stem = case + ("-cache" if pilot else "-default")
            ir = out / (stem + ".ll")
            expected = run([fixture, ir, case] + (["--register-cache"] if pilot else []))
            words = [int(x) for x in expected.split()]
            if len(words) != 160 + 16384:
                raise RuntimeError(f"{stem}: unexpected interpreter state length {len(words)}")
            (out / (stem + "-state.txt")).write_text(expected, encoding="utf-8")
            states.append(words)
            text = ir.read_text(encoding="utf-8")
            if pilot and case == "normal" and "; partial vector SSA reuse" not in text:
                raise RuntimeError("normal cache fixture did not exercise partial-vector reuse")
            for arch in ("x86-64", "x86-64-v3"):
                for opt in (0, 3):
                    row = dict(case=case, pilot=pilot, arch=arch, opt=opt,
                               ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                               **compile_metrics(clang, objdump, ir, arch, opt))
                    report["rows"].append(row)
                    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
        if states[0] != states[1]:
            raise RuntimeError(f"{case}: interpreter fixture state changed with pilot")
    differential = pathlib.Path(__file__).resolve().parents[1] / "smoke" / "test_vu1_integer_ir_runtime.py"
    selected = [variant for case in CASES for variant in (case, case + "-cache")]
    log = run([sys.executable, differential, fixture, *selected])
    (out / "differential.txt").write_text(log, encoding="utf-8")
    if "VU1 integer LLVM interpreter differential: PASS" not in log:
        raise RuntimeError("missing interpreter differential completion marker")
    report["fixture_differential_executions"] = len(selected) * 2
    report["status"] = "passed"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
