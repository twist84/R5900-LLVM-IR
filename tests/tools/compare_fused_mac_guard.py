"""Compare the A6 fused MAC admission and codegen against V5.

This deliberately uses the existing V5 guarded MAC as the fallback.
No production policy is selected by this experiment.
"""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run
from compare_native_add import shape
from compare_native_fma import adapter, admission_probe, compile_case, production_guard


def candidate(lanes):
    name = "k_fused_mac_scalar_ir" if lanes == 1 else "k_fused_mac_packed_ir"
    source = (ROOT / "src/llvm/ee_fused_mac_ir.h").read_text()
    marker = name + '[] = R"IR('
    if source.count(marker) != 1:
        raise RuntimeError("fused candidate definition differs")
    return source.split(marker, 1)[1].split(')IR"', 1)[0]


def combined_candidate(helpers, lanes):
    word, _, _ = shape(lanes)
    aggregate = "{ " + word + ", i1 }"
    prior = "native_mac_try" if lanes == 1 else "native_mac_try4"
    fused = "native_fused_mac_try" if lanes == 1 else "native_fused_mac_try4"
    old = f"call {aggregate} @{prior}("
    if helpers.count(old) != 1:
        raise RuntimeError("production MAC call differs")
    helpers = helpers.replace(old, f"call {aggregate} @fused_or_prior(", 1)
    args = f"{word} %acc, {word} %a, {word} %b, i1 %subtract, i1 %blocked"
    return helpers + candidate(lanes) + f"""
define internal {aggregate} @fused_or_prior({args}) alwaysinline {{
entry:
  %r = call {aggregate} @{fused}({args})
  %ok = extractvalue {aggregate} %r, 1
  br i1 %ok, label %native, label %fallback
native:
  ret {aggregate} %r
fallback:
  %old = call {aggregate} @{prior}({args})
  ret {aggregate} %old
}}
"""


def compile_candidate(root, out, case, lanes, subtract, clang, objdump, flags):
    helpers = (root / "approximate" / (case + ".ll")).read_text().split(
        "define void @probe(", 1)[0]
    helpers = combined_candidate(production_guard(helpers, lanes), lanes)
    fused = "native_fused_mac_try" if lanes == 1 else "native_fused_mac_try4"
    prior = "native_mac_try" if lanes == 1 else "native_mac_try4"
    admission = admission_probe(lanes, subtract).replace("@" + prior + "(", "@" + fused + "(")
    ir = out / "fused-guarded.ll"
    ir.write_text(helpers + adapter(lanes, subtract, False))
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    opcode = "ss" if lanes == 1 else "ps"
    if not re.search(r"\bv(?:f|fn)m(?:add|sub)\d*" + opcode + r"\b", asm):
        raise RuntimeError("scalar/packed FMA instruction missing")
    qualification = out / "fused-qualification.ll"
    qualification.write_text(ir.read_text() + adapter(lanes, subtract, False, latched=True) + admission)
    lib = qualification.with_suffix(".so")
    run([clang, *flags, "-shared", "-fPIC", "-x", "ir", qualification, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    return dll, object_metrics(asm, sections)


def qualify(reference, candidate_dll, lanes, subtract, count):
    word = ctypes.c_uint32
    ptr = ctypes.POINTER(word)
    for dll in (reference, candidate_dll):
        for name in ("entry", "entry_latched"):
            fn = getattr(dll, name)
            fn.argtypes = [ptr] * 4
            fn.restype = None
        dll.admission.argtypes = [ptr] * 3
        dll.admission.restype = word
    vec = word * lanes
    output = word * (4 * lanes)
    rng = random.Random(5900)
    stats = dict(calls=0, admitted=0, fallback=0, latch_checks=0,
                 changed_lanes=0, max_encoding_steps=0)
    for index in range(count):
        values = [[rng.getrandbits(32) for _ in range(lanes)] for _ in range(3)]
        if index % 4:
            values = [[(x & 0x807fffff) | (rng.randrange(100, 155) << 23)
                       for x in v] for v in values]
        if index % 8 == 2:
            values[2] = [0x3f800000] * lanes
            values[0] = [x ^ (0 if subtract else 0x80000000) for x in values[1]]
        elif index % 8 == 3:
            values[0][0] = rng.choice([0, 1, 0x80000000, 0x807fffff])
        elif index % 8 == 5:
            values[1][0] = rng.choice([0, 1, 0x80000000, 0x807fffff])
        elif index % 8 == 6:
            # Force product exponent base/base+1 around the cancellation window.
            for lane in range(lanes):
                ea, eb = rng.randrange(115, 140), rng.randrange(115, 140)
                ec = ea + eb - 127 + rng.randrange(-3, 5)
                values[1][lane] = (ea << 23) | rng.getrandbits(23)
                values[2][lane] = (eb << 23) | rng.getrandbits(23)
                values[0][lane] = (ec << 23) | rng.getrandbits(23) | (0 if subtract else 0x80000000)
        args = [vec(*v) for v in values]
        old, new = output(), output()
        reference.entry(old, *args)
        candidate_dll.entry(new, *args)
        admitted = bool(candidate_dll.admission(*args))
        stats["calls"] += 1
        if admitted:
            if not reference.admission(*args):
                raise RuntimeError("fused admission is not a subset of V5")
            stats["admitted"] += 1
            if list(old)[lanes:] != list(new)[lanes:]:
                raise RuntimeError("fused range/sticky flags changed")
            for lane in range(lanes):
                a, b = old[lane], new[lane]
                delta = abs((a & 0x7fffffff) - (b & 0x7fffffff))
                if ((a ^ b) & 0x80000000 or
                        ((a & 0x7fffffff) == 0) != ((b & 0x7fffffff) == 0) or delta > 4):
                    raise RuntimeError(f"fused result differs: {a:08x} -> {b:08x}")
                stats["changed_lanes"] += a != b
                stats["max_encoding_steps"] = max(stats["max_encoding_steps"], delta)
        else:
            stats["fallback"] += 1
            if list(old) != list(new):
                raise RuntimeError("non-fused fallback differs")
        if index % 16 == 0:
            reference.entry_latched(old, *args)
            candidate_dll.entry_latched(new, *args)
            if list(old) != list(new):
                raise RuntimeError("latched fallback differs")
            stats["latch_checks"] += 1
    if not stats["admitted"] or not stats["fallback"] or not stats["latch_checks"]:
        raise RuntimeError("incomplete fused qualification")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=8192)
    args = parser.parse_args()
    root = args.codegen.resolve()
    info = json.loads((root / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu" or info["march"] != "x86-64-v3":
        parser.error("requires x86-64-v3 Linux for hardware FMA qualification")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"],
             "-O" + info["opt"], "-ffp-contract=off"]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for lanes in (1, 4):
        for subtract in (False, True):
            case = ("scalar" if lanes == 1 else "packed") + ("_msub" if subtract else "_madd")
            directory = out / case
            directory.mkdir()
            reference, _, metrics = compile_case(root, directory, case, lanes, subtract,
                                                  "native-guarded", clang, objdump, flags)
            dll, candidate_metrics = compile_candidate(root, directory, case, lanes, subtract,
                                                       clang, objdump, flags)
            row = dict(case=case, reference=metrics, candidate=candidate_metrics,
                       **qualify(reference, dll, lanes, subtract, args.samples))
            rows.append(row)
            print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
