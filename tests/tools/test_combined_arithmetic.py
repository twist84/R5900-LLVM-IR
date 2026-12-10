"""Compile combined production-emitted arithmetic IR and compare COP1 MAC."""
import argparse
import ctypes
import json
import pathlib
import random
import re

from compare_fmac_codegen import discover_tools, recorded_tools, run
from census_cold_paths import capture_census


def compile_module(clang, flags, path):
    for opt in ("0", "3"):
        run([clang, *flags, "-O" + opt, "-x", "ir", "-c", path,
             "-o", path.with_suffix(".O" + opt + ".o")])
    capture_census(path)


def require_text(path, markers):
    text = path.read_text()
    for marker in markers:
        if marker not in text:
            raise RuntimeError(f"{path.name}: missing {marker}")
    return text


def cop1_probe(text):
    # Extract only the actual emitted internal helper definitions, following
    # their call dependencies. Guest runtime declarations are not stubs.
    definitions = {}
    for match in re.finditer(r"(?m)^define internal [^\n]*?@([\w.]+)\([^\n]*\{\n[\s\S]*?^\}", text):
        name = match.group(1)
        if name in definitions:
            raise RuntimeError("duplicate helper " + name)
        definitions[name] = match.group(0)
    declarations = dict((m.group(1), m.group(0)) for m in
                        re.finditer(r"(?m)^declare [^\n]*?@([\w.]+)\([^\n]*", text))
    pending = ["ee_cop1_mac_bits", "ee_cop1_mac_bits_prior", "native_mac_try"]
    selected = {}
    while pending:
        name = pending.pop()
        if name in selected:
            continue
        if name in definitions:
            body = definitions[name]
            selected[name] = body
            pending.extend(n for n in re.findall(r"@([\w.]+)\(", body) if n != name)
        elif name.startswith("llvm.") and name in declarations:
            selected[name] = declarations[name]
        else:
            raise RuntimeError("unexpected COP1 helper dependency " + name)
    result = "\n".join(selected.values()) + "\n"
    aggregate = "{ i32, i1, i1, i1 }"
    for symbol, helper in (("current", "ee_cop1_mac_bits"),
                           ("prior", "ee_cop1_mac_bits_prior")):
        result += f"""
define void @{symbol}(ptr %out, i32 %acc, i32 %a, i32 %b, i32 %sub, i32 %latch) {{
  %subtract = icmp ne i32 %sub, 0
  %latched = icmp ne i32 %latch, 0
  %r = call {aggregate} @{helper}(i32 %acc, i32 %a, i32 %b, i1 %subtract, i1 %latched)
"""
        for index in range(4):
            result += f"  %v{index} = extractvalue {aggregate} %r, {index}\n"
            value = f"%v{index}"
            if index:
                result += f"  %wide{index} = zext i1 {value} to i32\n"
                value = f"%wide{index}"
            result += f"  %p{index} = getelementptr i32, ptr %out, i32 {index}\n"
            result += f"  store i32 {value}, ptr %p{index}, align 4\n"
        result += "  ret void\n}\n"
    result += """
define i32 @admission(i32 %acc, i32 %a, i32 %b, i32 %sub, i32 %latch) {
  %subtract = icmp ne i32 %sub, 0
  %latched = icmp ne i32 %latch, 0
  %r = call { i32, i1 } @native_mac_try(i32 %acc, i32 %a, i32 %b, i1 %subtract, i1 %latched)
  %ok = extractvalue { i32, i1 } %r, 1
  %out = zext i1 %ok to i32
  ret i32 %out
}
"""
    return result


