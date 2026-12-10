"""Compare actual baseline/candidate PMFHL production native objects (Linux x86-64)."""
import argparse
import hashlib
import itertools
import json
import pathlib
import re

from compare_fmac_codegen import discover_tools, object_metrics, run


def guest_metrics(assembly, symbols):
    name = "guest_mmi_hilo_test"
    body = re.search(
        rf"(?ms)^\s*[0-9a-fA-F]+ <{name}>:\s*\n(.*?)(?=^\s*[0-9a-fA-F]+ <[^>]+>:\s*\n|\Z)",
        assembly,
    )
    size = re.search(rf"(?m)^.*\b([0-9a-fA-F]+)\s+{name}\s*$", symbols)
    if body is None or size is None:
        raise RuntimeError("guest symbol/disassembly missing")
    return object_metrics(body.group(1), " 0 .text " + size.group(1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", required=True, type=pathlib.Path)
    parser.add_argument("--candidate", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    report = dict(clang=run([clang, "--version"]),
                  objdump=run([objdump, "--version"]), rows=[])
    for label, fixture in (("baseline", args.baseline), ("candidate", args.candidate)):
        for mode, opt in itertools.product(("pmfhl_lw", "pmfhl_uw", "pmfhl_slw", "pmfhl_lh", "pmfhl_sh"), (0, 3)):
            stem = out / f"{label}-{mode}-O{opt}"
            ir = stem.with_suffix(".ll")
            run([fixture.resolve(), ir, mode, str(opt)])
            raw = ir.read_bytes()
            if label == "candidate" and opt == 0:
                guest = raw.decode().split("@guest_mmi_hilo_test(", 1)[1].split("\n}", 1)[0]
                if mode in ("pmfhl_lw", "pmfhl_uw"):
                    mask = ("<i32 0, i32 2, i32 4, i32 6>" if mode == "pmfhl_lw"
                            else "<i32 1, i32 3, i32 5, i32 7>")
                    if not any("shufflevector <4 x i32>" in line and line.endswith(mask)
                               for line in guest.splitlines()):
                        raise RuntimeError("candidate packed word selection missing")
                elif mode in ("pmfhl_lh", "pmfhl_sh"):
                    if guest.count("trunc <4 x i32>") != 2 or "to <4 x i16>" not in guest:
                        raise RuntimeError("candidate packed narrowing missing")
                    if mode == "pmfhl_sh" and ("icmp sgt <4 x i32>" not in guest or
                                               "icmp slt <4 x i32>" not in guest):
                        raise RuntimeError("candidate packed signed clamp missing")
            for arch in ("x86-64", "x86-64-v3"):
                obj = stem.with_suffix(f".{arch}.o")
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "-h", obj])
                symbols = run([objdump, "-t", obj])
                obj.with_suffix(".asm").write_text(assembly)
                obj.with_suffix(".sections.txt").write_text(sections)
                obj.with_suffix(".symbols.txt").write_text(symbols)
                report["rows"].append(dict(variant=label, mode=mode, opt=opt, arch=arch,
                    ir_sha256=hashlib.sha256(raw).hexdigest(),
                    whole_object=object_metrics(assembly, sections),
                    guest=guest_metrics(assembly, symbols)))
    if len(report["rows"]) != 40:
        raise RuntimeError("incomplete matched codegen")
    report["status"] = "measured"
    (out / "results.json").write_text(json.dumps(report, indent=2))
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
