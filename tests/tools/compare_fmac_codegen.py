"""Development-only matched native code-size probe for the production FMAC IR.
Run from any directory. Requires a C++23 compiler, clang and llvm-objdump.
Results are static object metrics, not executed instruction counts or timings.
"""
import argparse
import csv
import json
import os
import pathlib
import re
import shutil
import subprocess

ROOT = pathlib.Path(__file__).resolve().parents[2]
EMITTER = r'''
#include "ee_fmac_approx_ir.h"
#include "ee_cop1_add_ir.h"
#include "ee_vu_fmac_ir.h"
#include <iostream>
int main()
{
    std::string ir = "declare i32 @llvm.ctlz.i32(i32, i1 immarg)\n";
    ir += llvm::k_ee_cop1_add_ir;
    llvm::append_selected_cop1_mul_ir(ir);
    ir += llvm::k_ee_cop1_mac_ir;
    ir += llvm::k_vu_fmac_ir;
    llvm::append_selected_vu_fmac4_ir(ir);
    std::cout << ir;
    return !std::cout;
}
'''

# Keep range flags and sticky events observable; otherwise LLVM can remove
# real arithmetic. One exported wrapper per object includes its cold callees.
def wrapper(kind, op, broadcast=False):
    packed = kind == "packed"
    word = "<4 x i32>" if packed else "i32"
    flag = "<4 x i1>" if packed else "i1"
    latch = "zeroinitializer" if packed else "false"
    rhs = "i32" if broadcast else word
    if kind == "cop1" and op == 2:
        fields = [word, flag, flag]
        call = "@ee_cop1_mul_bits(i32 %a, i32 %b)"
    elif kind == "cop1":
        fields = [word, flag, flag, flag]
        subtract = "true" if op == 4 else "false"
        call = f"@ee_cop1_mac_bits(i32 %acc, i32 %a, i32 %b, i1 {subtract}, i1 false)"
    else:
        fields = [word, flag, flag, word]
        helper = "vu_fmac4" if packed else "vu_fmac"
        b = "%splat" if broadcast else "%b"
        call = f"@{helper}(i32 {op}, {word} %acc, {word} %a, {word} {b}, {flag} {latch})"
    aggregate = "{ " + ", ".join(fields) + " }"
    lines = [f"define void @probe(ptr %out, {word} %acc, {word} %a, {rhs} %b) {{",
             "entry:"]
    if broadcast:
        lines += ["  %lane = insertelement <4 x i32> poison, i32 %b, i64 0",
                  "  %splat = shufflevector <4 x i32> %lane, <4 x i32> poison, <4 x i32> zeroinitializer"]
    lines.append(f"  %r = call {aggregate} {call}")
    for i, field in enumerate(fields):
        lines.append(f"  %v{i} = extractvalue {aggregate} %r, {i}")
        value = f"%v{i}"
        if field == flag:
            lines.append(f"  %f{i} = zext {flag} {value} to {word}")
            value = f"%f{i}"
        lines += [f"  %p{i} = getelementptr {word}, ptr %out, i64 {i}",
                  f"  store {word} {value}, ptr %p{i}, align 4"]
    return "\n".join(lines + ["  ret void", "}", ""])


def run(args):
    return subprocess.run([str(a) for a in args], check=True,
                          stdout=subprocess.PIPE, text=True).stdout


def available_versions(stem):
    """Discover version-suffixed tools on PATH without assuming an LLVM release."""
    versions = set()
    for entry in os.environ.get("PATH", "").split(os.pathsep):
        directory = pathlib.Path(entry or ".")
        for candidate in directory.glob(stem + "-*"):
            match = re.fullmatch(re.escape(stem) + r"-(\d+)(?:\.exe)?", candidate.name)
            if match and shutil.which(candidate.name):
                versions.add(int(match.group(1)))
    return sorted(versions, reverse=True)


def tool_path(name):
    found = shutil.which(name)
    if not found:
        raise RuntimeError(f"required tool unavailable: {name}")
    # Preserve the clang++ driver name even when it is a symlink to clang.
    return os.path.abspath(found)


def discover_tools(clang=None, cxx=None, objdump=None):
    if clang is None and cxx is None:
        suffixes = [""] + [f"-{v}" for v in available_versions("clang")]
        for suffix in suffixes:
            if shutil.which("clang" + suffix) and shutil.which("clang++" + suffix):
                clang, cxx = "clang" + suffix, "clang++" + suffix
                break
        else:
            raise RuntimeError("no usable clang/clang++ pair on PATH")
    elif clang is None or cxx is None:
        # An explicitly selected compiler can be paired with the same
        # named driver in its own directory, including a version suffix.
        supplied = pathlib.Path(tool_path(clang or cxx))
        name = supplied.name
        if clang is None:
            clang = str(supplied.with_name(name.replace("clang++", "clang", 1)))
        else:
            cxx = str(supplied.with_name(name.replace("clang", "clang++", 1)))
    if objdump is None:
        choices = ["llvm-objdump"] + [
            f"llvm-objdump-{v}" for v in available_versions("llvm-objdump")]
        # GNU objdump supports the same x86 disassembly/section queries.
        choices.append("objdump")
        objdump = next((name for name in choices if shutil.which(name)), None)
        if objdump is None:
            raise RuntimeError("no llvm-objdump or GNU objdump on PATH")
    return tuple(tool_path(tool) for tool in (clang, cxx, objdump))