def qualify_cop1(clang, flags, text, output):
    path = output / "cop1-mac.ll"
    path.write_text(cop1_probe(text))
    library = path.with_suffix(".so")
    run([clang, *flags, "-O3", "-shared", "-fPIC", "-x", "ir", path, "-o", library])
    dll = ctypes.CDLL(str(library))
    word = ctypes.c_uint32
    args = [word] * 5
    for symbol in ("current", "prior"):
        fn = getattr(dll, symbol)
        fn.argtypes = [ctypes.POINTER(word)] + args
        fn.restype = None
    dll.admission.argtypes = args
    dll.admission.restype = word
    rng = random.Random(5900)
    stats = dict(admitted=0, fallback=0, latched=0, max_encoding_steps=0)
    samples = [(0x3f800000, 0x40000000, 0x40400000, 0, 0),
               (0x3f800000, 0x3f800000, 0x3f800000, 1, 0),
               (0x7fffffff, 0x7fffffff, 0x7fffffff, 0, 1)]
    for i in range(16384):
        values = [rng.getrandbits(32) for _ in range(3)]
        if i % 4:
            values = [(x & 0x807fffff) | (rng.randrange(100, 155) << 23)
                      for x in values]
        if i % 8 == 2:
            values[0] = values[1]
            values[2] = 0x3f800000
        samples.append((*values, int(i % 8 == 2 or i & 1), int(i % 16 == 0)))
    for sample in samples:
        prior, current = (word * 4)(), (word * 4)()
        dll.prior(prior, *sample)
        dll.current(current, *sample)
        admitted = bool(dll.admission(*sample))
        if sample[-1]:
            stats["latched"] += 1
            if admitted:
                raise RuntimeError("latched COP1 MAC admitted")
        if not admitted:
            stats["fallback"] += 1
            if list(prior) != list(current):
                raise RuntimeError(f"COP1 fallback differs: {sample!r}")
        else:
            stats["admitted"] += 1
            delta = abs((prior[0] & 0x7fffffff) - (current[0] & 0x7fffffff))
            stats["max_encoding_steps"] = max(stats["max_encoding_steps"], delta)
            if (delta > 8 or ((prior[0] ^ current[0]) & 0x80000000) or
                    ((prior[0] & 0x7fffffff) == 0) != ((current[0] & 0x7fffffff) == 0) or
                    list(prior)[1:] != list(current)[1:]):
                raise RuntimeError(f"COP1 native result differs: {sample!r}")
    if not all(stats[k] for k in ("admitted", "fallback", "latched")):
        raise RuntimeError("COP1 MAC path coverage incomplete")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ee", type=pathlib.Path, required=True)
    parser.add_argument("--vu", type=pathlib.Path, required=True)
    parser.add_argument("--codegen", type=pathlib.Path)
    parser.add_argument("--aggressive", action="store_true")
    parser.add_argument("--mixed-add", action="store_true")
    parser.add_argument("--estimate", action="store_true")
    parser.add_argument("--strict", action="store_true",
                        help="compile the same real modules with strict-only emission")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    if args.estimate:
        args.mixed_add = True
    if args.mixed_add:
        args.aggressive = True
    if args.strict and args.aggressive:
        parser.error("strict and aggressive are mutually exclusive")
    if (args.strict or args.aggressive) and args.codegen is None:
        clang, _, _ = discover_tools()
        flags = ["--target=x86_64-unknown-linux-gnu", "-march=x86-64-v3",
                 "-ffp-contract=off"]
    else:
        if args.codegen is None:
            parser.error("approximate qualification requires --codegen")
        metadata = json.loads((args.codegen / "toolchain.json").read_text())
        clang, _, _ = recorded_tools(metadata)
        flags = ["--target=" + metadata["target"], "-march=" + metadata["march"],
                 "-ffp-contract=off"]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    ee = out / "combined-ee.ll"
    run([args.ee.resolve(), ee, "ir_arithmetic_combined"])
    if args.strict:
        # These names are reserved for the opt-in helpers. Strict still
        # contains the original integer operations and public helper names.
        paths = [ee]
        for mode in ("conversions", "acc", "q", "p"):
            path = out / ("vu1-" + mode + ".ll")
            (out / ("vu1-" + mode + "-state.txt")).write_text(
                run([args.vu.resolve(), path, mode]))
            paths.append(path)
        forbidden = ("@native_mac_try(", "@native_mac_try4(",
                     "@ee_native_add_bits(", "@vu_native_add4(",
                     "@native_vu_from_fixed", "@native_vu_to_fixed",
                     "@ee_cop1_mac_bits_prior(", "@vu_fmac4_prior(",
                     "@estimate_div_bits(", "@estimate_rsqrt_bits(")
        for path in paths:
            module = require_text(path, ("@vu_fmac4(",))
            if any(marker in module for marker in forbidden):
                raise RuntimeError(f"{path.name}: approximate helper in strict module")
            compile_module(clang, flags, path)
        result = dict(policy="strict-booth-v1", modules=len(paths),
                      optimization_levels=[0, 3], clang=run([clang, "--version"]),
                      compiler_flags=flags)
        (out / "results.json").write_text(json.dumps(result, indent=2))
        print(json.dumps(result, sort_keys=True))
        return
    text = require_text(ee, ("call { i32, i1, i1 } @ee_native_add_bits(",
                            "call { i32, i1, i1, i1 } @ee_cop1_mac_bits(",
                            "call i32 @ee_cop1_radix_quotient(",
                            "call i32 @ee_cop1_radix_root(",
                            "call i32 @ee_cop1_rsqrt_bits(",
                            "call <4 x i32> @native_vu_from_fixed4(",
                            "call <4 x i32> @native_vu_to_fixed4(",
                            "@vu_fmac4_prior("))
    packed_add = "call { <4 x i32>, <4 x i1>, <4 x i1> } @vu_mixed_add4("
    if (packed_add in text) != args.mixed_add:
        raise RuntimeError("unexpected mixed ADD selection in EE")
    if args.aggressive:
        require_text(ee, ("@ee_v5_mul_bits(", "@vu_v5_mul4(", "%safe_a = select"))
    estimate_markers = ("call i32 @estimate_div_bits(i32 %a, i32 %b, i1 true)",
                        "call i32 @estimate_rsqrt_bits(i32 %a, i32 %b, i1 true)")
    if any((marker in text) != args.estimate for marker in estimate_markers):
        raise RuntimeError("unexpected estimate policy in EE")
    compile_module(clang, flags, ee)
    for mode in ("conversions", "acc", "q", "p"):
        path = out / ("vu1-" + mode + ".ll")
        (out / ("vu1-" + mode + "-state.txt")).write_text(
            run([args.vu.resolve(), path, mode]))
        vu_text = require_text(path, ("@native_mac_try4(", "@vu_fmac4_prior("))
        if any((marker in vu_text) != args.estimate for marker in estimate_markers):
            raise RuntimeError("unexpected estimate policy in VU1")
        if (packed_add in vu_text) != args.mixed_add:
            raise RuntimeError("unexpected mixed ADD selection in VU1")
        if args.aggressive:
            require_text(path, ("@ee_v5_mul_bits(", "@vu_v5_mul4(", "%safe_a = select"))
        compile_module(clang, flags, path)
    result = qualify_cop1(clang, flags, text, out)
    result["mixed_packed_add"] = args.mixed_add
    result["estimate"] = args.estimate
    (out / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
