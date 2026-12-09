"""Compile and exercise the actual FMAC helper IR using a pointer-only host ABI."""
import argparse
import json
import pathlib
import subprocess

from compare_fmac_codegen import ROOT, run, wrapper

CASES = [(f"{kind}_{name}", kind, op, False)
         for kind in ("cop1", "scalar", "packed")
         for name, op in (("mul", 2), ("madd", 3), ("msub", 4))]
CASES += [(f"broadcast_{name}", "packed", op, True)
          for name, op in (("mul", 2), ("madd", 3), ("msub", 4))]


def adapter(symbol, kind, broadcast):
    word = "<4 x i32>" if kind == "packed" else "i32"
    rhs = "i32" if broadcast else word
    return f"""
define void @{symbol}(ptr %out, ptr %acc_ptr, ptr %a_ptr, ptr %b_ptr) {{
entry:
  %acc = load {word}, ptr %acc_ptr, align 4
  %a = load {word}, ptr %a_ptr, align 4
  %b = load {rhs}, ptr %b_ptr, align 4
  call void @probe(ptr %out, {word} %acc, {word} %a, {rhs} %b)
  ret void
}}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=65536)
    parser.add_argument("--rounds", type=int, default=16)
    args = parser.parse_args()
    if not 1024 <= args.samples <= 1000000 or not 1 <= args.rounds <= 100:
        parser.error("samples or rounds outside supported bounds")
    root = args.codegen.resolve()
    metadata = json.loads((root / "toolchain.json").read_text())
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    # Reuse the exact recorded compiler and flags, not another PATH lookup.
    clang = next(cmd[0] for cmd in metadata["commands"] if "-x" in cmd)
    cxx = metadata["commands"][0][0]
    for tool, key in ((clang, "clang"), (cxx, "cxx")):
        if run([tool, "--version"]) != metadata[key]:
            raise RuntimeError(f"{tool} changed since codegen")
    target = "--target=" + metadata["target"]
    march = "-march=" + metadata["march"]
    opt = "-O" + metadata["opt"]
    objects, declarations, entries, commands = [], [], [], []
    for name, kind, op, broadcast in CASES:
        for policy in ("strict", "approximate"):
            symbol = f"{policy}_{name}"
            # The underlying helper definitions are those actually compiled
            # in the size comparison; make only its wrapper internal.
            src = (root / policy / (name + ".ll")).read_text()
            if src.count("define void @probe(") != 1:
                raise RuntimeError("unexpected probe definition")
            if not src.endswith(wrapper(kind, op, broadcast)):
                raise RuntimeError("codegen wrapper differs")
            src = src.replace("define void @probe(", "define internal void @probe(", 1)
            ir = out / (symbol + ".ll")
            ir.write_text(src + adapter(symbol, kind, broadcast), encoding="utf-8")
            obj = ir.with_suffix(".o")
            command = [clang, target, march, opt, "-x", "ir", "-c", str(ir), "-o", str(obj)]
            commands.append(command)
            run(command)
            objects.append(str(obj))
            declarations.append(f'extern "C" void {symbol}(word*, const word*, const word*, const word*);')
        lanes = 4 if kind == "packed" else 1
        entries.append(f'    {{"{name}", strict_{name}, approximate_{name}, {lanes}, {op}, '
                       f'{str(kind == "cop1").lower()}, {str(broadcast).lower()}}},')
    header = out / "fmac_cases.h"
    header.write_text("\n".join(declarations) + "\nconstexpr s_case k_cases[] = {\n" +
                      "\n".join(entries) + "\n};\n", encoding="utf-8")
    exe = out / "fmac_native.exe"
    command = [cxx, target, march, opt, "-std=c++23", "-Wall", "-Wextra", "-Werror",
               "-I", str(out), "-I", str(ROOT / "src/runtime"),
               str(ROOT / "tests/tools/fmac_native_qualification.cpp"), *objects, "-o", str(exe)]
    commands.append(command)
    run(command)
    (out / "commands.json").write_text(json.dumps(commands, indent=2), encoding="utf-8")
    result = subprocess.run([str(exe), str(args.samples), str(args.rounds)],
                            check=True, text=True, stdout=subprocess.PIPE)
    (out / "qualification.jsonl").write_text(result.stdout, encoding="utf-8")
    print(result.stdout, end="")


if __name__ == "__main__":
    main()
