"""Compare native VU FTOI/ITOF against the production fixed-point helpers."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run
from compare_native_add import shape, constant

FRACTIONS = (0, 4, 12, 15)


def strict_helpers():
    source = (ROOT / "src/llvm/ee_vu_fmac_ir.h").read_text()
    marker = 'k_vu_fixed_ir[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("fixed-point helper definition differs")
    return ("declare i32 @llvm.ctlz.i32(i32, i1 immarg)\n" +
            source.split(marker, 1)[1].split(')IR"', 1)[0])


def native_helper(lanes, fraction, to_fixed):
    word, flag, fp = shape(lanes)
    c = lambda v: constant(v, lanes)
    lines = [f"define internal {word} @convert({word} %x) alwaysinline {{", "entry:"]
    if to_fixed:
        # Only pass safe, normal, representable inputs to fptosi.
        # All others are classified using guest exponent/sign bits.
        lines += [
            f"  %shift = lshr {word} %x, {c(23)}",
            f"  %exp = and {word} %shift, {c(255)}",
            f"  %e = add {word} %exp, {c(fraction)}",
            f"  %denormal = icmp eq {word} %exp, zeroinitializer",
            f"  %small = icmp ult {word} %e, {c(127)}",
            f"  %zero = or {flag} %denormal, %small",
            f"  %large = icmp uge {word} %e, {c(158)}",
            f"  %invalid = or {flag} %zero, %large",
            f"  %negative = icmp slt {word} %x, zeroinitializer",
            f"  %limit = select {flag} %negative, {word} {c(-2147483648)}, {word} {c(2147483647)}",
            f"  %scaled = add {word} %x, {c(fraction << 23)}",
            f"  %safe = select {flag} %invalid, {word} zeroinitializer, {word} %scaled",
            f"  %float = bitcast {word} %safe to {fp}",
            f"  %integer = fptosi {fp} %float to {word}",
            f"  %saturated = select {flag} %large, {word} %limit, {word} %integer",
            f"  %result = select {flag} %zero, {word} zeroinitializer, {word} %saturated",
        ]
    else:
        # Ordinary round-to-nearest host conversion, not guest truncation.
        # All signed i32 inputs remain representable finite values after scaling.
        # A power-of-two exponent adjustment is exact and avoids another FP op.
        lines += [
            f"  %float = sitofp {word} %x to {fp}",
            f"  %bits = bitcast {fp} %float to {word}",
            f"  %scaled = sub {word} %bits, {c(fraction << 23)}",
            f"  %zero = icmp eq {word} %x, zeroinitializer",
            f"  %result = select {flag} %zero, {word} zeroinitializer, {word} %scaled",
        ]
    return "\n".join(lines + [f"  ret {word} %result", "}", ""])


def probe(lanes, fraction, to_fixed, native):
    word, _, _ = shape(lanes)
    helper = "vu_to_fixed" if to_fixed else "vu_from_fixed"
    lines = ["define void @probe(ptr %out, ptr %in) {", "entry:",
             f"  %x = load {word}, ptr %in, align 4"]
    if native:
        lines += [f"  %result = call {word} @convert({word} %x)"]
    elif lanes == 1:
        lines += [f"  %result = call i32 @{helper}(i32 %x, i32 {fraction})"]
    else:
        previous = "poison"
        for lane in range(lanes):
            value = f"%v{lane}"
            result = "%result" if lane == lanes - 1 else f"%r{lane}"
            lines += [f"  %x{lane} = extractelement {word} %x, i32 {lane}",
                      f"  {value} = call i32 @{helper}(i32 %x{lane}, i32 {fraction})",
                      f"  {result} = insertelement {word} {previous}, i32 {value}, i32 {lane}"]
            previous = result
    return "\n".join(lines + [f"  store {word} %result, ptr %out, align 4",
                             "  ret void", "}", ""])


def compile_probe(helpers, lanes, fraction, to_fixed, policy, directory, clang, objdump, flags):
    native = policy == "native"
    ir = directory / (policy + ".ll")
    ir.write_text(helpers + (native_helper(lanes, fraction, to_fixed) if native else "") +
                  probe(lanes, fraction, to_fixed, native), encoding="utf-8")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm, encoding="utf-8")
    if native:
        opcode = (r"cvtt(?:ss2sil?|ps2dq)" if to_fixed else r"cvt(?:si2ssl?|dq2ps)")
        if not re.search(r"\bv?" + opcode + r"\b", asm):
            raise RuntimeError("native conversion missing:\n" + asm)
    library_path = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", library_path])
    library = ctypes.CDLL(str(library_path))
    function = library.probe
    function.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 2
    function.restype = None
    return library, function, object_metrics(asm, sections)


def samples(count, lanes, fraction, to_fixed):
    edge = [0, 1, 0x007fffff, 0x00800000, 0x7fffffff, 0x80000000,
            0x80000001, 0x807fffff, 0xffffffff, 0x01000001, 0x01000003,
            0xfeffffff, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000]
    if to_fixed:
        for exponent in (126 - fraction, 127 - fraction, 157 - fraction, 158 - fraction, 255):
            for sign in (0, 0x80000000):
                for mantissa in (0, 1, 0x7ffffe, 0x7fffff):
                    edge.append(sign | (exponent << 23) | mantissa)
    for value in edge:
        yield [value] * lanes
    rng = random.Random(5900 + fraction)
    for i in range(count):
        values = [rng.getrandbits(32) for _ in range(lanes)]
        if i % 4 == 0:
            values = [rng.choice(edge) for _ in range(lanes)]
        elif to_fixed and i % 4 == 1:
            values = [(x & 0x807fffff) | (rng.randrange(110, 160) << 23) for x in values]
        yield values


def qualify(compiled, lanes, fraction, to_fixed, count):
    words = ctypes.c_uint32 * lanes
    stats = dict(tested=0, changed=0, max_magnitude_encoding_steps=0,
                 sign_changed=0, zero_changed=0)
    for values in samples(count, lanes, fraction, to_fixed):
        inputs, strict, native = words(*values), words(), words()
        compiled["strict"][1](strict, inputs)
        compiled["native"][1](native, inputs)
        for a, b in zip(strict, native):
            stats["tested"] += 1
            stats["changed"] += a != b
            stats["sign_changed"] += (a >> 31) != (b >> 31)
            stats["zero_changed"] += (a == 0) != (b == 0)
            delta = abs((a & 0x7fffffff) - (b & 0x7fffffff))
            stats["max_magnitude_encoding_steps"] = max(stats["max_magnitude_encoding_steps"], delta)
            if (to_fixed and a != b) or (not to_fixed and
                    (delta > 1 or (a >> 31) != (b >> 31) or (a == 0) != (b == 0))):
                raise RuntimeError(f"conversion differs: {values!r}: {a:08x} -> {b:08x}")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=16384)
    args = parser.parse_args()
    if not 1024 <= args.samples <= 1000000:
        parser.error("sample count outside supported bounds")
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("requires native x86-64 Linux")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"]]
    helpers = strict_helpers()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for lanes in (1, 4):
        for to_fixed in (True, False):
            for fraction in FRACTIONS:
                case = f"{'scalar' if lanes == 1 else 'packed'}_{'ftoi' if to_fixed else 'itof'}{fraction}"
                directory = out / case
                directory.mkdir()
                compiled = {p: compile_probe(helpers, lanes, fraction, to_fixed, p,
                                             directory, clang, objdump, flags)
                            for p in ("strict", "native")}
                stats = qualify(compiled, lanes, fraction, to_fixed, args.samples)
                for policy, (_, _, metrics) in compiled.items():
                    row = dict(case=case, policy=policy, **metrics,
                               **(stats if policy == "native" else {}))
                    rows.append(row)
                    print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    (out / "toolchain.json").write_text(json.dumps(info, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
