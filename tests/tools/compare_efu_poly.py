"""Qualify bounded EFU polynomial candidates against the runtime probe."""
import argparse
import ctypes
import json
import pathlib
import random
import re
import struct
import subprocess

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run

OPS = (("esin", 0x7c, 29), ("eatan", 0x7d, 54), ("eatanxy", 0x74, 54),
       ("eatanxz", 0x75, 54), ("eexp", 0x7e, 44))


def bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def value(word):
    return struct.unpack("<f", struct.pack("<I", word))[0]


def compile_candidate(name, directory, clang, objdump, flags):
    source = (ROOT / "src/llvm/ee_efu_poly_ir.h").read_text()
    marker = 'k_efu_native_poly_ir[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("EFU polynomial helper differs")
    body = source.split(marker, 1)[1].split(')IR"', 1)[0]
    if name == "eatan":
        call = "  %r = call i64 @efu_native_atan(i32 %scalar, i32 1065353216)"
    elif name in ("eatanxy", "eatanxz"):
        lane = 1 if name == "eatanxy" else 2
        call = (f"  %y = extractelement <4 x i32> %words, i32 {lane}\n"
                "  %x = extractelement <4 x i32> %words, i32 0\n"
                "  %r = call i64 @efu_native_atan(i32 %y, i32 %x)")
    else:
        call = f"  %r = call i64 @efu_native_{name}(i32 %scalar)"
    ir = directory / "native.ll"
    ir.write_text(body + f"""
define i64 @probe(ptr %vf, i32 %component) {{
  %words = load <4 x i32>, ptr %vf, align 4
  %scalar = extractelement <4 x i32> %words, i32 %component
{call}
  ret i64 %r
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    for opcode in (("mul", "add", "div") if name != "esin" else ("mul", "add")):
        if not re.search(r"\bv?" + opcode + r"(?:ss|ps)\b", asm):
            raise RuntimeError(f"{name}: missing native {opcode}\n{asm}")
    if re.search(r"\bv(?:f|fn)m(?:add|sub)", asm):
        raise RuntimeError("unexpected contraction")
    library = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", library])
    dll = ctypes.CDLL(str(library))
    fn = dll.probe
    fn.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32]
    fn.restype = ctypes.c_uint64
    return dll, fn, object_metrics(asm, sections)


def samples(count):
    edges = [0, 1, 0x80000000, 0x007fffff, 0x7f800000, 0xffffffff,
             bits(-1.0), bits(1.0), bits(0.125), bits(0.5),
             bits(0.75), bits(1.5), bits(2.0), bits(8.0)]
    for component in range(4):
        for a in edges:
            for b in edges:
                lanes = [a, b, b, a]
                yield component, lanes
    rng = random.Random(5900)
    for i in range(count):
        if i % 4 == 0:
            lanes = [rng.getrandbits(32) for _ in range(4)]
        elif i % 4 == 1:
            lanes = [bits(rng.uniform(-1.0, 1.0)) for _ in range(4)]
        elif i % 4 == 2:
            lanes = [bits(rng.uniform(0.125, 2.0)) for _ in range(4)]
        else:
            lanes = [bits(rng.uniform(0.125, 7.99)) for _ in range(4)]
        yield i % 4, lanes


def admitted(name, component, lanes):
    if name in ("esin", "eexp"):
        return 0x3e000000 <= (lanes[component] & 0x7fffffff) <= 0x3f800000
    y, x = ((lanes[component], bits(1.0)) if name == "eatan" else
            (lanes[1 if name == "eatanxy" else 2], lanes[0]))
    if not all(0x3e000000 <= word < 0x41000000 for word in (y, x)):
        return False
    # Reproduce the explicit binary32 reduction, not a double quotient.
    numerator = value(bits(value(y) - value(x)))
    denominator = value(bits(value(y) + value(x)))
    reduced = bits(numerator / denominator) & 0x7fffffff
    return 0x3e000000 <= reduced <= 0x3f000000


def qualify(probe, op, fn, count):
    name, index, latency = op
    cases = list(samples(count))
    request = "".join(f"{index:x} {component:x} " +
                      " ".join(f"{x:08x}" for x in lanes) + "\n"
                      for component, lanes in cases)
    ref = subprocess.run([str(probe)], input=request, text=True,
                         capture_output=True, check=True)
    rows = ref.stdout.splitlines()
    if len(rows) != len(cases) or ref.stderr:
        raise RuntimeError("runtime probe output differs")
    stats = dict(tested=0, admitted=0, refused=0, changed=0, max_encoding_steps=0)
    words = ctypes.c_uint32 * 4
    for (component, lanes), row in zip(cases, rows):
        expected, cycles = row.split()
        expected = int(expected, 16)
        if int(cycles) != latency:
            raise RuntimeError("reference latency differs")
        result = fn(words(*lanes), component)
        stats["tested"] += 1
        if not admitted(name, component, lanes):
            stats["refused"] += 1
            if result:
                raise RuntimeError("unexpected admission")
            continue
        stats["admitted"] += 1
        if result >> 32 != latency:
            raise RuntimeError("native latency differs")
        actual = result & 0xffffffff
        delta = abs((expected & 0x7fffffff) - (actual & 0x7fffffff))
        if ((expected ^ actual) & 0x80000000 or
                (expected & 0x7fffffff == 0) != (actual & 0x7fffffff == 0)
                or delta > 32):
            raise RuntimeError(f"{name}: {expected:08x} -> {actual:08x}; {lanes!r}")
        stats["changed"] += expected != actual
        stats["max_encoding_steps"] = max(stats["max_encoding_steps"], delta)
    if not stats["admitted"] or not stats["refused"]:
        raise RuntimeError("incomplete polynomial coverage")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=pathlib.Path, required=True)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=4096)
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native x86-64 Linux required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"],
             "-O" + info["opt"], "-ffp-contract=off"]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for op in OPS:
        directory = out / op[0]
        directory.mkdir()
        dll, fn, metrics = compile_candidate(op[0], directory, clang, objdump, flags)
        row = dict(operation=op[0], latency=op[2], **metrics,
                   **qualify(args.probe.resolve(), op, fn, args.samples))
        rows.append(row)
        print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
