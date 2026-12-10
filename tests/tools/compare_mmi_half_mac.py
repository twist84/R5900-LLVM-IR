"""Compare exact packed halfword MACs with the current scalar bank model."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run

OPS = ("pmaddh", "pmsubh", "phmadh", "phmsbh", "pmulth")
MASK32 = 0xffffffff


def reference(op):
    # Recreate the current emitter's scalar lane extraction and wrapping
    # per-bank arithmetic, including the undocumented odd-word model.
    lines = ["define internal <8 x i32> @reference(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior) alwaysinline {"]
    for i in range(8):
        lines += [f"  %a{i} = extractelement <8 x i16> %a, i32 {i}",
                  f"  %b{i} = extractelement <8 x i16> %b, i32 {i}",
                  f"  %aw{i} = sext i16 %a{i} to i32",
                  f"  %bw{i} = sext i16 %b{i} to i32",
                  f"  %p{i} = mul i32 %aw{i}, %bw{i}"]
    result = "poison"
    for bank in range(4):
        even, odd = 2 * bank, 2 * bank + 1
        low, high = f"%p{even}", f"%p{odd}"
        if op in ("pmaddh", "pmsubh"):
            arithmetic = "add" if op == "pmaddh" else "sub"
            for lane in (even, odd):
                lines += [f"  %old{lane} = extractelement <8 x i32> %prior, i32 {lane}",
                          f"  %new{lane} = {arithmetic} i32 %old{lane}, %p{lane}"]
            low, high = f"%new{even}", f"%new{odd}"
        elif op == "phmadh":
            low = f"%new{even}"
            lines.append(f"  {low} = add i32 %p{even}, %p{odd}")
        elif op == "phmsbh":
            low, high = f"%new{even}", f"%new{odd}"
            lines += [f"  {low} = sub i32 %p{odd}, %p{even}",
                      f"  {high} = xor i32 %p{odd}, -1"]
        for lane, value in ((even, low), (odd, high)):
            lines.append(f"  %r{lane} = insertelement <8 x i32> {result}, i32 {value}, i32 {lane}")
            result = f"%r{lane}"
    return "\n".join(lines + [f"  ret <8 x i32> {result}", "}", ""])


def compile_case(op, candidate, directory, clang, objdump, flags):
    name = "packed" if candidate else "scalar"
    if candidate:
        source = (ROOT / "src/llvm/ee_mmi_native_half_mac_ir.h").read_text()
        marker = 'k_mmi_native_half_mac_ir[] = R"IR('
        if source.count(marker) != 1:
            raise RuntimeError("candidate helper differs")
        helpers = source.split(marker, 1)[1].split(')IR"', 1)[0]
        helper = "native_" + op
    else:
        helpers = reference(op)
        helper = "reference"
    ir = directory / (name + ".ll")
    ir.write_text(helpers + f"""
define void @probe(ptr %out, ptr %rd, ptr %ap, ptr %bp, ptr %priorp) {{
  %a = load <8 x i16>, ptr %ap, align 2
  %b = load <8 x i16>, ptr %bp, align 2
  %prior = load <8 x i32>, ptr %priorp, align 4
  %r = call <8 x i32> @{helper}(<8 x i16> %a, <8 x i16> %b, <8 x i32> %prior)
  %dest = shufflevector <8 x i32> %r, <8 x i32> poison, <4 x i32> <i32 0, i32 2, i32 4, i32 6>
  store <8 x i32> %r, ptr %out, align 4
  store <4 x i32> %dest, ptr %rd, align 4
  ret void
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    if candidate and not re.search(r"\bv?p(?:mulld|mullw|mulhw|maddwd)\b", asm):
        raise RuntimeError(f"{op}: packed integer multiplication missing\n{asm}")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    fn.argtypes = [ctypes.c_void_p] * 5
    fn.restype = None
    return dll, fn, object_metrics(asm, sections)


def samples(count):
    edges = [-32768, -32767, -1, 0, 1, 32766, 32767]
    priors = [0, 1, 0xffffffff, 0x7fffffff, 0x80000000, 0x12345678, 0x87654321, 0xfffffffe]
    for a in edges:
        for b in edges:
            yield [a, b] * 4, [b, a] * 4, priors
            yield [a] * 8, [b] * 8, [0xffffffff] * 8
    rng = random.Random(0x5900a1f)
    for i in range(count):
        a = [rng.randrange(-32768, 32768) for _ in range(8)]
        b = [rng.randrange(-32768, 32768) for _ in range(8)]
        old = [rng.getrandbits(32) for _ in range(8)]
        if i % 4 == 0:
            a[i % 8] = -32768
            b[i % 8] = -32768
        yield a, b, old


def expected(op, a, b, prior):
    product = [x * y for x, y in zip(a, b)]
    if op == "pmaddh":
        result = [x + y for x, y in zip(prior, product)]
    elif op == "pmsubh":
        result = [x - y for x, y in zip(prior, product)]
    elif op in ("phmadh", "phmsbh"):
        result = []
        for even, odd in zip(product[::2], product[1::2]):
            result.extend((even + odd, odd) if op == "phmadh" else (odd - even, ~odd))
    else:
        result = product
    return [x & MASK32 for x in result]


def qualify(op, old_fn, new_fn, count):
    half = ctypes.c_int16 * 8
    banks = ctypes.c_uint32 * 8
    dest = ctypes.c_uint32 * 4
    calls = 0
    for a, b, initial in samples(count):
        aa, bb, prior = half(*a), half(*b), banks(*initial)
        want = expected(op, a, b, initial)
        for fn in (old_fn, new_fn):
            out, rd = banks(), dest()
            fn(out, rd, aa, bb, prior)
            if list(out) != want or list(rd) != want[::2]:
                raise RuntimeError(f"{op}: full accumulator/destination mismatch")
            if list(prior) != initial:
                raise RuntimeError("input accumulator overwritten")
        calls += 1
    return dict(tested=calls, accumulator_words=8 * calls, destination_words=4 * calls)


def production_metrics(fixture, directory, clang, objdump, flags, opt):
    rows = []
    for op in OPS:
        for level in (0, 3):
            out = directory / f"production-{op}-o{level}"
            out.mkdir()
            ir = out / "guest.ll"
            run([fixture, ir, op, str(level)])
            source = ir.read_text(encoding="utf-8")
            if " = mul <8 x i32> " not in source:
                raise RuntimeError(f"missing production packed multiply: {op} O{level}")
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
        parser.error("native x86-64 Linux required")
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
