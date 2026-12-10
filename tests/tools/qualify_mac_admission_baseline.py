"""A6.15 baseline-only whole-vector MAC admission qualification (Linux x86-64)."""
import argparse
import ctypes
import hashlib
import itertools
import json
import pathlib
import random
import re
import struct

from compare_fmac_codegen import ROOT, discover_tools, object_metrics, run

EMITTER = r'''
#include "ee_native_add_ir.h"
#include <iostream>
int main()
{
    std::string ir = "declare i32 @llvm.ctlz.i32(i32, i1 immarg)\n";
    llvm::append_selected_cop1_add_ir(ir);
    llvm::append_selected_vu_fmac4_with_add_ir(ir);
    std::cout << ir;
    return !std::cout;
}
'''
WORD = "<4 x i32>"
FLAG = "<4 x i1>"
TUPLE = "{ <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> }"
MASK = 0xffffffff
SIGN = 0x80000000


def wrappers(subtract):
    op = 4 if subtract else 3
    sub = str(subtract).lower()
    lines = []
    for name, helper in (("baseline", "vu_fmac4"), ("prior", "vu_fmac4_prior")):
        lines += [
            f"define void @{name}(ptr %out, ptr %accp, ptr %ap, ptr %bp, i32 %latch) {{",
            "entry:",
            f"  %acc = load {WORD}, ptr %accp, align 4",
            f"  %a = load {WORD}, ptr %ap, align 4",
            f"  %b = load {WORD}, ptr %bp, align 4",
            "  %l = trunc i32 %latch to i4",
            f"  %latched = bitcast i4 %l to {FLAG}",
            f"  %r = call {TUPLE} @{helper}(i32 {op}, {WORD} %acc, {WORD} %a, {WORD} %b, {FLAG} %latched)",
        ]
        for field, typ in enumerate((WORD, FLAG, FLAG, WORD)):
            lines.append(f"  %v{field} = extractvalue {TUPLE} %r, {field}")
            value = f"%v{field}"
            if typ == FLAG:
                lines.append(f"  %z{field} = zext {FLAG} {value} to {WORD}")
                value = f"%z{field}"
            lines += [f"  %p{field} = getelementptr {WORD}, ptr %out, i64 {field}",
                      f"  store {WORD} {value}, ptr %p{field}, align 4"]
        lines += ["  ret void", "}"]
    lines += [
        "define i64 @scalar_probe(i32 %acc, i32 %a, i32 %b, i32 %latch) {",
        "entry:",
        "  %blocked = icmp ne i32 %latch, 0",
        f"  %r = call {{ i32, i1 }} @native_mac_try(i32 %acc, i32 %a, i32 %b, i1 {sub}, i1 %blocked)",
        "  %bits = extractvalue { i32, i1 } %r, 0",
        "  %admit = extractvalue { i32, i1 } %r, 1",
        "  %lo = zext i32 %bits to i64",
        "  %hi = zext i1 %admit to i64",
        "  %hi_shifted = shl i64 %hi, 32",
        "  %out = or i64 %lo, %hi_shifted",
        "  ret i64 %out",
        "}",
        "define i32 @packed_admission(ptr %accp, ptr %ap, ptr %bp, i32 %latch) {",
        "entry:",
        f"  %acc = load {WORD}, ptr %accp, align 4",
        f"  %a = load {WORD}, ptr %ap, align 4",
        f"  %b = load {WORD}, ptr %bp, align 4",
        "  %l = and i32 %latch, 15",
        "  %blocked = icmp ne i32 %l, 0",
        f"  %r = call {{ {WORD}, i1 }} @native_mac_try4({WORD} %acc, {WORD} %a, {WORD} %b, i1 {sub}, i1 %blocked)",
        f"  %admit = extractvalue {{ {WORD}, i1 }} %r, 1",
        "  %result = zext i1 %admit to i32",
        "  ret i32 %result",
        "}", "",
    ]
    return "\n".join(lines)


def exponent(value):
    return (value >> 23) & 255


def flush(value):
    return value if exponent(value) else value & SIGN


def f32(value):
    return struct.unpack("<f", struct.pack("<I", value))[0]


def f32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def admission(acc, a, b, latch, subtract):
    # Independent expression of the existing range and cancellation contract.
    # A binary32 product of two admitted normal operands has at most 48
    # significant bits, hence Python binary64 multiplication is exact before
    # rounding to binary32. Inputs are sanitized before conversion.
    if latch or not all(exponent(v) == 0 or 100 <= exponent(v) <= 154
                        for v in (acc, a, b)):
        return False
    product = f32_bits(f32(flush(a)) * f32(flush(b)))
    signed_product = product ^ (SIGN if subtract else 0)
    return not (((signed_product ^ acc) & SIGN) != 0 and
                abs(exponent(product) - exponent(acc)) <= 1)


