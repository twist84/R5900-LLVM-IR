"""Compare candidate scalar and packed native MUL against emitted V5 helpers.

The candidate is not selected by a production arithmetic policy. Retain
range flags and sign, allow one magnitude encoding step for RNE rounding.
The direct variant admits only ordinary inputs with a normal host result;
its exceptional path and the normalized variant use bounded significands.
"""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run
from compare_native_add import shape


def candidate(lanes):
    name = "k_ee_aggressive_mul_ir" if lanes == 1 else "k_vu_aggressive_mul4_ir"
    source = (ROOT / "src/llvm/ee_aggressive_mul_ir.h").read_text()
    marker = name + '[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("candidate definition differs")
    return source.split(marker, 1)[1].split(')IR"', 1)[0]


def outlined_helpers(helpers, lanes):
    word, flag, _ = shape(lanes)
    aggregate = "{ " + ", ".join((word, flag, flag)) + " }"
    helper = "ee_cop1_mul_bits" if lanes == 1 else "vu_mul4"
    prior = "ee_v5_mul_bits" if lanes == 1 else "vu_v5_mul4"
    old = f"define internal {aggregate} @{helper}({word} %lhs, {word} %rhs)"
    if lanes == 4:
        old += " alwaysinline"
    if helpers.count(old + " {") != 1:
        raise RuntimeError("V5 product definition differs")
    new = f"define internal {aggregate} @{prior}({word} %lhs, {word} %rhs) noinline"
    helpers = helpers.replace(old + " {", new + " {", 1)
    source = (ROOT / "src/llvm/ee_direct_mul_ir.h").read_text()
    name = "k_ee_direct_mul_ir" if lanes == 1 else "k_vu_direct_mul4_ir"
    marker = name + '[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("outlined candidate differs")
    return helpers + source.split(marker, 1)[1].split(')IR"', 1)[0]


def wrapper(lanes, policy):
    word, flag, _ = shape(lanes)
    aggregate = "{ " + ", ".join((word, flag, flag)) + " }"
    helper = "ee_cop1_mul_bits" if lanes == 1 else "vu_mul4"
    if policy in ("normalized", "direct"):
        helper = "ee_aggressive_mul_bits" if lanes == 1 else "vu_aggressive_mul4"
    extra = "" if policy in ("v5", "outlined") else ", i1 " + ("true" if policy == "direct" else "false")
    lines = [
        "define void @probe(ptr %out, ptr %ap, ptr %bp) {",
        "entry:",
        f"  %a = load {word}, ptr %ap, align 4",
        f"  %b = load {word}, ptr %bp, align 4",
        f"  %r = call {aggregate} @{helper}({word} %a, {word} %b{extra})",
    ]
    for index in range(3):
        lines += [f"  %v{index} = extractvalue {aggregate} %r, {index}"]
        value = f"%v{index}"
        if index:
            lines += [f"  %f{index} = zext {flag} {value} to {word}"]
            value = f"%f{index}"
        lines += [f"  %p{index} = getelementptr {word}, ptr %out, i64 {index}",
                  f"  store {word} {value}, ptr %p{index}, align 4"]
    return "\n".join(lines + ["  ret void", "}", ""])


def compile_probe(helpers, lanes, policy, directory, clang, objdump, flags):
    ir = directory / (policy + ".ll")
    if policy == "outlined":
        helpers = outlined_helpers(helpers, lanes)
    elif policy != "v5":
        helpers += candidate(lanes)
    ir.write_text(helpers + wrapper(lanes, policy), encoding="utf-8")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(assembly, encoding="utf-8")
    ir.with_suffix(".sections.txt").write_text(sections, encoding="utf-8")
    opcode = "mulss" if lanes == 1 else "mulps"
    if policy != "v5" and not re.search(r"\bv?" + opcode + r"\b", assembly):
        raise RuntimeError(f"native {opcode} missing")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    library = ctypes.CDLL(str(lib))
    function = library.probe
    ptr = ctypes.POINTER(ctypes.c_uint32)
    function.argtypes = [ptr, ptr, ptr]
    function.restype = None
    return library, function, object_metrics(assembly, sections)


