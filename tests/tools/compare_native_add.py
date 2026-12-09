"""Compare the selected native ADD/SUB helpers and zero-friendly pilot."""
import argparse
import ctypes
import json
import pathlib
import random
import re
import sys

from compare_fmac_codegen import ROOT, object_metrics, run, recorded_tools


def shape(lanes):
    return ("i32", "i1", "float") if lanes == 1 else (
        "<4 x i32>", "<4 x i1>", "<4 x float>")


def constant(value, lanes):
    return str(value) if lanes == 1 else "<" + ", ".join(
        f"i32 {value}" for _ in range(lanes)) + ">"


def production_native_add(lanes, subtract):
    source = (ROOT / "src/llvm/ee_native_add_ir.h").read_text()
    name = "k_ee_native_add_ir" if lanes == 1 else "k_vu_native_add4_ir"
    marker = name + '[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("production native ADD/SUB helper differs")
    body = source.split(marker, 1)[1].split(')IR"', 1)[0]
    word, flag, _ = shape(lanes)
    aggregate = "{ " + ", ".join((word, flag, flag)) + " }"
    helper = "ee_native_add_bits" if lanes == 1 else "vu_native_add4"
    boolean = "true" if subtract else "false"
    return body + f"""
define internal {aggregate} @native_add({word} %a, {word} %b) alwaysinline {{
  %r = call {aggregate} @{helper}({word} %a, {word} %b, i1 {boolean})
  ret {aggregate} %r
}}
"""


def guard_native_add(helpers, lanes, subtract, zero_friendly):
    word, flag, fp = shape(lanes)
    aggregate = "{ " + ", ".join((word, flag, flag)) + " }"
    helper = "ee_cop1_add_bits" if lanes == 1 else "vu_add4"
    # Preserve the original strict implementation as a separate cold body.
    old = f"define internal {aggregate} @{helper}({word} %lhs, {word} %rhs, i1 %subtract)"
    if lanes == 4:
        old += " alwaysinline"
    if helpers.count(old) != 1:
        raise RuntimeError("unexpected strict add definition")
    helpers = helpers.replace(old, old.removesuffix(" alwaysinline") + " noinline", 1)
    c = lambda value: constant(value, lanes)
    lines = [f"define internal {aggregate} @native_add({word} %a, {word} %b) alwaysinline {{",
             "entry:"]
    for value in ("a", "b"):
        lines += [
            f"  %{value}e = and {word} %{value}, {c(0x7f800000)}",
            f"  %{value}offset = sub {word} %{value}e, {c(25 << 23)}",
            f"  %{value}normal = icmp ule {word} %{value}offset, {c(228 << 23)}"]
        if zero_friendly:
            lines += [
                f"  %{value}zero = icmp eq {word} %{value}e, zeroinitializer",
                f"  %{value}ok = or {flag} %{value}normal, %{value}zero"]
        else:
            lines += [f"  %{value}ok = or {flag} %{value}normal, zeroinitializer"]
    lines += [f"  %ok = and {flag} %aok, %bok"]
    if lanes == 4:
        lines += ["  %mask = bitcast <4 x i1> %ok to i4",
                  "  %all = icmp eq i4 %mask, 15"]
    else:
        lines += ["  %all = or i1 %ok, false"]
    lines += ["  br i1 %all, label %native, label %fallback", "native:"]
    for value in ("a", "b"):
        if zero_friendly:
            lines += [f"  %{value}sign = and {word} %{value}, {c(-2147483648)}",
                      f"  %{value}bits = select {flag} %{value}zero, {word} %{value}sign, {word} %{value}",
                      f"  %{value}fp = bitcast {word} %{value}bits to {fp}"]
        else:
            lines += [f"  %{value}fp = bitcast {word} %{value} to {fp}"]
    operation = "fsub" if subtract else "fadd"
    boolean = "true" if subtract else "false"
    lines += [f"  %sum = {operation} {fp} %afp, %bfp",
              f"  %bits = bitcast {fp} %sum to {word}",
              f"  %result = insertvalue {aggregate} zeroinitializer, {word} %bits, 0",
              f"  ret {aggregate} %result",
              "fallback:",
              f"  %strict = call {aggregate} @{helper}({word} %a, {word} %b, i1 {boolean})",
              f"  ret {aggregate} %strict", "}", ""]
    return helpers + "\n".join(lines)


def probe(lanes, subtract, native):
    word, flag, _ = shape(lanes)
    aggregate = "{ " + ", ".join((word, flag, flag)) + " }"
    helper = "ee_cop1_add_bits" if lanes == 1 else "vu_add4"
    boolean = "true" if subtract else "false"
    call = (f"@native_add({word} %a, {word} %b)" if native else
            f"@{helper}({word} %a, {word} %b, i1 {boolean})")
    lines = ["define void @probe(ptr %out, ptr %ap, ptr %bp) {", "entry:",
             f"  %a = load {word}, ptr %ap, align 4",
             f"  %b = load {word}, ptr %bp, align 4",
             f"  %r = call {aggregate} {call}"]
    for index in range(3):
        field = word if index == 0 else flag
        lines += [f"  %v{index} = extractvalue {aggregate} %r, {index}"]
        value = f"%v{index}"
        if index:
            lines += [f"  %f{index} = zext {flag} {value} to {word}"]
            value = f"%f{index}"
        lines += [f"  %p{index} = getelementptr {word}, ptr %out, i64 {index}",
                  f"  store {word} {value}, ptr %p{index}, align 4"]
    return "\n".join(lines + ["  ret void", "}", ""])


