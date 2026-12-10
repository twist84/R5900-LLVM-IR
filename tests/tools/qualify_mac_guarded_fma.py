"""Reproduce A6.15.3: FMA after the unchanged rounded-product MAC guard."""
import argparse
import ctypes
import hashlib
import itertools
import json
import pathlib
import random
import re

from compare_fmac_codegen import discover_tools, run
from qualify_mac_admission_baseline import wrappers, corpus, admission, exponent, flush, f32, f32_bits
from qualify_mac_mixed import helper_closure, once

SIGN = 0x80000000


def packed_mask(source):
    # Recreate A6.15.2 from the preceding artifact if needed.
    sign = "<i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>"
    ones = "<i32 -1, i32 -1, i32 -1, i32 -1>"
    for name in ("acc", "a", "b"):
        old = (f"  %{name}sign = and <4 x i32> %{name}, {sign}\n"
               f"  %{name}bits = select <4 x i1> %{name}zero, <4 x i32> %{name}sign, <4 x i32> %{name}")
        new = (f"  %{name}mask = select <4 x i1> %{name}zero, <4 x i32> {sign}, <4 x i32> {ones}\n"
               f"  %{name}bits = and <4 x i32> %{name}, %{name}mask")
        if source.count(new) == 1 and old not in source:
            continue
        source = once(source, old, new)
    return source


def fused(source):
    source = once(source, "  %difference = fsub <4 x float> %accfp, %product",
                  "  %neg_a = fneg <4 x float> %afp\n"
                  "  %difference = call <4 x float> @llvm.fma.v4f32(<4 x float> %neg_a, <4 x float> %bfp, <4 x float> %accfp)")
    source = once(source, "  %sum = fadd <4 x float> %accfp, %product",
                  "  %sum = call <4 x float> @llvm.fma.v4f32(<4 x float> %afp, <4 x float> %bfp, <4 x float> %accfp)")
    return source + "\ndeclare <4 x float> @llvm.fma.v4f32(<4 x float>, <4 x float>, <4 x float>)\n"


def cases(subtract):
    yield from corpus(subtract)
    rng = random.Random(65153)
    for index in range(4096):
        lanes = []
        for lane in range(4):
            a = (rng.randrange(100, 155) << 23) | rng.getrandbits(23) | (rng.getrandbits(1) << 31)
            b = (rng.randrange(100, 155) << 23) | rng.getrandbits(23) | (rng.getrandbits(1) << 31)
            product = f32_bits(f32(a) * f32(b))
            e = max(100, min(154, exponent(product) + rng.choice((-3, -2, -1, 0, 1, 2, 3))))
            sign = ((product ^ (SIGN if subtract else 0)) & SIGN) ^ (SIGN if index % 3 == 0 else 0)
            acc = (e << 23) | rng.getrandbits(23) | sign
            if index % 13 == 0 and lane == index % 4:
                a = rng.choice([0, 1, SIGN, SIGN | 0x7fffff, 0x7f800001])
            lanes.append((acc, a, b, int(index % 17 == 0 and lane == index % 4)))
        yield tuple(lanes)


