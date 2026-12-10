"""Matched production PCPYH and pixel conversion state/codegen qualification."""
import argparse
import hashlib
import itertools
import json
import pathlib
import random
import sys

import llvmlite.binding as llvm

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "smoke"))
from ee_diagnostic_stubs import register_ee_diagnostic_stubs
from test_mmi0_extended_ir_runtime import compile_guest, run_case, require
from compare_fmac_codegen import discover_tools, object_metrics, run
from compare_pmfhl_codegen import guest_metrics


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", required=True, type=pathlib.Path)
    parser.add_argument("--candidate", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    for label in ("baseline", "candidate"):
        (out / label).mkdir()
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    register_ee_diagnostic_stubs()
    target = llvm.Target.from_default_triple()
    rng = random.Random(5900)
    mask = (1 << 128) - 1
    patterns = [(0, 0), (mask, mask)]
    patterns.extend((rng.getrandbits(128), 1 << bit) for bit in range(128))
    patterns.extend((rng.getrandbits(128), mask ^ (1 << bit)) for bit in range(128))
    patterns.extend((rng.getrandbits(128), rng.getrandbits(128)) for _ in range(256))
    modes = ("pcpyh", "pext5", "ppac5")
    count = 0
    for op, opt, (suffix, rd) in itertools.product(
            modes, (0, 3), (("", 6), ("_alias_rs", 4), ("_alias_rt", 5), ("_zero", 0))):
        mode = op + suffix
        baseline = compile_guest(args.baseline.resolve(), out / "baseline", mode, opt, target)
        candidate = compile_guest(args.candidate.resolve(), out / "candidate", mode, opt, target)
        for a, b in patterns:
            expected = run_case(baseline[0], mode, a, b, rd)
            actual = run_case(candidate[0], mode, a, b, rd)
            require(actual == expected, f"{mode} O{opt}: complete fixture bytes differ")
            count += 1
        del baseline, candidate
    clang, _, objdump = discover_tools()
    rows = []
    for op, label, opt, arch in itertools.product(
            modes, ("baseline", "candidate"), (0, 3), ("x86-64", "x86-64-v3")):
        ir = out / label / f"{op}_o{opt}.ll"
        raw = ir.read_bytes()
        if op == "pcpyh" and label == "candidate" and opt == 0:
            guest = raw.decode().split("@guest_mmi0_extended_test(", 1)[1].split("\n}", 1)[0]
            require(any("shufflevector <8 x i16>" in line and
                        line.endswith("<i32 0, i32 0, i32 0, i32 0, i32 4, i32 4, i32 4, i32 4>")
                        for line in guest.splitlines()), "PCPYH shuffle missing")
        obj = ir.with_suffix(f".{arch}.o")
        run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
             "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
        assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
        sections = run([objdump, "-h", obj])
        symbols = run([objdump, "-t", obj])
        obj.with_suffix(".asm").write_text(assembly)
        obj.with_suffix(".sections.txt").write_text(sections)
        obj.with_suffix(".symbols.txt").write_text(symbols)
        rows.append(dict(operation=op, variant=label, opt=opt, arch=arch,
                         ir_sha256=hashlib.sha256(raw).hexdigest(),
                         whole_object=object_metrics(assembly, sections),
                         guest=guest_metrics(assembly, symbols, "guest_mmi0_extended_test")))
    require(count == len(patterns) * 24 and len(rows) == 24, "incomplete qualification")
    result = dict(status="passed", patterns=len(patterns), comparisons=count,
                  clang=run([clang, "--version"]), rows=rows)
    (out / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