def recorded_tools(info):
    """Reuse the actual paths/version strings from the matched measurement."""
    tools = info["tools"]
    for key in ("clang", "cxx", "objdump"):
        if run([tools[key], "--version"]) != info[key]:
            raise RuntimeError(f"{key} changed since codegen")
    return tools["clang"], tools["cxx"], tools["objdump"]


def object_metrics(assembly, sections):
    # llvm-objdump -d --no-show-raw-insn: address, mnemonic, operands.
    insns = re.findall(r"(?m)^[ \t]*[0-9a-fA-F]+:[ \t]+([a-zA-Z][\w.]*)[ \t]*([^\n]*)", assembly)
    if not insns:
        raise RuntimeError("no decoded instructions")
    mnemonics = [name.lower() for name, _ in insns]
    sizes = re.findall(r"(?m)^\s*\d+\s+\.text(?:[.$]\S+)?\s+([0-9a-fA-F]+)\b", sections)
    if not sizes:
        raise RuntimeError("no .text section size")
    return dict(text_bytes=sum(int(size, 16) for size in sizes),
                instructions=len(insns),
                conditional_branches=sum(m.startswith("j") and not m.startswith("jmp") for m in mnemonics),
                jumps=sum(m.startswith("jmp") for m in mnemonics),
                calls=sum(m.startswith("call") for m in mnemonics),
                simd_register_insns=sum(bool(re.search(r"\b[xyz]mm\d+\b", operands))
                                        for _, operands in insns),
                stack_reference_insns=sum(bool(re.search(r"\b[re](?:sp|bp)\b", operands))
                                           for _, operands in insns))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--clang")
    parser.add_argument("--cxx")
    parser.add_argument("--objdump")
    parser.add_argument("--target", default="x86_64-unknown-linux-gnu")
    parser.add_argument("--march", default="x86-64-v3")
    parser.add_argument("--opt", default="3", choices=["0", "1", "2", "3", "s", "z"])
    args = parser.parse_args()
    args.clang, args.cxx, args.objdump = discover_tools(args.clang, args.cxx, args.objdump)
    for tool in (args.clang, args.cxx, args.objdump):
        print(tool, run([tool, "--version"]).splitlines()[0])
    if not args.target.startswith("x86_64"):
        parser.error("metrics currently support x86-64 only")
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    emitter = out / "emit.cpp"
    emitter.write_text(EMITTER, encoding="utf-8")
    rows = []
    commands = []
    cases = [(f"{kind}_{name}", kind, op, False)
             for kind in ("cop1", "scalar", "packed")
             for name, op in (("mul", 2), ("madd", 3), ("msub", 4))]
    cases += [(f"broadcast_{name}", "packed", op, True)
              for name, op in (("mul", 2), ("madd", 3), ("msub", 4))]
    for policy in ("strict", "approximate"):
        directory = out / policy
        directory.mkdir()
        exe = directory / "emit.exe"
        command = [args.cxx, "-std=c++23", "-O2", "-I", str(ROOT / "src/llvm"),
                   str(emitter), "-o", str(exe)]
        if policy == "approximate":
            command.insert(1, "-DEE_APPROXIMATE_FMAC_PRODUCT=1")
        commands.append(command)
        run(command)
        helpers = run([exe])
        for name, kind, op, broadcast in cases:
            ir = directory / (name + ".ll")
            ir.write_text(helpers + "\n" + wrapper(kind, op, broadcast), encoding="utf-8")
            obj = ir.with_suffix(".o")
            command = [args.clang, "--target=" + args.target, "-march=" + args.march,
                       "-O" + args.opt, "-x", "ir", "-c", str(ir), "-o", str(obj)]
            commands.append(command)
            run(command)
            asm = run([args.objdump, "-d", "--no-show-raw-insn", obj])
            sections = run([args.objdump, "--section-headers", obj])
            ir.with_suffix(".asm").write_text(asm, encoding="utf-8")
            ir.with_suffix(".sections.txt").write_text(sections, encoding="utf-8")
            if args.opt != "0" and policy == "approximate" and re.search(
                    r"<(?:ee_cop1_mul_correct|vu_mul_correct4)(?:[.>])", asm):
                raise RuntimeError(f"correction retained in {name}")
            rows.append(dict(policy=policy, case=name, **object_metrics(asm, sections)))
    with (out / "metrics.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    metadata = dict(clang=run([args.clang, "--version"]), cxx=run([args.cxx, "--version"]),
                    objdump=run([args.objdump, "--version"]), target=args.target,
                    march=args.march, opt=args.opt, commands=commands,
                    tools=dict(clang=args.clang, cxx=args.cxx, objdump=args.objdump))
    (out / "toolchain.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    for row in rows:
        print(json.dumps(row, sort_keys=True))
    for strict, approximate in zip(rows[:len(cases)], rows[len(cases):]):
        print(f"{strict['case']}: instructions {strict['instructions']} -> {approximate['instructions']}, "
              f"text bytes {strict['text_bytes']} -> {approximate['text_bytes']}")


if __name__ == "__main__":
    main()
