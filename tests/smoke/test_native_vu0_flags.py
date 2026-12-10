"""Qualify the VU0 production flag helpers against an independent integer oracle."""
import argparse
import ctypes
import itertools
import json
import pathlib
import random
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run


WRAPPER = """
define void @probe(ptr %out, ptr %bp, ptr %ep, i32 %under, i32 %over, i32 %mask, i32 %mac, i32 %latch, i32 %status, i32 %pw, i32 %acc) {
  %bits = load <4 x i32>, ptr %bp, align 4
  %events = load <4 x i32>, ptr %ep, align 4
  %ui = trunc i32 %under to i4
  %oi = trunc i32 %over to i4
  %mi = trunc i32 %mask to i4
  %u = bitcast i4 %ui to <4 x i1>
  %o = bitcast i4 %oi to <4 x i1>
  %a = bitcast i4 %mi to <4 x i1>
  %p = icmp ne i32 %pw, 0
  %t = icmp ne i32 %acc, 0
  %r = call { i32, i32, i32 } @ee_vu0_ir_reduce_flags(<4 x i32> %bits, <4 x i1> %u, <4 x i1> %o, <4 x i32> %events, <4 x i1> %a, i32 %mac, i32 %latch, i1 %p, i1 %t)
  %m = extractvalue { i32, i32, i32 } %r, 0
  %l = extractvalue { i32, i32, i32 } %r, 1
  %e = extractvalue { i32, i32, i32 } %r, 2
  %s = call i32 @ee_vu0_ir_status_flags(i32 %m, i32 %status, i32 %e)
  %p1 = getelementptr i32, ptr %out, i32 1
  %p2 = getelementptr i32, ptr %out, i32 2
  %p3 = getelementptr i32, ptr %out, i32 3
  store i32 %m, ptr %out, align 4
  store i32 %l, ptr %p1, align 4
  store i32 %e, ptr %p2, align 4
  store i32 %s, ptr %p3, align 4
  ret void
}
"""


def oracle(words, events, u, o, active, old, latch, status, preserve_w, acc):
    mac = old & (0xffff1111 if preserve_w else 0xffff0000)
    sticky = 0
    for j, word in enumerate(words):
        if not active & (1 << j):
            continue
        bit = 8 >> j
        tests = (word & 0x7f800000 == 0, bool(word & 0x80000000),
                 bool(u & (1 << j)), bool(o & (1 << j)))
        for group, take in enumerate(tests):
            if take:
                mac |= bit << (4 * group)
        if acc:
            latch = (latch & ~bit) | (bit if tests[3] else 0)
        sticky |= events[j]
    current = sum(1 << group for group in range(4) if mac & (15 << (4 * group)))
    return mac, latch, sticky, (status & 4080) | sticky | current | (current << 6)


def samples():
    # All 65,536 new MAC words with independently selected lane predicates.
    for m in range(65536):
        words = [(0 if m & (1 << (3-j)) else 0x3f800000) |
                 (0x80000000 if m & (1 << (7-j)) else 0) for j in range(4)]
        u = sum(1 << j for j in range(4) if m & (1 << (11-j)))
        o = sum(1 << j for j in range(4) if m & (1 << (15-j)))
        yield words, [64, 128, 256, 448], u, o, 15, 0xabcda55a, 0x12345678, 0x5a5, 0, 1
    rng = random.Random(5900)
    edges = [0, 1, 0x807fffff, 0x80000000, 0x3f800000, 0x7f800000, 0xffffffff]
    for outer, mask, acc in itertools.product((0, 1), range(16), (0, 1)):
        for trial in range(256):
            active = sum(1 << j for j in range(4)
                         if mask & (8 >> j) and not (outer and j == 3))
            words = [rng.choice(edges) if trial % 2 else rng.getrandbits(32)
                     for j in range(4)]
            yield (words, [rng.randrange(16) << 6 for j in range(4)],
                   rng.randrange(16), rng.randrange(16), active,
                   rng.getrandbits(32), rng.getrandbits(32), rng.getrandbits(32),
                   outer and bool(mask & 1), acc)


