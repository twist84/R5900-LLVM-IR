"""Exact production QFSRV/C.EQ.S execution and native object metrics."""
import argparse
import ctypes
import json
import pathlib
import random
import subprocess
import sys

import llvmlite.binding as llvm

from ee_diagnostic_stubs import register_ee_diagnostic_stubs
from test_mmi1_ir_runtime import EEState, split_u128, qfsrv
from test_fpu_compare_ir_runtime import aligned_state, compile_jit, FCC0_MASK

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

MODES = {"qfsrv": 6, "qfsrv-rs": 4, "qfsrv-rt": 5, "qfsrv-zero": 0}
MASK128 = (1 << 128) - 1


def test_qfsrv(fixture, root, opt, target):
    rng = random.Random(5900)
    count = 0
    for mode, rd in MODES.items():
        path = root / f"{mode}-O{opt}.ll"
        subprocess.run([fixture, path, str(opt), mode], check=True)
        text = path.read_text()
        if rd != 0 and (text.count("call i128 @llvm.fshr.i128(") != 1 or
                        text.count("declare i128 @llvm.fshr.i128(") != 1):
            raise RuntimeError(f"{mode}: native funnel shift missing")
        module = llvm.parse_assembly(text)
        module.verify()
        machine = target.create_target_machine(opt=opt)
        module.triple = llvm.get_default_triple()
        module.data_layout = str(machine.target_data)
        engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), machine)
        engine.add_module(module)
        engine.finalize_object()
        address = engine.get_function_address("guest_mmi1_test")
        assert address
        function = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(EEState),
                                    ctypes.c_void_p)(address)
        storage = ctypes.create_string_buffer(ctypes.sizeof(EEState) + 15)
        state = ctypes.cast((ctypes.addressof(storage) + 15) & ~15,
                            ctypes.POINTER(EEState)).contents
        pairs = [(0, 0), (MASK128, 0), (0, MASK128), (MASK128, MASK128)]
        pairs += [(rng.getrandbits(128), rng.getrandbits(128)) for _ in range(60)]
        for a, b in pairs:
            for shift in range(128):
                ctypes.memset(ctypes.addressof(state), 0, ctypes.sizeof(state))
                state.gpr[4].lo, state.gpr[4].hi = split_u128(a)
                state.gpr[5].lo, state.gpr[5].hi = split_u128(b)
                # Test the complete modulo-count contract, including
                # noncanonical counts in saved state.
                raw_shift = shift | (rng.getrandbits(25) << 7)
                state.sa = raw_shift
                assert function(ctypes.byref(state), None) == 3
                assert state.pc == 0x00120004 and state.exit_reason == 3
                assert state.sa == raw_shift
                expected = {4: a, 5: b, 6: 0, 0: 0}
                if rd:
                    expected[rd] = qfsrv(a, b, shift)
                for index, value in expected.items():
                    actual = state.gpr[index].lo | (state.gpr[index].hi << 64)
                    assert actual == value, (mode, opt, shift, index, actual, value)
                count += 1
        # Keep all LLVM objects alive for the duration of calls.
        del function, engine, module, machine
    return count


def test_compare(fixture, root, opt, target):
    rng = random.Random(5900)
    function, engine, module, machine = compile_jit(fixture, root, "c_eq", target, opt)
    text = (root / "c_eq.ll").read_text()
    (root / f"c_eq-O{opt}.ll").write_text(text)
    assert "fcmp " not in text
    # The production equality fixture must not generate ordered-key XORs.
    entry = text.split("define i32 @guest_fpu_compare_test(", 1)[-1].split("\n}", 1)[0]
    assert not any(" = xor i32 " in line and line.endswith((", -1", ", -2147483648"))
                   for line in entry.splitlines()), "ordered key retained for equality"
    assert " = or i1 " in entry and ", 2139095040" in entry, "zero-pair predicate missing"
    backing, state = aligned_state()
    words = [0, 1, 0x007fffff, 0x80000000, 0x80000001, 0x807fffff,
             0x00800000, 0x80800000, 0x3f800000, 0xbf800000,
             0x7f800000, 0x7f800001, 0xff800000, 0x7fffffff, 0xffffffff]
    pairs = [(a, b) for a in words for b in words]
    for i in range(65536):
        a = rng.getrandbits(32)
        b = rng.getrandbits(32)
        if i % 4 == 0:
            b = a
        elif i % 4 == 1:
            a &= 0x807fffff
            b &= 0x807fffff
        pairs.append((a, b))
    for a, b in pairs:
        # Each invocation must enter the guest instruction, not dispatch_unknown.
        state.pc = 0x00130000
        state.exit_reason = 0
        state.fpr[1] = a
        state.fpr[2] = b
        initial = rng.getrandbits(32)
        state.fcsr = initial
        canonical = lambda v: v if v & 0x7f800000 else 0
        equal = canonical(a) == canonical(b)
        expected = (initial & ~FCC0_MASK) | (FCC0_MASK if equal else 0)
        assert function(ctypes.byref(state), None) == 3
        assert state.pc == 0x00130004 and state.exit_reason == 3
        assert state.fcsr == expected, (opt, hex(a), hex(b), hex(initial),
                                        hex(state.fcsr), hex(expected))
        assert state.fpr[1] == a and state.fpr[2] == b
    return len(pairs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mmi", type=pathlib.Path, required=True)
    parser.add_argument("--cop1", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    register_ee_diagnostic_stubs()
    target = llvm.Target.from_default_triple()
    counts = []
    for opt in (0, 3):
        counts.append(dict(opt=opt, qfsrv=test_qfsrv(args.mmi.resolve(), root, opt, target),
                           c_eq=test_compare(args.cop1.resolve(), root, opt, target)))
    clang, _, objdump = discover_tools()
    metrics = []
    for name, ir in (("qfsrv", root / "qfsrv-O0.ll"), ("c_eq", root / "c_eq.ll")):
        for arch in ("x86-64", "x86-64-v3"):
            for opt in (0, 3):
                obj = root / f"{name}-{arch}-O{opt}.o"
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-ffp-contract=off", "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "--section-headers", obj])
                obj.with_suffix(".asm").write_text(assembly)
                obj.with_suffix(".sections.txt").write_text(sections)
                metrics.append(dict(operation=name, target=arch, opt=opt,
                                    **object_metrics(assembly, sections)))
    result = dict(execution=counts, production_metrics=metrics,
                  clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