def corpus(subtract):
    rng = random.Random(5900)
    acc = 0xbf800000 if subtract else 0x3f800000
    good = (acc, 0x3f800000, 0x3f800000, 0)
    refused = (
        (acc, 99 << 23, 0x3f800000, 0),
        (acc, 155 << 23, 0x3f800000, 0),
        (acc, 0x7fffffff, 0x3f800000, 0),
        (acc, 0x3f800000, 0x3f800000, 1),
        (acc ^ SIGN, 0x3f800000, 0x3f800000, 0),
    )
    for reason, bad in enumerate(refused):
        for mask in range(16):
            lanes = tuple(good if mask & (1 << lane) else bad for lane in range(4))
            actual = sum(int(admission(*v, subtract)) << lane
                         for lane, v in enumerate(lanes))
            if actual != mask:
                raise RuntimeError(f"directed admission corpus differs: {reason=} {mask=}")
            yield lanes
    # All operand positions, lanes and signs at the explicit exponent edges.
    for pos, lane, exp, sign, payload in itertools.product(
            range(3), range(4), (0, 1, 99, 100, 101, 153, 154, 155, 254, 255),
            (0, SIGN), (0, 0x7fffff)):
        values = list(good)
        values[pos] = sign | (exp << 23) | payload
        lanes = [good] * 4
        lanes[lane] = tuple(values)
        yield tuple(lanes)
    for index in range(256):
        lanes = []
        for lane in range(4):
            words = [rng.getrandbits(32) for _ in range(3)]
            if index & 1:
                words = [(v & 0x807fffff) | (rng.randrange(100, 155) << 23)
                         for v in words]
            lanes.append((*words, int(index % 7 == 0 and lane == index % 4)))
        yield tuple(lanes)


def qualify(lib, subtract):
    word = ctypes.c_uint32 * 4
    output = ctypes.c_uint32 * 16
    for name in ("baseline", "prior"):
        fn = getattr(lib, name)
        fn.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 4 + [ctypes.c_uint32]
        fn.restype = None
    lib.scalar_probe.argtypes = [ctypes.c_uint32] * 4
    lib.scalar_probe.restype = ctypes.c_uint64
    lib.packed_admission.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 3 + [ctypes.c_uint32]
    lib.packed_admission.restype = ctypes.c_uint32
    histogram = [0] * 16
    for lanes in corpus(subtract):
        mask = 0
        scalar_bits = []
        for lane, values in enumerate(lanes):
            expected = admission(*values, subtract)
            scalar = lib.scalar_probe(*values)
            if bool(scalar >> 32) != expected:
                raise RuntimeError(f"scalar admission differs: {values=} {subtract=}")
            mask |= int(expected) << lane
            scalar_bits.append(scalar & MASK)
        histogram[mask] += 1
        args = [word(*(v[field] for v in lanes)) for field in range(3)]
        latch = sum(v[3] << lane for lane, v in enumerate(lanes))
        admitted = lib.packed_admission(*args, latch)
        if admitted != int(mask == 15):
            raise RuntimeError(f"whole-vector admission differs: {mask=} {subtract=}")
        actual, prior = output(), output()
        lib.baseline(actual, *args, latch)
        lib.prior(prior, *args, latch)
        expected = scalar_bits + [0] * 12 if mask == 15 else list(prior)
        if list(actual) != expected:
            raise RuntimeError(f"baseline tuple differs: {mask=} {subtract=} {lanes=}")
    if not all(histogram):
        raise RuntimeError("incomplete admission-mask coverage")
    return histogram


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, cxx, objdump = discover_tools()
    emitter = out / "emit.cpp"
    emitter.write_text(EMITTER, encoding="utf-8")
    exe = out / "emit"
    command = [cxx, "-std=c++23", "-O2", "-DEE_APPROXIMATE_FMAC_PRODUCT=1",
               "-DEE_AGGRESSIVE_NATIVE_ARITHMETIC=1", "-DEE_MIXED_NATIVE_ADD=1",
               "-DEE_NATIVE_ESTIMATE_X86_64=1", "-DEE_NATIVE_EFU=1",
               "-I", ROOT / "src/llvm", emitter, "-o", exe]
    run(command)
    helpers = run([exe])
    report = dict(clang=run([clang, "--version"]), rows=[])
    for subtract in (False, True):
        name = "msub" if subtract else "madd"
        ir = out / f"{name}.ll"
        ir.write_text(helpers + wrappers(subtract), encoding="utf-8")
        for arch, opt in itertools.product(("x86-64", "x86-64-v3"), (0, 3)):
            obj = out / f"{name}-{arch}-O{opt}.o"
            library = obj.with_suffix(".so")
            run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                 "-O" + str(opt), "-ffp-contract=off", "-fPIC", "-x", "ir",
                 "-c", ir, "-o", obj])
            run([clang, "-shared", obj, "-o", library])
            asm = run([objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([objdump, "-h", obj])
            obj.with_suffix(".asm").write_text(asm, encoding="utf-8")
            if re.search(r"\bv(?:f|fn)m(?:add|sub)", asm):
                raise RuntimeError("unexpected contracted MAC")
            histogram = qualify(ctypes.CDLL(str(library)), subtract)
            report["rows"].append(dict(operation=name, arch=arch, opt=opt,
                ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                masks=histogram, comparisons=sum(histogram),
                **object_metrics(asm, sections)))
    if len(report["rows"]) != 8:
        raise RuntimeError("incomplete baseline configurations")
    report["status"] = "passed"
    (out / "results.json").write_text(json.dumps(report, indent=2))
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
