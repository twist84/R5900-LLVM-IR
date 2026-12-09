"""Measure already-qualified arithmetic probes in one native executable.

Compile the retained LLVM IR into separate objects with distinct entry
symbols. No Python/ctypes or shared-library dispatch in the timed loop.
"""
import argparse
import json
import pathlib

from compare_fmac_codegen import ROOT, recorded_tools, run

GROUPS = {
    "add": ("scalar_add", "scalar_sub", "packed_add", "packed_sub"),
    "root": ("sqrt", "rsqrt", "div"),
    "fma": ("scalar_madd", "scalar_msub", "packed_madd", "packed_msub"),
    "conversion": tuple(f"{shape}_{op}{fraction}" for shape in ("scalar", "packed")
                        for op in ("ftoi", "itof") for fraction in (0, 4, 12, 15)),
}


def adapt(src, group, symbol):
    original = "entry" if group == "fma" else "probe"
    marker = ("define i32 @" if group == "root" else "define void @") + original + "("
    if src.count(marker) != 1:
        raise RuntimeError("unexpected qualified probe definition")
    src = src.replace(marker, marker.replace("@" + original, "@timed_probe"), 1)
    src = src.replace("define i32 @timed_probe(", "define internal i32 @timed_probe(", 1)
    src = src.replace("define void @timed_probe(", "define internal void @timed_probe(", 1)
    body = {
        "add": "  call void @timed_probe(ptr %out, ptr %a, ptr %b)\n",
        "conversion": "  call void @timed_probe(ptr %out, ptr %a)\n",
        "fma": "  call void @timed_probe(ptr %out, ptr %acc, ptr %a, ptr %b)\n",
        "root": "  %av = load i32, ptr %a, align 4\n"
                "  %bv = load i32, ptr %b, align 4\n"
                "  %r = call i32 @timed_probe(i32 %av, i32 %bv)\n"
                "  store i32 %r, ptr %out, align 4\n",
    }[group]
    return src + f"\ndefine void @{symbol}(ptr %out, ptr %acc, ptr %a, ptr %b) {{\n" + body + "  ret void\n}\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    for group in GROUPS:
        parser.add_argument("--" + group, type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=16384)
    parser.add_argument("--rounds", type=int, default=8)
    args = parser.parse_args()
    if not 1024 <= args.samples <= 1000000 or not 1 <= args.rounds <= 100:
        parser.error("sample count or rounds outside supported bounds")
    metadata = json.loads((args.codegen / "toolchain.json").read_text())
    clang, cxx, _ = recorded_tools(metadata)
    flags = ["--target=" + metadata["target"], "-march=" + metadata["march"],
             "-O" + metadata["opt"], "-ffp-contract=off"]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    commands, objects, declarations, entries = [], [], [], []
    for group, cases in GROUPS.items():
        source = getattr(args, group)
        if json.loads((source / "toolchain.json").read_text()) != metadata:
            raise RuntimeError("experiment toolchain differs")
        # Require completed differential qualification before benchmarking.
        results = json.loads((source / "results.json").read_text())
        for case in cases:
            policies = [r["policy"] for r in results if r["case"] == case]
            expected = (["strict", "native-normal", "native-zero"] if group == "add"
                        else ["strict", "product", "native-separate", "native-fused", "native-guarded-before", "native-guarded"]
                        if group == "fma" else ["strict", "native", "estimate"]
                        if case == "rsqrt" else ["strict", "native"])
            if sorted(policies) != sorted(expected):
                raise RuntimeError(f"incomplete qualification for {case}")
            lanes = 4 if case.startswith("packed") else 1
            fields = {"root": 1, "add": 3, "fma": 4, "conversion": 1}[group]
            for policy in expected:
                symbol = "timed_" + case + "_" + policy.replace("-", "_")
                ir = out / (symbol + ".ll")
                ir.write_text(adapt((source / case / (policy + ".ll")).read_text(),
                                    group, symbol), encoding="utf-8")
                obj = ir.with_suffix(".o")
                command = [clang, *flags, "-x", "ir", "-c", str(ir), "-o", str(obj)]
                run(command)
                commands.append(command)
                objects.append(str(obj))
                declarations.append(f'extern "C" void {symbol}(word*, const word*, const word*, const word*);')
                entries.append(f'    {{"{case}", "{policy}", "{group}", {symbol}, {lanes}, {fields}}},')
    (out / "timed_cases.h").write_text("\n".join(declarations) + "\nconstexpr s_case k_cases[] = {\n" +
                                     "\n".join(entries) + "\n};\n", encoding="utf-8")
    exe = out / "native_timing.exe"
    command = [cxx, *flags, "-std=c++23", "-Wall", "-Wextra", "-Werror", "-I", str(out),
               str(ROOT / "tests/tools/native_arithmetic_timing.cpp"), *objects, "-o", str(exe)]
    run(command)
    commands.append(command)
    (out / "commands.json").write_text(json.dumps(commands, indent=2), encoding="utf-8")
    (out / "toolchain.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    result = run([exe, str(args.samples), str(args.rounds)])
    (out / "timings.jsonl").write_text(result, encoding="utf-8")
    print(result, end="")


if __name__ == "__main__":
    main()
