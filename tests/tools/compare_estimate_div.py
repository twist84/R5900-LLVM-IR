"""Guarded reciprocal estimate qualification against V5 native division."""
import argparse
import ctypes
import json
import pathlib
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run
from compare_native_root import compile_probe, corpus, native_helpers, get_helpers, classify


def compile_candidate(case, policy, directory, clang, objdump, flags):
    source = (ROOT / "src/llvm/ee_estimate_div_ir.h").read_text()
    marker = 'k_ee_estimate_div_ir[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("estimate helper differs")
    refine = "true" if policy == "newton" else "false"
    ir = directory / (policy + ".ll")
    ir.write_text(native_helpers() + source.split(marker, 1)[1].split(')IR"', 1)[0] + f"""
define i32 @probe(i32 %a, i32 %b) {{
  %r = call i32 @estimate_{case}_bits(i32 %a, i32 %b, i1 {refine})
  ret i32 %r
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    opcode = "rcp" if case == "div" else "rsqrt"
    if not re.search(r"\bv?" + opcode + r"(?:ss|ps)\b", asm):
        raise RuntimeError("estimate instruction missing")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    fn.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    fn.restype = ctypes.c_uint32
    return dll, fn, object_metrics(asm, sections)


def samples(count):
    yield from corpus(count)
    # Exact quotient identities across signs, exponents and mantissas.
    for exponent in (1, 2, 63, 126, 127, 128, 129, 254, 255):
        for fraction in (0, 1, 0x400000, 0x7fffff):
            for sign in (0, 0x80000000):
                a = sign | (127 << 23) | fraction
                yield a, exponent << 23
                yield a, (exponent << 23) | fraction
    for be in range(256):
        for delta in (-127, -125, -124, -123, 124, 125, 126, 127, 128):
            for ae in (be + delta, (be + 127) // 2 + delta):
                if 0 <= ae <= 255:
                    for af, bf in ((0, 0), (1, 0x7fffff), (0x7fffff, 1),
                                   (0x7fffff, 0x7fffff)):
                        yield (ae << 23) | af, (be << 23) | bf


def estimate_admitted(case, a, b):
    ae, be = (a >> 23) & 255, (b >> 23) & 255
    af, bf = a & 0x7fffff, b & 0x7fffff
    delta = ae - (be if case == "div" else (be + 127) // 2)
    exact = (bf == 0 or af == bf) if case == "div" else (bf == 0 and be & 1)
    return -124 <= delta <= 125 and not exact


def magnitude(bits):
    return (1.0 + (bits & 0x7fffff) / 8388608.0) * 2.0 ** ((bits >> 23) - 127)


def qualify(case, compiled, count):
    stats = {p: dict(tested=0, fallback=0, estimated=0, changed=0,
                     max_encoding_steps=0, max_relative_error=0.0)
             for p in ("raw", "newton")}
    for a, b in samples(count):
        ref = compiled["native"][1](a, b)
        ae, be = (a >> 23) & 255, (b >> 23) & 255
        admitted = estimate_admitted(case, a, b)
        for policy, row in stats.items():
            value = compiled[policy][1](a, b)
            row["tested"] += 1
            row["estimated"] += admitted
            row["fallback"] += not admitted
            if not classify(case, a, b, value):
                raise RuntimeError("guest sign/zero contract differs")
            x, y = ref & 0x7fffffff, value & 0x7fffffff
            if not admitted or ae == 0 or be == 0:
                if value != ref:
                    raise RuntimeError("zero or range fallback differs")
            elif (x == 0) != (y == 0) or (x == 0x7fffffff) != (y == 0x7fffffff):
                raise RuntimeError("range classification differs")
            else:
                relative = abs(magnitude(y) - magnitude(x)) / magnitude(x)
                limit = 0.0005 if policy == "raw" else 0.000001
                if relative > limit:
                    raise RuntimeError(f"{case}/{policy}: excessive error {relative}")
                row["max_relative_error"] = max(row["max_relative_error"], relative)
            row["changed"] += ref != value
            row["max_encoding_steps"] = max(row["max_encoding_steps"], abs(x - y))
    for row in stats.values():
        if not row["fallback"] or not row["estimated"]:
            raise RuntimeError("missing estimate or fallback coverage")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=8192)
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native x86-64 Linux required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"],
             "-O" + info["opt"], "-ffp-contract=off"]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for case, helper in (("div", "ee_cop1_radix_quotient"), ("rsqrt", "ee_cop1_rsqrt_bits")):
        directory = out / case
        directory.mkdir()
        compiled = {"native": compile_probe(get_helpers(), case, "native",
                    f"@{helper}(i32 %a, i32 %b)", directory, clang, objdump, flags)}
        for policy in ("raw", "newton"):
            compiled[policy] = compile_candidate(case, policy, directory, clang, objdump, flags)
        stats = qualify(case, compiled, args.samples)
        for policy, (_, _, metrics) in compiled.items():
            row = dict(case=case, policy=policy, **metrics, **stats.get(policy, {}))
            rows.append(row)
            print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