def inputs(count, lanes):
    rng = random.Random(5900)
    edges = [0, 1, 0x007fffff, 0x00800000, 0x00800001, 0x3f800000,
             0x3f800001, 0x3fffffff, 0x40000000, 0x7f7fffff,
             0x7f800000, 0x7fffffff]
    for a in edges:
        for b in edges:
            for sign in (0, 0x80000000):
                yield [a ^ (sign if i % 2 == 0 else 0) for i in range(lanes)], [b] * lanes
    # Cover both exponent boundaries and rounding around a significand of 2.
    for ea in range(1, 256):
        for exponent_sum in (127, 128, 380, 381, 382, 383):
            eb = exponent_sum - ea
            if 1 <= eb <= 255:
                for fa, fb in ((0, 0x7fffff), (1, 0x7ffffe),
                               (0x3504f3, 0x3504f3), (0x7fffff, 0x7fffff)):
                    a = (ea << 23) | fa
                    b = (eb << 23) | fb
                    yield [a ^ (0x80000000 if i & 1 else 0) for i in range(lanes)], [b] * lanes
    for index in range(count):
        a, b = [], []
        for lane in range(lanes):
            x, y = rng.getrandbits(32), rng.getrandbits(32)
            if index % 3:
                x = (x & 0x807fffff) | (rng.randrange(100, 151) << 23)
                y = (y & 0x807fffff) | (rng.randrange(100, 151) << 23)
            if index % 3 == 2 and lane == 0:
                y = rng.choice(edges)
            a.append(x)
            b.append(y)
        yield a, b


def qualify(compiled, lanes, count):
    words = ctypes.c_uint32 * lanes
    output = ctypes.c_uint32 * (lanes * 3)
    stats = {policy: dict(lanes=0, changed_lanes=0, max_encoding_delta=0)
             for policy in ("normalized", "direct", "outlined")}
    for a, b in inputs(count, lanes):
        aa, bb = words(*a), words(*b)
        ref = output()
        compiled["v5"][1](ref, aa, bb)
        for policy, row in stats.items():
            actual = output()
            compiled[policy][1](actual, aa, bb)
            if list(actual)[lanes:] != list(ref)[lanes:]:
                raise RuntimeError(f"{policy} range flags differ: {a!r}, {b!r}")
            for i in range(lanes):
                x, y = ref[i], actual[i]
                delta = abs((x & 0x7fffffff) - (y & 0x7fffffff))
                if delta > 1 or ((x ^ y) & 0x80000000):
                    raise RuntimeError(f"{policy}: {a[i]:08x} * {b[i]:08x}: {x:08x} -> {y:08x}")
                row["lanes"] += 1
                row["changed_lanes"] += x != y
                row["max_encoding_delta"] = max(row["max_encoding_delta"], delta)
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=8192)
    args = parser.parse_args()
    root = args.codegen.resolve()
    info = json.loads((root / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native Linux target required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"]]
    helpers = (root / "approximate" / "cop1_mul.ll").read_text().split("define void @probe(", 1)[0]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for lanes in (1, 4):
        directory = out / ("scalar" if lanes == 1 else "packed")
        directory.mkdir()
        compiled = {policy: compile_probe(helpers, lanes, policy, directory,
                                          clang, objdump, flags)
                    for policy in ("v5", "normalized", "direct", "outlined")}
        stats = qualify(compiled, lanes, args.samples)
        for policy, (_, _, metrics) in compiled.items():
            row = dict(width=lanes, policy=policy, **metrics, **stats.get(policy, {}))
            rows.append(row)
            print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    (out / "toolchain.json").write_text(json.dumps(info, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
