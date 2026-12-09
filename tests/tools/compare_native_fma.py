"""Isolated guarded FMA versus strict and product-only approximate FMAC.
Requires x86-64 Linux with FMA. No production policy changes."""
import argparse
import ctypes
import json
import pathlib
import random
import re
import shutil
from compare_fmac_codegen import run, object_metrics, wrapper
from compare_native_add import shape, constant

def candidate(helpers, lanes, subtract, fused):
    word, flag, fp = shape(lanes)
    c = lambda n: constant(n, lanes)
    agg = "{ " + ", ".join((word, flag, flag, word)) + " }"
    helper = "vu_fmac" if lanes == 1 else "vu_fmac4"
    suffix = "f32" if lanes == 1 else "v4f32"
    decl = f"declare {fp} @llvm.fma.{suffix}({fp}, {fp}, {fp})\n"
    lines = [f"define internal {agg} @candidate({word} %acc, {word} %a, {word} %b) alwaysinline {{", "entry:"]
    # Conservative exponent bounds guarantee normal products and normal
    # nonzero cancellation results; zero payloads are explicitly flushed.
    for name in ("acc", "a", "b"):
        lines += [f"  %{name}e = and {word} %{name}, {c(0x7f800000)}",
                  f"  %{name}delta = sub {word} %{name}e, {c(100 << 23)}",
                  f"  %{name}normal = icmp ule {word} %{name}delta, {c(54 << 23)}",
                  f"  %{name}zero = icmp eq {word} %{name}e, zeroinitializer",
                  f"  %{name}ok = or {flag} %{name}normal, %{name}zero"]
    lines += [f"  %abok = and {flag} %aok, %bok",
              f"  %ok = and {flag} %abok, %accok"]
    if lanes == 4:
        lines += ["  %mask = bitcast <4 x i1> %ok to i4", "  %all = icmp eq i4 %mask, 15"]
    else:
        lines += ["  %all = or i1 %ok, false"]
    lines += ["  br i1 %all, label %native, label %fallback", "native:"]
    for name in ("acc", "a", "b"):
        lines += [f"  %{name}sign = and {word} %{name}, {c(-2147483648)}",
                  f"  %{name}bits = select {flag} %{name}zero, {word} %{name}sign, {word} %{name}",
                  f"  %{name}fp = bitcast {word} %{name}bits to {fp}"]
    if fused:
        lhs = "%afp"
        if subtract:
            lines += [f"  %neg = fneg {fp} %afp"]
            lhs = "%neg"
        lines += [f"  %sum = call {fp} @llvm.fma.{suffix}({fp} {lhs}, {fp} %bfp, {fp} %accfp)"]
    else:
        lines += [f"  %product = fmul {fp} %afp, %bfp",
                  f"  %sum = {'fsub' if subtract else 'fadd'} {fp} %accfp, %product"]
    lines += [f"  %bits = bitcast {fp} %sum to {word}",
              f"  %r = insertvalue {agg} zeroinitializer, {word} %bits, 0",
              f"  ret {agg} %r", "fallback:",
              f"  %strict = call {agg} @{helper}(i32 {4 if subtract else 3}, {word} %acc, {word} %a, {word} %b, {flag} {'false' if lanes == 1 else 'zeroinitializer'})",
              f"  ret {agg} %strict", "}", ""]
    return helpers + decl + "\n".join(lines)

def adapter(lanes, subtract, native):
    kind = "scalar" if lanes == 1 else "packed"
    src = wrapper(kind, 4 if subtract else 3)
    word, flag, _ = shape(lanes)
    if native:
        old = f"@{'vu_fmac' if lanes == 1 else 'vu_fmac4'}(i32 {4 if subtract else 3}, {word} %acc, {word} %a, {word} %b, {flag} {'false' if lanes == 1 else 'zeroinitializer'})"
        if old not in src:
            raise RuntimeError("unexpected wrapper")
        src = src.replace(old, f"@candidate({word} %acc, {word} %a, {word} %b)")
    src = src.replace("define void @probe(", "define internal void @probe(", 1)
    return src + f"""
define void @entry(ptr %out, ptr %accp, ptr %ap, ptr %bp) {{
  %acc = load {word}, ptr %accp, align 4
  %a = load {word}, ptr %ap, align 4
  %b = load {word}, ptr %bp, align 4
  call void @probe(ptr %out, {word} %acc, {word} %a, {word} %b)
  ret void
}}
"""

