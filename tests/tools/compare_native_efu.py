"""Qualify native EFU arithmetic against the existing strict runtime probe.

Candidate returns zero on refusal, not a guest result. The original
callback is still required for refusal; this harness compares admitted
arithmetic and latency without modifying the production emitter.
"""
import argparse
import ctypes
import json
import pathlib
import random
import re
import subprocess

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run

OPS = [["esadd",112,11,"square"],["ersadd",113,18,"square_rcp"],["eleng",114,18,"square_root"],["erleng",115,24,"square_rsqrt"],["esum",118,12,"sum"],["esqrt",120,12,"root"],["ersqrt",121,18,"rsqrt"],["ercpr",122,12,"rcp"]]


def compile_candidate(name, kind, directory, clang, objdump, flags):
    source = (ROOT / "src/llvm/ee_efu_native_ir.h").read_text()
    marker = 'k_efu_native_simple_ir[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("EFU helper differs")
    body = source.split(marker, 1)[1].split(')IR"', 1)[0]
    scalar = kind in ("root", "rsqrt", "rcp")
    arg = "i32 %scalar" if scalar else "<4 x i32> %words"
    load = "  %scalar = extractelement <4 x i32> %words, i32 %component\n" if scalar else ""
    ir = directory / "native.ll"
    ir.write_text(body + f"""
define i64 @probe(ptr %vf, i32 %component) {{
  %words = load <4 x i32>, ptr %vf, align 4
{load}  %r = call i64 @efu_native_{name}({arg})
  ret i64 %r
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    expected = []
    if kind.startswith("square"):
        expected += ["mul", "add"]
    elif kind == "sum":
        expected += ["add"]
    if kind in ("root", "rsqrt", "square_root", "square_rsqrt"):
        expected += ["sqrt"]
    if kind in ("rcp", "rsqrt", "square_rcp", "square_rsqrt"):
        expected += ["div"]
    for opcode in expected:
        if not re.search(r"\bv?" + opcode + r"(?:ss|ps)\b", asm):
            raise RuntimeError(f"{name}: missing native {opcode}")
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    fn.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32]
    fn.restype = ctypes.c_uint64
    return dll, fn, object_metrics(asm, sections)


def samples(count):
    edge = [0, 1, 0x007fffff, 0x80000000, 0x807fffff, 0x00800000,
            99 << 23, 100 << 23, (154 << 23) | 0x7fffff, 155 << 23,
            0x3f800000, 0xbf800000, 0x7f7fffff, 0x7f800000, 0xffffffff]
    for component in range(4):
        for value in edge:
            yield component, [value] * 4
            lanes = [0x3f800001, 0x40000001, 0x40800001, 0x41000001]
            lanes[component] = value
            yield component, lanes
    rng = random.Random(5900)
    for i in range(count):
        if i % 4 == 0:
            lanes = [rng.getrandbits(32) for _ in range(4)]
        else:
            lanes = [(rng.getrandbits(32) & 0x7fffff) |
                     (rng.randrange(100, 155) << 23) for _ in range(4)]
            if i % 4 == 1:
                lanes = [x | ((i & 4) << 29) for x in lanes]
            elif i % 4 == 2:
                lanes[i % 3] = rng.choice(edge[:5])
            else:
                lanes[i % 4] ^= 0x80000000
        yield i % 4, lanes


def admitted(kind, component, lanes):
    exps = [(x >> 23) & 255 for x in lanes]
    if kind in ("root", "rsqrt", "rcp"):
        return 100 <= exps[component] <= 154
    if kind == "sum":
        return (all(e == 0 or 100 <= e <= 154 for e in exps)
                and len({x >> 31 for x in lanes}) == 1)
    return (all(e == 0 or 100 <= e <= 154 for e in exps[:3])
            and (kind not in ("square_rcp", "square_rsqrt") or any(exps[:3])))


def qualify(probe, op, fn, count):
    name, index, latency, kind = op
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
        bits, cycles = row.split()
        expected = int(bits, 16)
        if int(cycles) != latency:
            raise RuntimeError("existing runtime latency changed")
        result = fn(words(*lanes), component)
        take = admitted(kind, component, lanes)
        stats["tested"] += 1
        if not take:
            stats["refused"] += 1
            if result:
                raise RuntimeError("exceptional input admitted")
            continue
        stats["admitted"] += 1
        if result >> 32 != latency:
            raise RuntimeError("native latency differs")
        value = result & 0xffffffff
        a, b = expected & 0x7fffffff, value & 0x7fffffff
        delta = abs(a - b)
        if ((expected ^ value) & 0x80000000 or
                (a == 0) != (b == 0) or delta > 16):
            raise RuntimeError(f"{name}: result {expected:08x} -> {value:08x}; {lanes!r}")
        stats["changed"] += value != expected
        stats["max_encoding_steps"] = max(stats["max_encoding_steps"], delta)
    if not stats["admitted"] or not stats["refused"]:
        raise RuntimeError("incomplete admission coverage")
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
        dll, fn, metrics = compile_candidate(op[0], op[3], directory, clang, objdump, flags)
        row = dict(operation=op[0], latency=op[2], **metrics,
                   **qualify(args.probe.resolve(), op, fn, args.samples))
        rows.append(row)
        print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
