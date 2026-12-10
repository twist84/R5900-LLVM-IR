"""Exact packed word MAC comparison against the existing scalar model."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run

OPS = ("pmultw", "pmultuw", "pmaddw", "pmadduw", "pmsubw")
MASK32 = (1 << 32) - 1
MASK64 = (1 << 64) - 1


def reference(op):
    ext = "zext" if op in ("pmultuw", "pmadduw") else "sext"
    acc = op not in ("pmultw", "pmultuw")
    lines = ["define internal <2 x i64> @reference(<4 x i32> %a, <4 x i32> %b, <4 x i64> %banks) alwaysinline {"]
    result = "poison"
    for lane in range(2):
        word = 2 * lane
        lines += [f"  %a{lane} = extractelement <4 x i32> %a, i32 {word}",
                  f"  %b{lane} = extractelement <4 x i32> %b, i32 {word}",
                  f"  %aw{lane} = {ext} i32 %a{lane} to i64",
                  f"  %bw{lane} = {ext} i32 %b{lane} to i64",
                  f"  %p{lane} = mul i64 %aw{lane}, %bw{lane}"]
        value = f"%p{lane}"
        if acc:
            arithmetic = "sub" if op == "pmsubw" else "add"
            lines += [f"  %lo{lane} = extractelement <4 x i64> %banks, i32 {word}",
                      f"  %hi{lane} = extractelement <4 x i64> %banks, i32 {word + 1}",
                      f"  %l{lane} = and i64 %lo{lane}, 4294967295",
                      f"  %h{lane} = shl i64 %hi{lane}, 32",
                      f"  %old{lane} = or i64 %l{lane}, %h{lane}",
                      f"  %new{lane} = {arithmetic} i64 %old{lane}, %p{lane}"]
            value = f"%new{lane}"
        lines.append(f"  %r{lane} = insertelement <2 x i64> {result}, i64 {value}, i32 {lane}")
        result = f"%r{lane}"
    lines += [f"  ret <2 x i64> {result}", "}", "",
              "define internal <4 x i64> @reference_banks(<2 x i64> %r) alwaysinline {"]
    result = "poison"
    for lane in range(2):
        lines += [f"  %r{lane} = extractelement <2 x i64> %r, i32 {lane}",
                  f"  %lo{lane} = trunc i64 %r{lane} to i32",
                  f"  %hi_shift{lane} = lshr i64 %r{lane}, 32",
                  f"  %hi{lane} = trunc i64 %hi_shift{lane} to i32"]
        for offset, name in enumerate(("lo", "hi")):
            i = 2 * lane + offset
            lines += [f"  %bank{i} = sext i32 %{name}{lane} to i64",
                      f"  %out{i} = insertelement <4 x i64> {result}, i64 %bank{i}, i32 {i}"]
            result = f"%out{i}"
    return "\n".join(lines + [f"  ret <4 x i64> {result}", "}", ""])


def compile_case(op, candidate, directory, clang, objdump, flags):
    name = "packed" if candidate else "scalar"
    if candidate:
        source = (ROOT / "src/llvm/ee_mmi_native_word_mac_ir.h").read_text()
        marker = 'k_mmi_native_word_mac_ir[] = R"IR('
        if source.count(marker) != 1:
            raise RuntimeError("word MAC candidate differs")
        helpers = source.split(marker, 1)[1].split(')IR"', 1)[0]
        helper, pack = "native_" + op, "native_word_mac_banks"
    else:
        helpers = reference(op)
        helper, pack = "reference", "reference_banks"
    ir = directory / (name + ".ll")
    ir.write_text(helpers + f"""
