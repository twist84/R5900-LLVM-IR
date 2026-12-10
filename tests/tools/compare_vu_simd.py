"""Exact packed MAX/MINI and CLIP against actual scalar VU1 IR."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run


def raw_string(path, name):
    source = (ROOT / path).read_text()
    marker = name + '[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError(f"helper differs: {path}")
    return source.split(marker, 1)[1].split(')IR"', 1)[0]


def scalar_helpers():
    # Extract the exact original helper definitions, not a reimplementation.
    source = (ROOT / "src/llvm/ee_vu_fmac_ir.h").read_text()
    result = []
    for name in ("vu_flush", "vu_key", "vu_raw_order_key", "vu_max", "vu_min"):
        matches = re.findall(r"(?m)^define internal i32 @" + name +
                             r"\([^\n]*\{\n[\s\S]*?^\}", source)
        if len(matches) != 1:
            raise RuntimeError(f"scalar reference differs: {name}")
        result.append(matches[0])
    return "\n".join(result) + "\n"


def adapter(case, candidate):
    if case in ("max", "min"):
        code = """define void @probe(ptr %out, ptr %ap, ptr %bp, i32 %w) {
  %a = load <4 x i32>, ptr %ap, align 4
  %b = load <4 x i32>, ptr %bp, align 4
"""
        if candidate:
            code += ("  %r = call <4 x i32> @vu_extreme4(<4 x i32> %a, <4 x i32> %b, i1 " +
                     ("true" if case == "max" else "false") + ")\n")
        else:
            result = "poison"
            for i in range(4):
                code += f"""  %a{i} = extractelement <4 x i32> %a, i32 {i}
  %b{i} = extractelement <4 x i32> %b, i32 {i}
  %r{i} = call i32 @vu_{case}(i32 %a{i}, i32 %b{i})
  %v{i} = insertelement <4 x i32> {result}, i32 %r{i}, i32 {i}
"""
                result = f"%v{i}"
            code += "  %r = or <4 x i32> %v3, zeroinitializer\n"
        return code + "  store <4 x i32> %r, ptr %out, align 4\n  ret void\n}\n"
    code = """define void @probe(ptr %out, ptr %ap, ptr %bp, i32 %w) {
  %a = load <4 x i32>, ptr %ap, align 4
"""
    if candidate:
        code += "  %r = call i32 @vu_clip6_simd(<4 x i32> %a, i32 %w)\n"
    else:
        code += """  %abs = and i32 %w, 2147483647
  %limit = call i32 @vu_key(i32 %abs)
  %neg = sub i32 0, %limit
"""
        bits = "0"
        for i in range(3):
            code += f"""  %a{i} = extractelement <4 x i32> %a, i32 {i}
  %key{i} = call i32 @vu_key(i32 %a{i})
  %above{i} = icmp sgt i32 %key{i}, %limit
  %below{i} = icmp slt i32 %key{i}, %neg
  %p{i} = select i1 %above{i}, i32 {1 << (2*i)}, i32 0
  %n{i} = select i1 %below{i}, i32 {2 << (2*i)}, i32 0
  %pair{i} = or i32 %p{i}, %n{i}
  %bits{i} = or i32 {bits}, %pair{i}
"""
            bits = f"%bits{i}"
        code += "  %r = or i32 %bits2, 0\n"
    return code + "  store i32 %r, ptr %out, align 4\n  ret void\n}\n"


def compile_case(case, candidate, directory, clang, objdump, flags):
    name = "simd" if candidate else "scalar-reference"
    helpers = (raw_string("src/llvm/ee_vu_simd_compare_ir.h", "k_vu_simd_compare_ir")
               if candidate else scalar_helpers())
    ir = directory / (name + ".ll")
    ir.write_text(helpers + adapter(case, candidate))
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    if candidate and not re.search(r"\bv?p(?:cmpgt|cmpeq|min|[mM]ax)d\b|\bvpcmp(?:u)?d\b", asm):
        raise RuntimeError(f"{case}: packed integer comparison missing\n{asm}")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    ptr = ctypes.POINTER(ctypes.c_uint32)
    fn.argtypes = [ptr, ptr, ptr, ctypes.c_uint32]
    fn.restype = None
    return dll, fn, object_metrics(asm, sections)


def samples(count):
    edge = [0, 1, 0x007fffff, 0x00800000, 0x3f800000, 0x7f7fffff,
            0x7f800000, 0x7fffffff, 0x80000000, 0x80000001,
            0x807fffff, 0x80800000, 0xbf800000, 0xff7fffff,
            0xff800000, 0xffffffff]
    for a in edge:
        for b in edge:
            yield [a, b, a ^ 0x80000000, b ^ 0x80000000], [b, a, b, a], b
    rng = random.Random(5900)
    for i in range(count):
        a = [rng.getrandbits(32) for _ in range(4)]
        b = [rng.getrandbits(32) for _ in range(4)]
        w = rng.getrandbits(32)
        if i % 4 == 0:
            b[i % 4] = a[i % 4]
        elif i % 4 == 1:
            w = a[i % 3]
        elif i % 4 == 2:
            w = rng.choice(edge)
            a[i % 3] = rng.choice(edge)
        yield a, b, w


def qualify(case, reference, candidate, count):
    words = ctypes.c_uint32 * 4
    tested = 0
    for a, b, w in samples(count):
        expected, actual = words(), words()
        aa, bb = words(*a), words(*b)
        reference(expected, aa, bb, w)
        candidate(actual, aa, bb, w)
        if list(expected) != list(actual):
            raise RuntimeError(f"{case}: exact comparison differs: {a!r} {b!r} {w:08x}")
        tested += 1
    return dict(tested=tested, compared_words=tested * (1 if case == "clip" else 4))


def production_metrics(fixture, directory, clang, objdump, flags, opt):
    rows = []
    for case in ("normal", "flags"):
        out = directory / ("production-" + case)
        out.mkdir()
        ir = out / "guest.ll"
        run([fixture, ir, case])
        source = ir.read_text(encoding="utf-8")
        guest = source.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\\n}", 1)[0]
        if "call <4 x i32> @vu_extreme4(" not in guest:
            raise RuntimeError(f"missing packed comparison: {case}")
        if case == "flags" and "call i32 @vu_clip6_simd(" not in guest:
            raise RuntimeError("missing packed CLIP")
        for host_opt in ("0", opt):
            obj = out / f"guest-o{host_opt}.o"
            selected = [flag for flag in flags if not flag.startswith("-O")]
            run([clang, *selected, "-O" + host_opt, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
            asm = run([objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([objdump, "--section-headers", obj])
            obj.with_suffix(".asm").write_text(asm)
            obj.with_suffix(".sections.txt").write_text(sections)
            rows.append(dict(case=case, host_opt=host_opt,
                             metrics=object_metrics(asm, sections)))
    (directory / "production.json").write_text(json.dumps(rows, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=8192)
    parser.add_argument("--fixture", type=pathlib.Path,
                        help="actual production VU1 IR fixture")
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native x86-64 Linux required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"],
             "-O" + info["opt"]]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for case in ("max", "min", "clip"):
        directory = out / case
        directory.mkdir()
        ref, old, old_metrics = compile_case(case, False, directory, clang, objdump, flags)
        dll, new, new_metrics = compile_case(case, True, directory, clang, objdump, flags)
        row = dict(case=case, reference=old_metrics, candidate=new_metrics,
                   **qualify(case, old, new, args.samples))
        rows.append(row)
        print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    if args.fixture is not None:
        production_metrics(args.fixture.resolve(), out, clang, objdump,
                           flags, info["opt"])
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
