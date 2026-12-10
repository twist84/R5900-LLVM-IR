"""Compare emitted packed MAC zero masks against the preceding exact sanitizer."""
import argparse
import ctypes
import hashlib
import itertools
import json
import pathlib
import re

from compare_fmac_codegen import discover_tools, run
from qualify_mac_admission_baseline import wrappers, corpus, qualify
from qualify_mac_mixed import helper_closure, once


def previous_sanitizer(source):
    # Only the three packed input sanitizers are restored. No reference
    # compiler, policy, fallback, guard or scalar helper is substituted.
    sign = "<i32 -2147483648, i32 -2147483648, i32 -2147483648, i32 -2147483648>"
    ones = "<i32 -1, i32 -1, i32 -1, i32 -1>"
    for name in ("acc", "a", "b"):
        source = once(source,
            f"  %{name}mask = select <4 x i1> %{name}zero, <4 x i32> {sign}, <4 x i32> {ones}\n"
            f"  %{name}bits = and <4 x i32> %{name}, %{name}mask",
            f"  %{name}sign = and <4 x i32> %{name}, {sign}\n"
            f"  %{name}bits = select <4 x i1> %{name}zero, <4 x i32> %{name}sign, <4 x i32> %{name}")
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    raw = args.module.read_bytes()
    candidate = helper_closure(raw.decode())
    baseline = previous_sanitizer(candidate)
    report = dict(module_sha256=hashlib.sha256(raw).hexdigest(),
                  clang=run([clang, "--version"]), rows=[], matched_groups=0,
                  matched_scalar=0)
    u32 = ctypes.c_uint32
    word, output = u32 * 4, u32 * 16
    for subtract, arch, opt in itertools.product(
            (False, True), ("x86-64", "x86-64-v3"), (0, 3)):
        libs = {}
        for label, helper in (("baseline", baseline), ("candidate", candidate)):
            stem = out / f"{'msub' if subtract else 'madd'}-{arch}-O{opt}-{label}"
            ir, obj, so = (stem.with_suffix(ext) for ext in (".ll", ".o", ".so"))
            ir.write_text(helper + wrappers(subtract), encoding="utf-8")
            run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                 "-O" + str(opt), "-ffp-contract=off", "-fPIC", "-x", "ir",
                 "-c", ir, "-o", obj])
            run([clang, "-shared", obj, "-o", so])
            assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
            obj.with_suffix(".asm").write_text(assembly)
            if re.search(r"\bv(?:f|fn)m(?:add|sub)", assembly):
                raise RuntimeError("unexpected MAC contraction")
            libs[label] = ctypes.CDLL(str(so))
            histogram = qualify(libs[label], subtract)
            symbols = run(["nm", "-S", obj])
            # Restrict disassembly to the exported complete MAC wrapper.
            body = run(["objdump", "-d", "--no-show-raw-insn",
                        "--disassemble=baseline", obj])
            size = re.search(r"(?m)^\w+ (\w+) T baseline$", symbols)
            if size is None:
                raise RuntimeError("missing MAC wrapper symbol")
            report["rows"].append(dict(subtract=subtract, arch=arch, opt=opt,
                variant=label, masks=histogram, comparisons=sum(histogram),
                ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(),
                instructions=len(re.findall(r"(?m)^\s*[0-9a-f]+:\s+\S", body)),
                bytes=int(size.group(1), 16)))
        old, new = libs["baseline"], libs["candidate"]
        for lanes in corpus(subtract):
            operands = [word(*(v[f] for v in lanes)) for f in range(3)]
            latch = sum(v[3] << lane for lane, v in enumerate(lanes))
            a, b = output(), output()
            old.baseline(a, *operands, latch)
            new.baseline(b, *operands, latch)
            if list(a) != list(b) or old.packed_admission(*operands, latch) != new.packed_admission(*operands, latch):
                raise RuntimeError("packed MAC result or admission differs")
            report["matched_groups"] += 1
            for lane in lanes:
                if old.scalar_probe(*lane) != new.scalar_probe(*lane):
                    raise RuntimeError("scalar control differs")
                report["matched_scalar"] += 1
    if len(report["rows"]) != 16 or report["matched_groups"] != 6528 or report["matched_scalar"] != 26112:
        raise RuntimeError("incomplete MAC mask qualification")
    report["status"] = "passed"
    (out / "results.json").write_text(json.dumps(report, indent=2))
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
