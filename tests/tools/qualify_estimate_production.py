"""Compare actual emitted V8 DIV/RSQRT helpers to their retained V7 path."""
import argparse
import ctypes
import json
import pathlib
import re

from compare_estimate_div import samples, magnitude
from compare_native_root import classify
from compare_fmac_codegen import discover_tools, object_metrics, run


def definition(text, name):
    matches = re.findall(r"(?m)^define internal [^\n]*?@" + re.escape(name)
                         + r"\([\s\S]*?^\}", text)
    if len(matches) != 1:
        raise RuntimeError(f"missing or duplicated production helper: {name}")
    return matches[0]


def closure(text):
    names = ("normalized_root_input", "pack_quotient", "native_quotient",
             "native_rsqrt", "estimate_div_bits", "estimate_rsqrt_bits",
             "ee_cop1_radix_quotient", "ee_cop1_rsqrt_bits")
    declarations = [m.group(0) for m in re.finditer(
        r"(?m)^declare [^\n]*?@llvm\.(?:sqrt\.f32|x86\.sse\.(?:rcp|rsqrt)\.ss)\([^\n]*", text)]
    if len(declarations) != 3:
        raise RuntimeError("estimate declarations missing or duplicated")
    body = "\n".join(declarations + [definition(text, n) for n in names])
    for case, old, new in (("div", "native_quotient", "ee_cop1_radix_quotient"),
                           ("rsqrt", "native_rsqrt", "ee_cop1_rsqrt_bits")):
        for policy, helper in (("prior", old), ("current", new)):
            body += f"""
define i32 @{case}_{policy}(i32 %a, i32 %b) {{
  %r = call i32 @{helper}(i32 %a, i32 %b)
  ret i32 %r
}}
"""
    return body


def qualify(dll, case, count):
    prior, current = (getattr(dll, case + "_" + name) for name in ("prior", "current"))
    for fn in (prior, current):
        fn.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
        fn.restype = ctypes.c_uint32
    stats = dict(tested=0, estimated=0, fallback=0, changed=0,
                 max_encoding_steps=0, max_relative_error=0.0)
    for a, b in samples(count):
        ae, be = (a >> 23) & 255, (b >> 23) & 255
        delta = ae - (be if case == "div" else (be + 127) // 2)
        admitted = -124 <= delta <= 125
        x, y = prior(a, b), current(a, b)
        stats["tested"] += 1
        stats["estimated"] += admitted
        stats["fallback"] += not admitted
        if not classify(case, a, b, y):
            raise RuntimeError("guest sign/zero contract differs")
        if not admitted or not ae or not be:
            if x != y:
                raise RuntimeError("exception or boundary fallback differs")
        else:
            xx, yy = x & 0x7fffffff, y & 0x7fffffff
            if (xx == 0) != (yy == 0) or (xx == 0x7fffffff) != (yy == 0x7fffffff):
                raise RuntimeError("range classification differs")
            relative = abs(magnitude(yy) - magnitude(xx)) / magnitude(xx)
            if relative > 0.000001:
                raise RuntimeError("refined estimate exceeds error contract")
            stats["max_relative_error"] = max(stats["max_relative_error"], relative)
        stats["changed"] += x != y
        stats["max_encoding_steps"] = max(stats["max_encoding_steps"],
                                         abs((x & 0x7fffffff) - (y & 0x7fffffff)))
    if not all(stats[key] for key in ("estimated", "fallback", "changed")):
        raise RuntimeError("incomplete estimate coverage")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--combined", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=8192)
    args = parser.parse_args()
    clang, _, objdump = discover_tools()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for name in ("combined-ee.ll", "vu1-q.ll"):
        source = (args.combined / name).read_text()
        ir = out / (pathlib.Path(name).stem + "-helpers.ll")
        ir.write_text(closure(source))
        # Baseline x86-64 requires SSE; this test does not assume AVX/FMA.
        for opt in (0, 3):
            flags = ["--target=x86_64-unknown-linux-gnu", "-march=x86-64",
                     "-O" + str(opt), "-ffp-contract=off", "-fPIC"]
            obj = ir.with_suffix(f".O{opt}.o")
            run([clang, *flags, "-x", "ir", "-c", ir, "-o", obj])
            asm = run([objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([objdump, "--section-headers", obj])
            obj.with_suffix(".asm").write_text(asm)
            obj.with_suffix(".sections.txt").write_text(sections)
            for instruction in ("rcp", "rsqrt"):
                if not re.search(r"\bv?" + instruction + r"(?:ss|ps)\b", asm):
                    raise RuntimeError("missing estimate instruction: " + instruction)
            library = obj.with_suffix(".so")
            run([clang, *flags, "-shared", obj, "-o", library])
            dll = ctypes.CDLL(str(library))
            for case in ("div", "rsqrt"):
                rows.append(dict(module=name, opt=opt, case=case,
                                 metrics=object_metrics(asm, sections),
                                 **qualify(dll, case, args.samples)))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    print(json.dumps(rows, sort_keys=True))


if __name__ == "__main__":
    main()
