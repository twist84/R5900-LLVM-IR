"""Exact production scalar/packed division execution and object metrics."""
import argparse
import ctypes
import itertools
import json
import pathlib
import random
import subprocess
import sys

import llvmlite.binding as llvm

from ee_diagnostic_stubs import register_ee_diagnostic_stubs
from test_div1_ir_runtime import EEState, U128, make_aligned_state
from test_mmi_word_ir_runtime import test_case as packed_case
from test_mmi_divbw_ir_runtime import run_case as divbw_case

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

MASK32 = (1 << 32) - 1
MASK64 = (1 << 64) - 1
EDGES = (0, 1, 2, 3, 0x7fffffff, 0x80000000, 0x80000001,
         0xffffffff, 0xfffffffe, 0x7fff, 0x8000, 0xffff)
MODES = (("div", 9), ("divu", 12), ("div1", 0), ("divu1", 3),
         ("pdivw", None), ("pdivuw", None), ("pdivbw", None))


def signed32(value):
    return ctypes.c_int32(value & MASK32).value


def divrem(a, b, unsigned):
    if not unsigned:
        a, b = signed32(a), signed32(b)
    if b == 0:
        return (1 if not unsigned and a < 0 else -1), a
    q = abs(a) // abs(b)
    if (a < 0) != (b < 0):
        q = -q
    return q, a - q * b


def sign_extend(word):
    return signed32(word) & MASK64


def scalar_case(fn, mode, a, b, rng):
    backing, cpu = make_aligned_state()
    # Match the entry contract and preserve arbitrary unused source halves.
    cpu.pc = 0x00110000
    cpu.gpr[4] = U128((rng.getrandbits(32) << 32) | a, rng.getrandbits(64))
    cpu.gpr[5] = U128((rng.getrandbits(32) << 32) | b, rng.getrandbits(64))
    cpu.gpr[6].hi = rng.getrandbits(64)
    cpu.gpr[7].hi = rng.getrandbits(64)
    cpu.hi, cpu.lo, cpu.hi1, cpu.lo1 = (rng.getrandbits(64) for _ in range(4))
    before = (cpu.hi, cpu.lo, cpu.hi1, cpu.lo1)
    gprs = bytes(cpu.gpr)
    q, r = divrem(a, b, "u" in mode)
    q, r = sign_extend(q), sign_extend(r)
    want = (before[0], before[1], r, q) if mode.endswith("1") else (r, q, before[2], before[3])
    expected_gprs = bytearray(gprs)
    expected_gprs[6 * 16:6 * 16 + 8] = r.to_bytes(8, "little")
    expected_gprs[7 * 16:7 * 16 + 8] = q.to_bytes(8, "little")
    assert fn(ctypes.byref(cpu), None) == 3
    assert cpu.pc == 0x0011000c and cpu.exit_reason == 3
    assert (cpu.hi, cpu.lo, cpu.hi1, cpu.lo1) == want, (mode, a, b)
    assert bytes(cpu.gpr) == expected_gprs, (mode, a, b, "GPR")
    _ = backing


def exercise(scalar, packed, root, mode, case, opt, target):
    path = root / f"{mode}-O{opt}.ll"
    cmd = [scalar, path, str(opt), str(case)] if case is not None else [
        packed, path, mode, str(opt)]
    subprocess.run(cmd, check=True)
    text = path.read_text()
    assert not any(op + " i64 " in text for op in ("sdiv", "srem", "udiv", "urem"))
    if mode == "pdivbw":
        assert "sdiv <4 x i32> " in text and "srem <4 x i32> " in text
        assert "pdivbw_zero_" in text and "pdivbw_neg_" in text
    else:
        assert ("udiv i32 " if "u" in mode else "sdiv i32 ") in text
    module = llvm.parse_assembly(text)
    module.verify()
    machine = target.create_target_machine(opt=opt)
    module.triple = llvm.get_default_triple()
    module.data_layout = str(machine.target_data)
    engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), machine)
    engine.add_module(module)
    engine.finalize_object()
    entry = "guest_div1_test" if case is not None else "guest_mmi_word_test"
    address = engine.get_function_address(entry)
    assert address
    # Both fixtures use the identical CPU ABI, but packed_case has its own
    # ctypes class: accept void pointers for either fixture's state view.
    fn = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p)(address)
    rng = random.Random(5900)
    if mode == "pdivbw":
        # Every signed halfword divisor, including 0/-1, with mixed-sign
        # numerators and arbitrary ignored upper bits in the divisor GPR.
        for d in range(1 << 16):
            words = (0x80000000, 0x7fffffff, rng.getrandbits(32), rng.getrandbits(32))
            lhs = sum(word << (32 * lane) for lane, word in enumerate(words))
            rhs = d | (rng.getrandbits(112) << 16)
            divbw_case(fn, mode, (*(rng.getrandbits(64) for _ in range(4)), lhs, rhs))
        return 1 << 16, path
    pairs = list(itertools.product(EDGES, repeat=2))
    pairs += [(rng.getrandbits(32), rng.choice(EDGES) if i % 2 else rng.getrandbits(32))
              for i in range(2048)]
    for i, (a, b) in enumerate(pairs):
        if case is not None:
            scalar_case(fn, mode, a, b, rng)
        else:
            # Distinct even word in each bank; irrelevant odd words vary.
            c, d = pairs[(i * 17 + 13) % len(pairs)]
            lhs = a | (rng.getrandbits(32) << 32) | (c << 64) | (rng.getrandbits(32) << 96)
            rhs = b | (rng.getrandbits(32) << 32) | (d << 64) | (rng.getrandbits(32) << 96)
            packed_case(fn, mode, (*(rng.getrandbits(64) for _ in range(4)), lhs, rhs))
    return len(pairs), path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scalar", type=pathlib.Path, required=True)
    parser.add_argument("--packed", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    register_ee_diagnostic_stubs()
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    target = llvm.Target.from_default_triple()
    clang, _, objdump = discover_tools()
    rows = []
    for opt in (0, 3):
        for mode, case in MODES:
            count, ir = exercise(args.scalar.resolve(), args.packed.resolve(),
                                 root, mode, case, opt, target)
            for arch in ("x86-64", "x86-64-v3"):
                obj = ir.with_name(ir.stem + "-" + arch + ".o")
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-ffp-contract=off", "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "--section-headers", obj])
                obj.with_suffix(".asm").write_text(assembly)
                obj.with_suffix(".sections.txt").write_text(sections)
                rows.append(dict(mode=mode, target=arch, opt=opt,
                                 executions=count, **object_metrics(assembly, sections)))
    result = dict(rows=rows, clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
