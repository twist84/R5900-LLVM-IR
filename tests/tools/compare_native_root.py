"""Development-only SQRT/RSQRT comparison using production signed-digit IR.

Normalize PS2 exponent-255 operands before host floating-point operations.
Compare native SQRT+DIV and an SSE reciprocal-root estimate plus one
Newton refinement. Neither variant changes the production emitter.
"""
import argparse
import ctypes
import json
import pathlib
import random
import re
import sys

from compare_fmac_codegen import ROOT, object_metrics, run, recorded_tools

NATIVE = r"""
declare float @llvm.sqrt.f32(float)
declare <4 x float> @llvm.x86.sse.rsqrt.ss(<4 x float>)

; The PS2 treats exponent 255 as finite and exponent zero as zero.
; Scale the absolute root input into [1,4); output exponent is restored
; with integer arithmetic, independent of host FTZ/DAZ for these values.
define internal i32 @normalized_root_input(i32 %raw, i32 %exp) alwaysinline {
  %parity = and i32 %exp, 1
  %base = sub i32 128, %parity
  %exponent = shl i32 %base, 23
  %fraction = and i32 %raw, 8388607
  %bits = or i32 %exponent, %fraction
  ret i32 %bits
}
define internal i32 @native_root(i32 %raw) alwaysinline {
  %shift = lshr i32 %raw, 23
  %exp = and i32 %shift, 255
  %zero = icmp eq i32 %exp, 0
  %scaled = call i32 @normalized_root_input(i32 %raw, i32 %exp)
  %input = bitcast i32 %scaled to float
  %root = call float @llvm.sqrt.f32(float %input)
  %bits = bitcast float %root to i32
  %twice = add i32 %exp, 127
  %root_exp = lshr i32 %twice, 1
  %delta = sub i32 %root_exp, 127
  %adjustment = shl i32 %delta, 23
  %restored = add i32 %bits, %adjustment
  %result = select i1 %zero, i32 0, i32 %restored
  ret i32 %result
}

; Pack an intermediate positive normal binary32 magnitude with a
; separately calculated guest exponent adjustment, sign and zero rules.
define internal i32 @pack_quotient(float %value, i32 %delta, i32 %sign,
    i1 %num_zero, i1 %den_zero) alwaysinline {
  %raw = bitcast float %value to i32
  %host_exp = lshr i32 %raw, 23
  %exp = add i32 %host_exp, %delta
  %fraction = and i32 %raw, 8388607
  %exp_bits = shl i32 %exp, 23
  %normal = or i32 %exp_bits, %fraction
  %underflow = icmp slt i32 %exp, 1
  %overflow = icmp sgt i32 %exp, 255
  %flush = or i1 %num_zero, %underflow
  %bounded = select i1 %overflow, i32 2147483647, i32 %normal
  %nonzero = select i1 %flush, i32 0, i32 %bounded
  %absolute = select i1 %den_zero, i32 2147483647, i32 %nonzero
  %result = or i32 %absolute, %sign
  ret i32 %result
}
define internal i32 @native_quotient(i32 %a, i32 %b) alwaysinline {
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %af = and i32 %a, 8388607
  %bf = and i32 %b, 8388607
  %ab = or i32 %af, 1065353216
  %bb = or i32 %bf, 1065353216
  %ax = bitcast i32 %ab to float
  %bx = bitcast i32 %bb to float
  %quotient = fdiv float %ax, %bx
  %delta = sub i32 %ae, %be
  %xor = xor i32 %a, %b
  %sign = and i32 %xor, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta,
    i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
}
define internal i32 @native_rsqrt(i32 %a, i32 %b) alwaysinline {
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %af = and i32 %a, 8388607
  %ab = or i32 %af, 1065353216
  %ax = bitcast i32 %ab to float
  %scaled = call i32 @normalized_root_input(i32 %b, i32 %be)
  %x = bitcast i32 %scaled to float
  %root = call float @llvm.sqrt.f32(float %x)
  %quotient = fdiv float %ax, %root
  %twice = add i32 %be, 127
  %root_exp = lshr i32 %twice, 1
  %delta = sub i32 %ae, %root_exp
  %sign = and i32 %a, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta,
    i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
}
define internal i32 @estimate_rsqrt(i32 %a, i32 %b) alwaysinline {
  %as = lshr i32 %a, 23
  %bs = lshr i32 %b, 23
  %ae = and i32 %as, 255
  %be = and i32 %bs, 255
  %az = icmp eq i32 %ae, 0
  %bz = icmp eq i32 %be, 0
  %af = and i32 %a, 8388607
  %ab = or i32 %af, 1065353216
  %ax = bitcast i32 %ab to float
  %scaled = call i32 @normalized_root_input(i32 %b, i32 %be)
  %x = bitcast i32 %scaled to float
  %vector = insertelement <4 x float> zeroinitializer, float %x, i32 0
  %estimate = call <4 x float> @llvm.x86.sse.rsqrt.ss(<4 x float> %vector)
  %y = extractelement <4 x float> %estimate, i32 0
  ; One non-fused Newton step, y * (1.5 - 0.5 * x * y * y).
  %half = fmul float %x, 5.000000e-01
  %hy = fmul float %half, %y
  %hyy = fmul float %hy, %y
  %correction = fsub float 1.500000e+00, %hyy
  %refined = fmul float %y, %correction
  %quotient = fmul float %ax, %refined
  %twice = add i32 %be, 127
  %root_exp = lshr i32 %twice, 1
  %delta = sub i32 %ae, %root_exp
  %sign = and i32 %a, -2147483648
  %result = call i32 @pack_quotient(float %quotient, i32 %delta,
    i32 %sign, i1 %az, i1 %bz)
  ret i32 %result
}
"""