def helper(text, signature):
    start = text.index(signature)
    end = text.index("\n}", start) + 2
    return text[start:end] + "\n"


def compile_object(clang, objdump, ir, target, opt):
    obj = ir.with_name(ir.stem + "-" + target + "-O" + str(opt) + ".o")
    run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + target,
         "-O" + str(opt), "-ffp-contract=off", "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    obj.with_suffix(".asm").write_text(assembly)
    obj.with_suffix(".sections.txt").write_text(sections)
    return obj, object_metrics(assembly, sections)


def qualify(clang, obj, target):
    # Load the exact code bytes generated for the production helper closure.
    # The test is executed on x86-64-v3 capable hosted runners only for v3.
    lib_path = obj.with_suffix(".so")
    run([clang, "-shared", obj, "-o", lib_path])
    if target == "x86-64-v3":
        flags = pathlib.Path("/proc/cpuinfo").read_text().splitlines()
        flags = next((line.split(":", 1)[1].split() for line in flags
                      if line.startswith("flags")), [])
        if not {"avx", "avx2", "bmi1", "bmi2", "fma", "f16c", "movbe", "abm"}.issubset(flags):
            return None
    lib = ctypes.CDLL(str(lib_path))
    fn = lib.probe
    ptr = ctypes.POINTER(ctypes.c_uint32)
    fn.argtypes = [ptr] * 3 + [ctypes.c_uint32] * 8
    fn.restype = None
    vec = ctypes.c_uint32 * 4
    out = vec()
    count = 0
    for words, events, *args in samples():
        expected = oracle(words, events, *args)
        fn(out, vec(*words), vec(*events), *args)
        assert tuple(out) == expected, (target, count, args, tuple(out), expected)
        count += 1
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    # Real emitted modules including full-vector, empty/single-lane,
    # accumulator, and outer-product MAC/STATUS paths.
    # Special2 OPMULA=0x2e; OPMSUB=0x2e normal.
    modes = ["ir_vmul", "ir_vmul_x", "ir_vmul_empty", "ir_vmula_madd"]
    for mask in (0, 1, 14, 15):
        for special in (False, True):
            fd = (0x2e >> 2) if special else 3
            op = (0x3c | (0x2e & 3)) if special else 0x2e
            word = 0x4a000000 | (mask << 21) | (2 << 16) | (1 << 11) | (fd << 6) | op
            modes.append(f"ir_vcmp_{word:08x}")
    modules = []
    for mode in modes:
        ir = root / (mode + ".ll")
        subprocess.run([args.fixture.resolve(), ir, mode], check=True)
        text = ir.read_text()
        assert "call { i32, i32, i32 } @ee_vu0_ir_reduce_flags(" in text
        assert "call i32 @ee_vu0_ir_status_flags(" in text
        modules.append(ir)
    source = modules[0].read_text()
    probe = root / "flags-probe.ll"
    probe.write_text(helper(source, "define internal i32 @ee_vu0_ir_pack_mask(") +
                     helper(source, "define internal { i32, i32, i32 } @ee_vu0_ir_reduce_flags(") +
                     helper(source, "define internal i32 @ee_vu0_ir_status_flags(") + WRAPPER)
    rows = []
    for target, opt in itertools.product(("x86-64", "x86-64-v3"), (0, 3)):
        obj, metrics = compile_object(clang, objdump, probe, target, opt)
        count = qualify(clang, obj, target)
        assert count == 81920 or (target == "x86-64-v3" and count is None)
        rows.append(dict(mode="flags-probe", target=target, opt=opt,
                         comparisons=count, **metrics))
        for ir in modules:
            _, metrics = compile_object(clang, objdump, ir, target, opt)
            rows.append(dict(mode=ir.stem, target=target, opt=opt, **metrics))
    result = dict(rows=rows, clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
