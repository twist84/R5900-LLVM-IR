"""Qualify the actual emitted V9 EFU dispatch and refusal callback."""
import argparse
import ctypes
import json
import pathlib

from compare_fmac_codegen import discover_tools, object_metrics, run
from compare_native_efu import OPS as SIMPLE, qualify as qualify_simple, samples as simple_samples, admitted as simple_admitted
from compare_efu_poly import OPS as POLY, qualify as qualify_poly, samples as poly_samples, admitted as poly_admitted
from qualify_fused_production import helper_closure

WORD = ctypes.c_uint32
WORDS = WORD * 4
CALLBACK = ctypes.CFUNCTYPE(ctypes.c_uint64, *([WORD] * 6))
SENTINEL = (17 << 32) | 0x12345678

WRAPPER = """
define i64 @probe(ptr %cb, i32 %index, i32 %component, ptr %vf) {
  %v = load <4 x i32>, ptr %vf, align 4
  %x = extractelement <4 x i32> %v, i32 0
  %y = extractelement <4 x i32> %v, i32 1
  %z = extractelement <4 x i32> %v, i32 2
  %w = extractelement <4 x i32> %v, i32 3
  %r = call i64 @efu_selected(ptr %cb, i32 %index, i32 %component,
                             i32 %x, i32 %y, i32 %z, i32 %w)
  ret i64 %r
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--probe", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=4096)
    args = parser.parse_args()
    clang, _, objdump = discover_tools()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    ir = out / "vu1-p.ll"
    state = run([args.fixture.resolve(), ir, "p"])
    (out / "vu1-p-state.txt").write_text(state)
    source = ir.read_text()
    if "call i64 @efu_selected(ptr %efu," not in source:
        raise RuntimeError("production EFU dispatch missing")
    if source.count("define internal i64 @efu_selected(") != 1:
        raise RuntimeError("EFU dispatch definition count differs")
    helpers = out / "efu-helpers.ll"
    # The only indirect callee is the original callback pointer.
    helpers.write_text(helper_closure(source, ["efu_selected"]) + WRAPPER)
    rows = []
    for opt in (0, 3):
        flags = ["--target=x86_64-unknown-linux-gnu", "-march=x86-64",
                 "-O" + str(opt), "-ffp-contract=off", "-fPIC"]
        obj = out / f"vu1-p-O{opt}.o"
        run([clang, *flags, "-x", "ir", "-c", ir, "-o", obj])
        asm = run([objdump, "-d", "--no-show-raw-insn", obj])
        sections = run([objdump, "--section-headers", obj])
        obj.with_suffix(".asm").write_text(asm)
        obj.with_suffix(".sections.txt").write_text(sections)
        library = out / f"efu-helpers-O{opt}.so"
        run([clang, *flags, "-shared", "-x", "ir", helpers, "-o", library])
        dll = ctypes.CDLL(str(library))
        fn = dll.probe
        fn.argtypes = [CALLBACK, WORD, WORD, ctypes.POINTER(WORD)]
        fn.restype = ctypes.c_uint64
        calls = []

        @CALLBACK
        def zero_callback(*values):
            calls.append(values)
            return 0

        @CALLBACK
        def sentinel_callback(*values):
            calls.append(values)
            return SENTINEL

        for op in [*SIMPLE, *POLY]:
            name, index, latency = op[:3]
            simple = len(op) == 4
            corpus = simple_samples if simple else poly_samples
            compare = qualify_simple if simple else qualify_poly

            def candidate(words, component):
                return fn(zero_callback, index, component, words)

            stats = compare(args.probe.resolve(), op, candidate, args.samples)
            calls.clear()
            fallback_checks = 0
            for component, words in corpus(128):
                take = (simple_admitted(op[3], component, words) if simple
                        else poly_admitted(name, component, words))
                calls.clear()
                result = fn(sentinel_callback, index, component, WORDS(*words))
                if take:
                    if calls or result >> 32 != latency:
                        raise RuntimeError(f"{name}: native callback or latency differs")
                else:
                    if calls != [(index, component, *words)] or result != SENTINEL:
                        raise RuntimeError(f"{name}: refusal callback ABI differs")
                    fallback_checks += 1
            if not fallback_checks:
                raise RuntimeError(f"{name}: no fallback coverage")
            rows.append(dict(operation=name, opt=opt, callback_checks=fallback_checks,
                             **stats))
        rows.append(dict(module="vu1-p", opt=opt, metrics=object_metrics(asm, sections)))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    print(json.dumps(rows, sort_keys=True))


if __name__ == "__main__":
    main()