CASES = {
    "sqrt": {"strict": "@ee_cop1_radix_root(i32 %b)",
             "native": "@native_root(i32 %b)"},
    "rsqrt": {"strict": "@ee_cop1_rsqrt_bits(i32 %a, i32 %b)",
              "native": "@native_rsqrt(i32 %a, i32 %b)",
              "estimate": "@estimate_rsqrt(i32 %a, i32 %b)"},
    "div": {"strict": "@ee_cop1_radix_quotient(i32 %a, i32 %b)",
            "native": "@native_quotient(i32 %a, i32 %b)"},
}


def get_helpers():
    source = (ROOT / "src/llvm/ee_cop1_rsqrt_ir.h").read_text()
    marker = 'R"IR('
    if source.count(marker) != 1 or source.count(')IR"') != 1:
        raise RuntimeError("unexpected production root helper definition")
    return source.split(marker, 1)[1].split(')IR"', 1)[0]


def compile_probe(helpers, case, policy, call, directory, clang, objdump, flags):
    ir = directory / (policy + ".ll")
    ir.write_text(helpers + (NATIVE if policy != "strict" else "") +
                  "\ndefine i32 @probe(i32 %a, i32 %b) {\n"
                  f"  %result = call i32 {call}\n  ret i32 %result\n}}\n",
                  encoding="utf-8")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(assembly, encoding="utf-8")
    ir.with_suffix(".sections.txt").write_text(sections, encoding="utf-8")
    if policy != "strict":
        # Scalar results can be computed using scalar or packed SSE/AVX
        # instructions when upper lanes are unobservable. Match the actual
        # arithmetic operation, not one compiler-specific opcode spelling.
        expected = {"sqrt": ["sqrt"], "rsqrt": ["sqrt", "div"],
                    "div": ["div"]}[case] if policy == "native" else ["rsqrt"]
        for opcode in expected:
            if not re.search(r"\bv?" + opcode + r"(?:ss|ps)\b", assembly):
                print(assembly, file=sys.stderr)
                raise RuntimeError(f"{case}/{policy}: missing native {opcode}")
        if "ee_cop1_radix_step" in assembly:
            raise RuntimeError("unexpected retained recurrence")
    library_path = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", library_path])
    library = ctypes.CDLL(str(library_path))
    function = library.probe
    function.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    function.restype = ctypes.c_uint32
    return library, function, object_metrics(assembly, sections)


def corpus(count):
    edge = [0, 1, 0x007fffff, 0x80000000, 0x807fffff, 0x00800000,
            0x00800001, 0x3f000000, 0x3f800000, 0x3f800001, 0x3fffffff,
            0x40000000, 0x40800000, 0x7f7fffff, 0x7f800000, 0x7fffffff,
            0xbf800000, 0xffffffff]
    for a in edge:
        for b in edge:
            yield a, b
    rng = random.Random(5900)
    for i in range(count):
        a, b = rng.getrandbits(32), rng.getrandbits(32)
        if i % 2:
            a = (a & 0x807fffff) | (rng.randrange(110, 145) << 23)
            b = (b & 0x807fffff) | (rng.randrange(110, 145) << 23)
        yield a, b


def classify(case, a, b, value):
    ae, be = (a >> 23) & 255, (b >> 23) & 255
    if case == "sqrt":
        return value == 0 if be == 0 else (value >> 31 == 0 and
                                           1 <= (value >> 23) & 255 <= 255)
    sign = ((a ^ b) if case == "div" else a) & 0x80000000
    if be == 0:
        return value == (sign | 0x7fffffff)
    if ae == 0:
        return value == sign
    return value & 0x80000000 == sign


def qualify(case, compiled, count):
    stats = {p: dict(tested=0, changed=0, zero_changed=0,
                     saturation_changed=0, sign_changed=0,
                     max_magnitude_encoding_steps=0)
             for p in compiled if p != "strict"}
    for a, b in corpus(count):
        strict = compiled["strict"][1](a, b)
        for policy, row in stats.items():
            value = compiled[policy][1](a, b)
            if not classify(case, a, b, value):
                raise RuntimeError(f"{case}/{policy}: sign or zero contract failed")
            row["tested"] += 1
            row["changed"] += value != strict
            x, y = strict & 0x7fffffff, value & 0x7fffffff
            row["zero_changed"] += (x == 0) != (y == 0)
            row["saturation_changed"] += (x == 0x7fffffff) != (y == 0x7fffffff)
            row["sign_changed"] += (strict >> 31) != (value >> 31)
            row["max_magnitude_encoding_steps"] = max(
                row["max_magnitude_encoding_steps"], abs(x - y))
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=65536)
    args = parser.parse_args()
    if sys.platform != "linux" or not 1024 <= args.samples <= 1000000:
        parser.error("Linux and 1024..1000000 samples required")
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native x86-64 Linux target required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"]]
    helpers = get_helpers()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for case, policies in CASES.items():
        directory = out / case
        directory.mkdir()
        compiled = {p: compile_probe(helpers, case, p, call, directory,
                                     clang, objdump, flags)
                    for p, call in policies.items()}
        stats = qualify(case, compiled, args.samples)
        for policy, (_, _, metrics) in compiled.items():
            row = dict(case=case, policy=policy, **metrics, **stats.get(policy, {}))
            rows.append(row)
            print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    (out / "toolchain.json").write_text(json.dumps(info, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
