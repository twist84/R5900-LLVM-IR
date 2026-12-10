"""Compile the restricted VU0 IALU test prototype and compare real interpreter slices."""
import argparse
import ctypes
import hashlib
import itertools
import json
import pathlib
import tempfile

from compare_fmac_codegen import discover_tools, object_metrics, run


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    fixture = args.fixture.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    report = {"clang": run([clang, "--version"]), "rows": [], "comparisons": 0,
              "timings": [], "timing_unit": "ns per prefix",
              "timing_batch": 128, "timing_repeats": 9,
              "timing_scope": "warm matched fixtures, reset and comparison excluded"}
    report_path = out / "results.json"
    for scenario, count in itertools.product(range(2), (1, 2, 4, 8, 16, 32, 64)):
        stem = out / f"case-{scenario}-{count}"
        run([fixture, stem, scenario, count, 0])
        ir = stem.with_suffix(".ll")
        samples = [(stem.with_suffix(".initial").read_bytes(),
                    stem.with_suffix(".expected").read_bytes())]
        with tempfile.TemporaryDirectory() as td:
            # Keep the original sixteen seeds and add directed boundary seeds.
            for seed in (*range(1, 16), 0xffff, 0x10000, 0x7fffffff,
                         0x80000000, 0xfffffffe, 0xffffffff):
                sample = pathlib.Path(td) / str(seed)
                run([fixture, sample, scenario, count, seed])
                if sample.with_suffix(".ll").read_bytes() != ir.read_bytes():
                    raise RuntimeError("state-dependent IR differs")
                samples.append((sample.with_suffix(".initial").read_bytes(),
                                sample.with_suffix(".expected").read_bytes()))
        for arch, opt in itertools.product(("x86-64", "x86-64-v3"), (0, 3)):
            obj = stem.with_suffix(f".{arch}.O{opt}.o")
            library = obj.with_suffix(".so")
            run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                 "-O" + str(opt), "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
            run([clang, "-shared", obj, "-o", library])
            dll = ctypes.CDLL(str(library))
            fn = dll.probe
            fn.argtypes = [ctypes.c_void_p]
            fn.restype = ctypes.c_uint32
            for seed, (initial, expected) in enumerate(samples):
                if len(initial) != 8800 or len(expected) != len(initial):
                    raise RuntimeError("unexpected VU0 state layout")
                storage = ctypes.create_string_buffer(len(initial) + 15)
                address = (ctypes.addressof(storage) + 15) & ~15
                ctypes.memmove(address, initial, len(initial))
                result = fn(address)
                actual = ctypes.string_at(address, len(initial))
                if result != count or actual != expected:
                    differing = next((i for i, (a, b) in enumerate(zip(actual, expected))
                                      if a != b), None)
                    raise RuntimeError(f"{scenario=} {count=} {arch=} {opt=} {seed=} "
                                       f"{result=} first different state byte={differing}")
                report["comparisons"] += 1
            if opt == 3:
                log = run([fixture, stem, scenario, count, 0, library])
                values = [list(map(float, line.split())) for line in log.splitlines()]
                modes = ("two_pass_guard", "one_pass_guard", "native_only",
                         "guarded_native", "interpreter", "native_slice_adapter")
                if len(values) != len(modes) or any(
                        len(row) != 3 or not 0 <= row[0] <= row[1] <= row[2]
                        for row in values):
                    raise RuntimeError("invalid matched timing output")
                report["timings"].append(dict(
                    scenario=scenario, count=count, arch=arch, opt=opt,
                    paths={mode: dict(min_ns=row[0], median_ns=row[1], max_ns=row[2])
                           for mode, row in zip(modes, values)}))
            asm = run([objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([objdump, "-h", obj])
            obj.with_suffix(".asm").write_text(asm, encoding="utf-8")
            report["rows"].append(dict(scenario=scenario, count=count, arch=arch, opt=opt,
                                       ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                                       **object_metrics(asm, sections)))
            report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    if (report["comparisons"] != 1232 or len(report["rows"]) != 56 or
            len(report["timings"]) != 28):
        raise RuntimeError("incomplete prototype qualification")
    report["status"] = "passed"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
