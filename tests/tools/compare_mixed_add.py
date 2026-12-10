"""Qualify scalar/packed ADD/SUB with mixed lane and exact zero handling."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run
from compare_native_add import compile_probe, inputs, probe, shape


def candidate(lanes, subtract):
    source = (ROOT / "src/llvm/ee_mixed_add_ir.h").read_text()
    name = "k_ee_mixed_add_ir" if lanes == 1 else "k_vu_mixed_add4_ir"
    marker = name + '[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("candidate definition differs")
    body = source.split(marker, 1)[1].split(')IR"', 1)[0]
    word, flag, _ = shape(lanes)
    aggregate = "{ " + ", ".join((word, flag, flag)) + " }"
    helper = "ee_mixed_add_bits" if lanes == 1 else "vu_mixed_add4"
    boolean = "true" if subtract else "false"
    return body + f"""
define internal {aggregate} @native_add({word} %a, {word} %b) alwaysinline {{
  %r = call {aggregate} @{helper}({word} %a, {word} %b, i1 {boolean})
  ret {aggregate} %r
}}
"""


def compile_mixed(helpers, lanes, subtract, directory, clang, objdump, flags):
    ir = directory / "mixed.ll"
    ir.write_text(helpers + candidate(lanes, subtract) + probe(lanes, subtract, True))
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(assembly)
    ir.with_suffix(".sections.txt").write_text(sections)
    # LLVM may fold sign inversion followed by ADD into native SUB.
    operation = "(?:add|sub)" if subtract else "add"
    width = "(?:ss|ps)" if lanes == 1 else "ps"
    if not re.search(r"\bv?" + operation + width + r"\b", assembly):
        raise RuntimeError(f"native {operation} instruction missing: {directory.name}\n{assembly}")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    fn.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 3
    fn.restype = None
    return dll, fn, object_metrics(assembly, sections)


def extended_inputs(count, lanes):
    yield from inputs(count, lanes)
    rng = random.Random(5900)
    # Force different lanes to take different paths, including guest
    # exponent-255 values and signed exponent-zero payloads.
    edge = [0, 1, 0x007fffff, 0x80000000, 0x807fffff, 0x00800001,
            0x7f7fffff, 0x7f800000, 0x7fffffff, 0xffffffff]
    for a in edge:
        for b in edge:
            aa = [0x3f800001] * lanes
            bb = [0xbf000001] * lanes
            for lane in range(lanes):
                aa[lane], bb[lane] = a, b
                yield aa.copy(), bb.copy()
                aa[lane], bb[lane] = 0x3f800001, 0xbf000001
    for i in range(512):
        a = [(rng.getrandbits(32) & 0x807fffff) | (127 << 23) for _ in range(lanes)]
        b = [(rng.getrandbits(32) & 0x807fffff) | (127 << 23) for _ in range(lanes)]
        a[i % lanes] = rng.choice(edge)
        b[i % lanes] = rng.choice(edge)
        yield a, b


def qualify(compiled, lanes, count):
    words = ctypes.c_uint32 * lanes
    output = ctypes.c_uint32 * (lanes * 3)
    stats = dict(calls=0, lanes=0, normal_lanes=0, identity_lanes=0,
                 fallback_lanes=0, mixed_calls=0, changed_vs_v5=0,
                 max_encoding_steps=0)
    for a, b in extended_inputs(count, lanes):
        aa, bb = words(*a), words(*b)
        strict, prior, actual = output(), output(), output()
        compiled["strict"][1](strict, aa, bb)
        compiled["native-normal"][1](prior, aa, bb)
        compiled["mixed"][1](actual, aa, bb)
        handled = 0
        stats["calls"] += 1
        for lane in range(lanes):
            ea, eb = (a[lane] >> 23) & 255, (b[lane] >> 23) & 255
            identity = ea == 0 or eb == 0
            normal = 25 <= ea <= 253 and 25 <= eb <= 253
            handled += identity or normal
            stats["lanes"] += 1
            stats["normal_lanes"] += normal
            stats["identity_lanes"] += identity
            stats["fallback_lanes"] += not (identity or normal)
            x, y = strict[lane], actual[lane]
            same_flags = all(strict[k * lanes + lane] == actual[k * lanes + lane]
                             for k in (1, 2))
            if not same_flags:
                raise RuntimeError("mixed range flags differ")
            if not normal:
                if x != y:
                    raise RuntimeError(f"identity/fallback differs: {x:08x} -> {y:08x}")
            else:
                delta = abs((x & 0x7fffffff) - (y & 0x7fffffff))
                if delta > 1 or ((x ^ y) & 0x80000000) or (
                        (x & 0x7fffffff == 0) != (y & 0x7fffffff == 0)):
                    raise RuntimeError(f"normal lane differs: {x:08x} -> {y:08x}")
                stats["max_encoding_steps"] = max(stats["max_encoding_steps"], delta)
            stats["changed_vs_v5"] += prior[lane] != y
        stats["mixed_calls"] += 0 < handled < lanes
        if handled == lanes and all(25 <= ((v >> 23) & 255) <= 253 for v in a + b):
            if list(prior) != list(actual):
                raise RuntimeError("all-normal V5 result differs")
    if not all(stats[k] for k in ("normal_lanes", "identity_lanes", "fallback_lanes")):
        raise RuntimeError("incomplete lane coverage")
    if lanes == 4 and not stats["mixed_calls"]:
        raise RuntimeError("mixed path not exercised")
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
    helpers = (root / "strict" / "cop1_mul.ll").read_text().split("define void @probe(", 1)[0]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for lanes in (1, 4):
        for subtract in (False, True):
            case = ("scalar" if lanes == 1 else "packed") + ("_sub" if subtract else "_add")
            directory = out / case
            directory.mkdir()
            compiled = {policy: compile_probe(helpers, lanes, subtract, policy, directory,
                                              clang, objdump, flags)
                        for policy in ("strict", "native-normal")}
            compiled["mixed"] = compile_mixed(helpers, lanes, subtract, directory,
                                              clang, objdump, flags)
            row = dict(case=case, reference=compiled["native-normal"][2],
                       candidate=compiled["mixed"][2], **qualify(compiled, lanes, args.samples))
            rows.append(row)
            print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