def qualify(old, new, subtract):
    u32 = ctypes.c_uint32
    ptr = ctypes.POINTER(u32)
    word, output = u32 * 4, u32 * 16
    libm = ctypes.CDLL("libm.so.6")
    libm.fmaf.argtypes = [ctypes.c_float] * 3
    libm.fmaf.restype = ctypes.c_float
    for lib in (old, new):
        lib.baseline.argtypes = [ptr] * 4 + [u32]
        lib.baseline.restype = None
        lib.packed_admission.argtypes = [ptr] * 3 + [u32]
        lib.packed_admission.restype = u32
    stats = dict(groups=0, admitted=0, refused=0, changed=0, max_steps=0,
                 sign_zero_diff=0, event_diff=0, max_abs=0.0, max_rel=0.0)
    for lanes in cases(subtract):
        mask = sum(int(admission(*v, subtract)) << lane for lane, v in enumerate(lanes))
        args = [word(*(v[field] for v in lanes)) for field in range(3)]
        latch = sum(v[3] << lane for lane, v in enumerate(lanes))
        a, b = output(), output()
        old.baseline(a, *args, latch)
        new.baseline(b, *args, latch)
        if not (old.packed_admission(*args, latch) == new.packed_admission(*args, latch) == int(mask == 15)):
            raise RuntimeError("admission changed")
        stats["groups"] += 1
        if mask != 15:
            if list(a) != list(b):
                raise RuntimeError("refused group tuple changed")
            stats["refused"] += 1
            continue
        stats["admitted"] += 1
        for lane, (acc, x, y, _) in enumerate(lanes):
            expected = f32_bits(libm.fmaf(f32(flush(x) ^ (SIGN if subtract else 0)),
                                          f32(flush(y)), f32(flush(acc))))
            if b[lane] != expected:
                raise RuntimeError("fused result differs from fmaf")
            stats["changed"] += a[lane] != b[lane]
            stats["max_steps"] = max(stats["max_steps"], abs((a[lane] & 0x7fffffff) - (b[lane] & 0x7fffffff)))
            stats["sign_zero_diff"] += (((a[lane] ^ b[lane]) & SIGN) != 0 or
                ((a[lane] & 0x7fffffff) == 0) != ((b[lane] & 0x7fffffff) == 0))
            stats["event_diff"] += any(a[4 * f + lane] != b[4 * f + lane] for f in (1, 2, 3))
            delta = abs(f32(a[lane]) - f32(b[lane]))
            stats["max_abs"] = max(stats["max_abs"], delta)
            if a[lane] & 0x7fffffff:
                stats["max_rel"] = max(stats["max_rel"], delta / abs(f32(a[lane])))
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    raw = args.module.read_bytes()
    baseline = packed_mask(helper_closure(raw.decode()))
    report = dict(module_sha256=hashlib.sha256(raw).hexdigest(),
                  clang=run([clang, "--version"]), rows=[])
    # Deliberately compile the generic candidate to observe its libcall.
    # Run only on a Linux x86-64-v3 host with RNE and masked exceptions.
    for subtract, arch, opt in itertools.product((False, True), ("x86-64", "x86-64-v3"), (0, 3)):
        libs, metrics = {}, {}
        for label, source in (("separate", baseline), ("fused", fused(baseline))):
            stem = out / f"{'msub' if subtract else 'madd'}-{arch}-O{opt}-{label}"
            ir, obj, so = (stem.with_suffix(ext) for ext in (".ll", ".o", ".so"))
            ir.write_text(source + wrappers(subtract), encoding="utf-8")
            run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                 "-O" + str(opt), "-ffp-contract=off", "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
            run([clang, "-shared", obj, "-lm", "-o", so])
            asm = run(["objdump", "-d", "--no-show-raw-insn", "--disassemble=baseline", obj])
            symbols = run(["nm", "-S", obj])
            size = re.search(r"(?m)^\w+ (\w+) T baseline$", symbols)
            if size is None:
                raise RuntimeError("missing wrapper symbol")
            unresolved = run(["nm", "-u", obj]).strip()
            fma_count = len(re.findall(r"\bv(?:f|fn)m(?:add|sub)\w*", asm))
            if label == "separate" and fma_count:
                raise RuntimeError("unexpected baseline contraction")
            if arch == "x86-64-v3" and label == "fused" and (not fma_count or "fmaf" in unresolved):
                raise RuntimeError("capable target did not emit native FMA")
            obj.with_suffix(".asm").write_text(asm)
            metrics[label] = dict(ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                instructions=len(re.findall(r"(?m)^\s*[0-9a-f]+:\s+\S", asm)),
                bytes=int(size.group(1), 16), fma=fma_count, unresolved=unresolved)
            libs[label] = ctypes.CDLL(str(so))
        result = qualify(libs["separate"], libs["fused"], subtract)
        if result["groups"] != 4912:
            raise RuntimeError("incomplete corpus")
        report["rows"].append(dict(subtract=subtract, arch=arch, opt=opt, metrics=metrics, **result))
        print(json.dumps(report["rows"][-1], sort_keys=True))
    (out / "results.json").write_text(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