def compile_probe(helpers, lanes, subtract, policy, directory, clang, objdump, flags):
    native = policy != "strict"
    if policy == "native-normal":
        helpers += production_native_add(lanes, subtract)
    elif policy == "native-zero":
        helpers = guard_native_add(helpers, lanes, subtract, True)
    ir = directory / (policy + ".ll")
    ir.write_text(helpers + "\n" + probe(lanes, subtract, native), encoding="utf-8")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(assembly, encoding="utf-8")
    ir.with_suffix(".sections.txt").write_text(sections, encoding="utf-8")
    if native:
        opcode = ("sub" if subtract else "add") + ("ss" if lanes == 1 else "ps")
        if not re.search(r"\bv?" + opcode + r"\b", assembly):
            raise RuntimeError(f"native {opcode} missing")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    library = ctypes.CDLL(str(lib))
    function = library.probe
    ptr = ctypes.POINTER(ctypes.c_uint32)
    function.argtypes = [ptr, ptr, ptr]
    function.restype = None
    return library, function, object_metrics(assembly, sections)


def eligible(value, zero_friendly):
    exponent = (value >> 23) & 255
    return 25 <= exponent <= 253 or (zero_friendly and exponent == 0)


def inputs(count, lanes):
    rng = random.Random(5900)
    edge = [0, 1, 0x007fffff, 0x80000000, 0x807fffff, 0x00800000,
            0x0c000000, 0x0c800000, 0x0c800001, 0x3f800000, 0x3f800001,
            0x7effffff, 0x7f000000, 0x7f7fffff, 0x7f800000, 0xffffffff]
    for a in edge:
        for b in edge:
            yield [a] * lanes, [b] * lanes
    # Cancellation at the lower admission edge, adjacent exponent
    # boundaries, large alignment gaps, and rounding ties.
    for exponent in (25, 26, 126, 127, 252, 253):
        for gap in (0, 1, 2, 3, 23, 24, 25):
            if exponent - gap < 25:
                continue
            for x in (0, 1, 2, 0x7ffffe, 0x7fffff):
                for y in (0, 1, 2, 0x7ffffe, 0x7fffff):
                    a = (exponent << 23) | x
                    b = ((exponent - gap) << 23) | y
                    for sign in (0, 0x80000000):
                        yield [a] * lanes, [b | sign] * lanes
    for i in range(count):
        a, b = [], []
        for lane in range(lanes):
            x, y = rng.getrandbits(32), rng.getrandbits(32)
            if i % 4:
                x = (x & 0x807fffff) | (127 << 23)
                y = (y & 0x807fffff) | (rng.randrange(100, 150) << 23)
            if i % 4 == 2 and lane == 0:
                y = rng.choice([0, 0x80000000, 1, 0x807fffff])
            if i % 4 == 3:
                y = x ^ (0x80000000 if i & 4 else 0)
            a.append(x)
            b.append(y)
        yield a, b


def qualify(compiled, lanes, count):
    words = ctypes.c_uint32 * lanes
    outputs = ctypes.c_uint32 * (3 * lanes)
    stats = {p: dict(sample_calls=0, eligible_calls=0, changed_lanes=0,
                     sign_changed=0, flag_changed=0, max_magnitude_encoding_steps=0)
             for p in compiled if p != "strict"}
    for a, b in inputs(count, lanes):
        aa, bb = words(*a), words(*b)
        strict = outputs()
        compiled["strict"][1](strict, aa, bb)
        for policy, row in stats.items():
            candidate = outputs()
            compiled[policy][1](candidate, aa, bb)
            admitted = all(eligible(x, policy == "native-zero") for x in a + b)
            row["sample_calls"] += 1
            row["eligible_calls"] += admitted
            if not admitted and list(candidate) != list(strict):
                raise RuntimeError("strict fallback differs")
            for lane in range(lanes):
                x, y = strict[lane], candidate[lane]
                row["changed_lanes"] += x != y
                row["sign_changed"] += bool((x ^ y) & 0x80000000)
                flag_changed = (strict[lanes + lane] != candidate[lanes + lane] or
                                strict[2 * lanes + lane] != candidate[2 * lanes + lane])
                row["flag_changed"] += flag_changed
                if admitted and (candidate[lanes + lane] or candidate[2 * lanes + lane]
                                 or flag_changed):
                    raise RuntimeError("admitted range flag differs")
                delta = abs((x & 0x7fffffff) - (y & 0x7fffffff))
                row["max_magnitude_encoding_steps"] = max(
                    row["max_magnitude_encoding_steps"], delta)
                if policy == "native-normal" and admitted and (
                        delta > 1 or (x ^ y) & 0x80000000 or
                        (x & 0x7fffffff == 0) != (y & 0x7fffffff == 0)):
                    raise RuntimeError(f"selected native ADD/SUB differs: {a!r} {b!r}: {x:08x} -> {y:08x}")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=16384)
    args = parser.parse_args()
    if sys.platform != "linux":
        parser.error("this initial shared-library experiment requires Linux")
    if not 1024 <= args.samples <= 1000000:
        parser.error("sample count outside supported bounds")
    root = args.codegen.resolve()
    info = json.loads((root / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native host target required")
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
                        for policy in ("strict", "native-normal", "native-zero")}
            stats = qualify(compiled, lanes, args.samples)
            for policy, (_, _, metrics) in compiled.items():
                row = dict(case=case, policy=policy, **metrics, **stats.get(policy, {}))
                rows.append(row)
                print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    (out / "toolchain.json").write_text(json.dumps(info, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