define void @probe(ptr %out, ptr %rd, ptr %ap, ptr %bp, ptr %priorp) {{
  %a = load <4 x i32>, ptr %ap, align 4
  %b = load <4 x i32>, ptr %bp, align 4
  %prior = load <4 x i64>, ptr %priorp, align 8
  %r = call <2 x i64> @{helper}(<4 x i32> %a, <4 x i32> %b, <4 x i64> %prior)
  %banks = call <4 x i64> @{pack}(<2 x i64> %r)
  store <2 x i64> %r, ptr %rd, align 8
  store <4 x i64> %banks, ptr %out, align 8
  ret void
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    metrics = object_metrics(asm, sections)
    # Record whether LLVM actually selects a packed widening multiply.
    # Different host targets may legitimately scalarize the vector.
    metrics["packed_widening_multiply"] = bool(re.search(r"\bv?pmul(?:u)?dq\b", asm))
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    fn.argtypes = [ctypes.c_void_p] * 5
    fn.restype = None
    return dll, fn, metrics


def signed32(x):
    x &= MASK32
    return x - (1 << 32) if x & 0x80000000 else x


def samples(count):
    edge = [0, 1, 0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff]
    for a in edge:
        for b in edge:
            yield [a, 0xabcdef01, b, 0x12345678], [b, 0xdeadbeef, a, 0x87654321], [
                0x12345678ffffffff, 0x876543217fffffff,
                0x0000000080000000, 0xffffffffffffffff]
            yield [a, 0, a, 0], [b, 0xffffffff, b, 0xffffffff], [MASK64] * 4
    rng = random.Random(0x5900d1)
    for i in range(count):
        a = [rng.getrandbits(32) for _ in range(4)]
        b = [rng.getrandbits(32) for _ in range(4)]
        prior = [rng.getrandbits(64) for _ in range(4)]
        if i % 4 == 0:
            a[0], b[0] = rng.choice(edge), rng.choice(edge)
        yield a, b, prior


def expected(op, a, b, prior):
    dest, banks = [], []
    for lane in (0, 2):
        x, y = a[lane], b[lane]
        if op not in ("pmultuw", "pmadduw"):
            x, y = signed32(x), signed32(y)
        result = x * y
        if op not in ("pmultw", "pmultuw"):
            before = (prior[lane] & MASK32) | ((prior[lane + 1] & MASK32) << 32)
            result = before - result if op == "pmsubw" else before + result
        result &= MASK64
        dest.append(result)
        banks += [signed32(result) & MASK64, signed32(result >> 32) & MASK64]
    return dest, banks


def qualify(op, old_fn, new_fn, count):
    gpr = ctypes.c_uint32 * 4
    banks = ctypes.c_uint64 * 4
    dest = ctypes.c_uint64 * 2
    calls = 0
    for a, b, initial in samples(count):
        aa, bb, prior = gpr(*a), gpr(*b), banks(*initial)
        want_rd, want_banks = expected(op, a, b, initial)
        for fn in (old_fn, new_fn):
            out, rd = banks(), dest()
            fn(out, rd, aa, bb, prior)
            if list(out) != want_banks or list(rd) != want_rd:
                raise RuntimeError(f"{op}: full destination or HI/LO mismatch")
            if list(prior) != initial or list(aa) != a or list(bb) != b:
                raise RuntimeError("input overwritten")
        calls += 1
    return dict(tested=calls, accumulator_banks=4 * calls, destination_lanes=2 * calls)


def production_metrics(fixture, directory, clang, objdump, flags, opt):
    rows = []
    for op in OPS:
        for level in (0, 3):
            out = directory / f"production-{op}-o{level}"
            out.mkdir()
            ir = out / "guest.ll"
            run([fixture, ir, op, str(level)])
            source = ir.read_text(encoding="utf-8")
            if " = mul <2 x i64> " not in source:
                raise RuntimeError(f"missing production packed word multiply: {op} O{level}")
            obj = out / "guest.o"
            run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
            asm = run([objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([objdump, "--section-headers", obj])
            (out / "guest.asm").write_text(asm)
            (out / "guest.sections.txt").write_text(sections)
            rows.append(dict(operation=op, emitter_opt=level, host_opt=opt,
                             metrics=object_metrics(asm, sections)))
    (directory / "production.json").write_text(json.dumps(rows, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=4096)
    parser.add_argument("--fixture", type=pathlib.Path,
                        help="actual production MMI word IR fixture")
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native little-endian x86-64 Linux required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"]]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for op in OPS:
        directory = out / op
        directory.mkdir()
        ref, old, old_metrics = compile_case(op, False, directory, clang, objdump, flags)
        dll, new, new_metrics = compile_case(op, True, directory, clang, objdump, flags)
        row = dict(operation=op, reference=old_metrics, candidate=new_metrics,
                   **qualify(op, old, new, args.samples))
        rows.append(row)
        print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    if args.fixture is not None:
        production_metrics(args.fixture.resolve(), out, clang, objdump,
                           flags, info["opt"])
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
