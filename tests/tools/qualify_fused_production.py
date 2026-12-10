"""Qualify fused MAC on real emitted V7 modules, without selecting a runtime policy."""
import argparse
import ctypes
import json
import pathlib
import re

from compare_fmac_codegen import discover_tools, object_metrics, run
from compare_fused_mac_guard import candidate, combined_candidate, qualify
from compare_native_fma import adapter, admission_probe
from compare_native_add import shape

FMA = re.compile(r"\bv(?:f|fn)m(?:add|sub)\d*(?:ss|ps)\b")
CALL = re.compile(r"@([\w.]+)\(")


def helper_closure(text, roots):
    definitions = {}
    for match in re.finditer(r"(?m)^define internal [^\n]*?@([\w.]+)\([^\n]*\{\n[\s\S]*?^\}", text):
        name = match.group(1)
        if name in definitions:
            raise RuntimeError("duplicate production helper: " + name)
        definitions[name] = match.group(0)
    declarations = {m.group(1): m.group(0) for m in
                    re.finditer(r"(?m)^declare [^\n]*?@([\w.]+)\([^\n]*", text)}
    pending = list(roots)
    selected = {}
    while pending:
        name = pending.pop()
        if name in selected:
            continue
        if name in definitions:
            body = definitions[name]
            selected[name] = body
            pending.extend(n for n in CALL.findall(body) if n != name)
        elif name.startswith("llvm.") and name in declarations:
            selected[name] = declarations[name]
        else:
            raise RuntimeError("unresolved production dependency: " + name)
    return "\n".join(selected.values()) + "\n"


def fused_wrapper(lanes):
    word, _, _ = shape(lanes)
    aggregate = "{ " + word + ", i1 }"
    prior = "native_mac_try" if lanes == 1 else "native_mac_try4"
    fused = "native_fused_mac_try" if lanes == 1 else "native_fused_mac_try4"
    wrapper = "production_fused_or_prior" + str(lanes)
    args = f"{word} %acc, {word} %a, {word} %b, i1 %subtract, i1 %blocked"
    return prior, wrapper, candidate(lanes) + f"""
define internal {aggregate} @{wrapper}({args}) alwaysinline {{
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


def select_capable(text):
    # Test-only target selection. No change to production defaults, cache
    # identity, runtime feature checks or generic emitted IR.
    if "@llvm.fma." in text:
        raise RuntimeError("unexpected existing fused MAC")
    for lanes in (1, 4):
        word, _, _ = shape(lanes)
        prior, wrapper, body = fused_wrapper(lanes)
        old = f"call {{ {word}, i1 }} @{prior}("
        if old not in text:
            raise RuntimeError("production MAC call missing: " + prior)
        text = text.replace(old, f"call {{ {word}, i1 }} @{wrapper}(") + body
    return text


def compile_object(path, clang, objdump, march, opt):
    flags = ["--target=x86_64-unknown-linux-gnu", "-march=" + march,
             "-O" + str(opt), "-ffp-contract=off", "-fPIC"]
    obj = path.with_name(path.stem + "-" + march + "-O" + str(opt) + ".o")
    run([clang, *flags, "-x", "ir", "-c", path, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    obj.with_suffix(".asm").write_text(asm)
    obj.with_suffix(".sections.txt").write_text(sections)
    return asm, object_metrics(asm, sections)


def qualify_helpers(text, directory, clang, lanes, subtract, samples):
    helper = "vu_fmac" if lanes == 1 else "vu_fmac4"
    prior = "native_mac_try" if lanes == 1 else "native_mac_try4"
    fused = "native_fused_mac_try" if lanes == 1 else "native_fused_mac_try4"
    original = helper_closure(text, [helper, prior])
    adapted = adapter(lanes, subtract, False) + adapter(lanes, subtract, False, latched=True)
    reference_admission = admission_probe(lanes, subtract)
    libraries = []
    flags = ["--target=x86_64-unknown-linux-gnu", "-march=x86-64-v3",
             "-O3", "-ffp-contract=off", "-shared", "-fPIC", "-x", "ir"]
    for name, body, admission in (
        ("prior", original, reference_admission),
        ("fused", combined_candidate(original, lanes),
         reference_admission.replace("@" + prior + "(", "@" + fused + "("))):
        ir = directory / (name + ".ll")
        ir.write_text(body + adapted + admission)
        lib = ir.with_suffix(".so")
        run([clang, *flags, ir, "-o", lib])
        libraries.append(ctypes.CDLL(str(lib)))
    return qualify(*libraries, lanes, subtract, samples)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--combined", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=8192)
    args = parser.parse_args()
    clang, _, objdump = discover_tools()
    cpu = pathlib.Path("/proc/cpuinfo").read_text().lower()
    # Never execute candidate FMA code on an unqualified CI host.
    if not all(re.search(r"\b" + feature + r"\b", cpu)
               for feature in ("fma", "avx", "avx2", "bmi1", "bmi2")):
        raise RuntimeError("FMA-capable x86-64-v3 qualification host required")
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for filename in ("combined-ee.ll", "vu1-acc.ll"):
        source = (args.combined / filename).read_text()
        case = out / pathlib.Path(filename).stem
        case.mkdir()
        generic = case / "prior.ll"
        capable = case / "fused.ll"
        generic.write_text(source)
        capable.write_text(select_capable(source))
        for opt in (0, 3):
            for ir, march in ((generic, "x86-64"), (generic, "x86-64-v3"),
                              (capable, "x86-64-v3")):
                asm, metrics = compile_object(ir, clang, objdump, march, opt)
                if ir == generic and FMA.search(asm):
                    raise RuntimeError("unexpected contraction in existing policy")
                if ir == capable and opt == 3 and not FMA.search(asm):
                    raise RuntimeError("native FMA missing from capable object")
                rows.append(dict(module=filename, selection=ir.stem,
                                 march=march, opt=opt, metrics=metrics))
        for lanes in (1, 4):
            for subtract in (False, True):
                label = f"{lanes}-{'sub' if subtract else 'add'}"
                probe = case / label
                probe.mkdir()
                stats = qualify_helpers(source, probe, clang, lanes, subtract, args.samples)
                rows.append(dict(module=filename, lanes=lanes, subtract=subtract, **stats))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    print(json.dumps(rows, sort_keys=True))


if __name__ == "__main__":
    main()
