"""Compare exact packed MMI ABS and MIN lowering candidates."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run


def const(n, width, lanes):
    return "<" + ", ".join(f"i{width} {n}" for _ in range(lanes)) + ">"


def reference(width, operation):
    lanes = 128 // width
    t = f"<{lanes} x i{width}>"
    flag = f"<{lanes} x i1>"
    if operation == "min":
        return f"""define internal {t} @reference({t} %a, {t} %b) alwaysinline {{
  %cmp = icmp slt {t} %a, %b
  %r = select {flag} %cmp, {t} %a, {t} %b
  ret {t} %r
}}
"""
    # Mirror the existing emitter: PABSH widens, PABSW wraps in i32.
    wide = f"<{lanes} x i32>"
    start = f"  %wide = sext {t} %a to {wide}\n" if width == 16 else ""
    a = "%wide" if width == 16 else "%a"
    last = f"  %r = trunc {wide} %sat to {t}\n  ret {t} %r" if width == 16 else f"  ret {t} %sat"
    return f"""define internal {t} @reference({t} %a, {t} %b) alwaysinline {{
{start}  %negative = icmp slt {wide} {a}, zeroinitializer
  %neg = sub {wide} zeroinitializer, {a}
  %abs = select {flag} %negative, {wide} %neg, {wide} {a}
  %is_min = icmp eq {wide} {a}, {const(-(1 << (width - 1)), 32, lanes)}
  %sat = select {flag} %is_min, {wide} {const((1 << (width - 1)) - 1, 32, lanes)}, {wide} %abs
{last}
}}
"""


def compile_case(width, operation, candidate, directory, clang, objdump, flags):
    lanes = 128 // width
    t = f"<{lanes} x i{width}>"
    name = "native" if candidate else "reference"
    if candidate:
        source = (ROOT / "src/llvm/ee_mmi_native_abs_min_ir.h").read_text()
        marker = 'k_mmi_native_abs_min_ir[] = R"IR('
        if source.count(marker) != 1:
            raise RuntimeError("native MMI definition differs")
        helpers = source.split(marker, 1)[1].split(')IR"', 1)[0]
        call = f"@mmi_p{operation}_{width}({t} %a"
        call += f", {t} %b)" if operation == "min" else ")"
    else:
        helpers = reference(width, operation)
        call = f"@reference({t} %a, {t} %b)"
    ir = directory / (name + ".ll")
    ir.write_text(helpers + f"""
define void @probe(ptr %out, ptr %ap, ptr %bp) {{
  %a = load {t}, ptr %ap, align 1
  %b = load {t}, ptr %bp, align 1
  %r = call {t} {call}
  store {t} %r, ptr %out, align 1
  ret void
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    if candidate:
        opcode = ("pabs" if operation == "abs" else "pmins") + ("w" if width == 16 else "d")
        if not re.search(r"\bv?" + opcode + r"\b", asm):
            raise RuntimeError(f"missing packed {opcode}\n{asm}")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    fn.argtypes = [ctypes.c_void_p] * 3
    fn.restype = None
    return dll, fn, object_metrics(asm, sections)


def samples(width, count):
    lanes = 128 // width
    limit = 1 << (width - 1)
    edge = [-limit, -limit + 1, -32768 if width == 32 else -16384,
            -1, 0, 1, limit - 2, limit - 1]
    for a in edge:
        for b in edge:
            yield [a, b] * (lanes // 2), [b, a] * (lanes // 2)
    # Exhaust every halfword input, in distinct packed lanes.
    if width == 16:
        for a in range(-limit, limit, lanes):
            yield list(range(a, a + lanes)), list(range(-a - lanes, -a))
    rng = random.Random(5900)
    for i in range(count):
        a = [rng.randrange(-limit, limit) for _ in range(lanes)]
        b = [rng.randrange(-limit, limit) for _ in range(lanes)]
        if i % 4 == 0:
            a[i % lanes] = -limit
        if i % 4 == 1:
            b[i % lanes] = a[i % lanes]
        yield a, b


def qualify(width, operation, reference_fn, candidate_fn, count):
    lanes = 128 // width
    vec = (ctypes.c_int16 if width == 16 else ctypes.c_int32) * lanes
    limit = (1 << (width - 1)) - 1
    tested = 0
    for a, b in samples(width, count):
        aa, bb = vec(*a), vec(*b)
        old, new = vec(), vec()
        reference_fn(old, aa, bb)
        candidate_fn(new, aa, bb)
        expected = ([min(abs(x), limit) for x in a] if operation == "abs" else
                    [min(x, y) for x, y in zip(a, b)])
        if list(old) != expected or list(new) != expected:
            raise RuntimeError(f"MMI exact mismatch: {a!r}, {b!r}")
        tested += lanes
    return tested


def production_metrics(fixture, directory, clang, objdump, flags, opt):
    rows = []
    for mode in ("abs-word", "abs-half"):
        for level in (0, 3):
            out = directory / f"{mode}-o{level}"
            out.mkdir()
            ir = out / "guest.ll"
            run([fixture, ir, str(level), mode])
            source = ir.read_text(encoding="utf-8")
            suffix = "v4i32" if mode == "abs-word" else "v8i16"
            for intrinsic in ("abs", "umin"):
                if f"@llvm.{intrinsic}.{suffix}(" not in source:
                    raise RuntimeError(f"missing production {intrinsic}: {mode}")
            obj = out / "guest.o"
            run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
            asm = run([objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([objdump, "--section-headers", obj])
            (out / "guest.asm").write_text(asm)
            (out / "guest.sections.txt").write_text(sections)
            rows.append(dict(mode=mode, emitter_opt=level, host_opt=opt,
                             metrics=object_metrics(asm, sections)))
    (directory / "production.json").write_text(json.dumps(rows, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=4096)
    parser.add_argument("--fixture", type=pathlib.Path,
                        help="actual production MMI1 IR fixture")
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
    for width in (16, 32):
        for operation in ("abs", "min"):
            name = "p" + operation + ("h" if width == 16 else "w")
            directory = out / name
            directory.mkdir()
            ref, old, old_metrics = compile_case(width, operation, False, directory, clang, objdump, flags)
            dll, new, new_metrics = compile_case(width, operation, True, directory, clang, objdump, flags)
            row = dict(operation=name, reference=old_metrics, candidate=new_metrics,
                       compared_lanes=qualify(width, operation, old, new, args.samples))
            rows.append(row)
            print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    if args.fixture is not None:
        production_metrics(args.fixture.resolve(), out, clang, objdump,
                           flags, info["opt"])
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