def compile_case(root, out, case, lanes, subtract, policy, clang, objdump, flags):
    helpers = (root / ("approximate" if policy == "product" else "strict") /
               (case + ".ll")).read_text().split("define void @probe(", 1)[0]
    native = policy in ("native-separate", "native-fused")
    if native:
        helpers = candidate(helpers, lanes, subtract, policy == "native-fused")
    ir = out / (policy + ".ll")
    ir.write_text(helpers + adapter(lanes, subtract, native))
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    if policy == "native-fused" and not re.search(r"\bvfn?madd|\bvfm?sub", asm):
        raise RuntimeError("FMA instruction missing")
    if policy == "native-separate" and re.search(r"\bvfn?madd|\bvfm?sub", asm):
        raise RuntimeError("unexpected contraction")
    so = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", so])
    lib = ctypes.CDLL(str(so))
    func = lib.entry
    func.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 4
    func.restype = None
    return lib, func, object_metrics(asm, sections)

def eligible(x):
    exp = (x >> 23) & 255
    return exp == 0 or 100 <= exp <= 154

def qualify(compiled, lanes, count, subtract):
    rng = random.Random(5900)
    words = ctypes.c_uint32 * lanes
    outputs = ctypes.c_uint32 * (lanes * 4)
    stats = {p: dict(tested=0, eligible_calls=0, changed=0, flags_changed=0,
                     sign_changed=0, cancellation_changed=0, max_encoding_steps=0)
             for p in compiled if p != "strict"}
    for i in range(count):
        values = [[rng.getrandbits(32) for _ in range(lanes)] for _ in range(3)]
        if i % 4:
            values = [[(x & 0x807fffff) | (rng.randrange(100, 155) << 23)
                       for x in v] for v in values]
        if i % 4 == 2:
            # Directed cancellation: product equals a (b=1).
            values[2] = [0x3f800000] * lanes
            values[0] = [x ^ (0 if subtract else 0x80000000) for x in values[1]]
        if i % 4 == 3:
            values[0][0] = rng.choice([0, 1, 0x80000000, 0x807fffff])
        args = [words(*v) for v in values]
        strict = outputs()
        compiled["strict"][1](strict, *args)
        admitted = all(eligible(x) for v in values for x in v)
        for p, row in stats.items():
            result = outputs()
            compiled[p][1](result, *args)
            if p.startswith("native") and not admitted and list(result) != list(strict):
                raise RuntimeError("strict fallback changed")
            row["eligible_calls"] += admitted
            for lane in range(lanes):
                a, b = strict[lane], result[lane]
                row["tested"] += 1
                row["changed"] += a != b
                row["sign_changed"] += (a >> 31) != (b >> 31)
                flag_diff = any(strict[f * lanes + lane] != result[f * lanes + lane]
                                for f in (1, 2, 3))
                row["flags_changed"] += flag_diff
                x, y = a & 0x7fffffff, b & 0x7fffffff
                row["cancellation_changed"] += (x == 0) != (y == 0)
                row["max_encoding_steps"] = max(row["max_encoding_steps"], abs(x-y))
                if p.startswith("native") and admitted and flag_diff:
                    raise RuntimeError("admitted native flags changed")
    return stats

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=32768)
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    clang = next(cmd[0] for cmd in info["commands"] if "-x" in cmd)
    objdump = next((n for n in ("llvm-objdump-18", "llvm-objdump") if shutil.which(n)), None)
    if not objdump or run([clang, "--version"]) != info["clang"] or run([objdump, "--version"]) != info["objdump"]:
        raise RuntimeError("matched tools unavailable")
    if info["target"] != "x86_64-unknown-linux-gnu" or info["march"] != "x86-64-v3":
        parser.error("requires x86-64-v3 Linux")
    if not 1024 <= args.samples <= 1000000:
        parser.error("invalid sample count")
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"], "-ffp-contract=off"]
    args.output.mkdir(parents=True, exist_ok=False)
    rows = []
    for lanes in (1, 4):
        for subtract in (False, True):
            case = ("scalar" if lanes == 1 else "packed") + ("_msub" if subtract else "_madd")
            out = args.output / case
            out.mkdir()
            compiled = {p: compile_case(args.codegen, out, case, lanes, subtract, p, clang, objdump, flags)
                        for p in ("strict", "product", "native-separate", "native-fused")}
            stats = qualify(compiled, lanes, args.samples, subtract)
            for p, (_, _, metrics) in compiled.items():
                row = dict(case=case, policy=p, **metrics, **stats.get(p, {}))
                rows.append(row)
                print(json.dumps(row, sort_keys=True))
    (args.output / "results.json").write_text(json.dumps(rows, indent=2))
    (args.output / "toolchain.json").write_text(json.dumps(info, indent=2))

if __name__ == "__main__":
    main()
