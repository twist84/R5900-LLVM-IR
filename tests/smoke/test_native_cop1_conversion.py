"""Exact native COP1 conversion regression with independent integer oracles."""
import argparse
import ctypes
import itertools
import json
import pathlib
import random
import sys

import llvmlite.binding as llvm

from ee_diagnostic_stubs import register_ee_diagnostic_stubs
from test_fpu_compare_ir_runtime import ENTRY_PC, aligned_state, compile_jit

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

MASK32 = (1 << 32) - 1


def cvt_w_oracle(word):
    exponent = (word >> 23) & 255
    negative = bool(word >> 31)
    if exponent >= 158:
        return 0x80000000 if negative else 0x7fffffff
    if exponent < 127:
        return 0
    significand = (word & 0x7fffff) | 0x800000
    shift = exponent - 150
    magnitude = significand << shift if shift >= 0 else significand >> -shift
    return (-magnitude if negative else magnitude) & MASK32


def cvt_s_oracle(word):
    signed = ctypes.c_int32(word).value
    if signed == 0:
        return 0
    magnitude = abs(signed)
    exponent = magnitude.bit_length() - 1
    shift = exponent - 23
    significand = magnitude >> shift if shift >= 0 else magnitude << -shift
    return (int(signed < 0) << 31) | ((exponent + 127) << 23) | (significand & 0x7fffff)


def corpus(to_word):
    rng = random.Random(5900)
    if to_word:
        directed = [(s << 31) | (e << 23) | m for s, e, m in itertools.product(
            range(2), range(256), (0, 1, 2, 0x3fffff, 0x400000, 0x7ffffe, 0x7fffff))]
    else:
        boundaries = [0, 0x7fffffff, 0x80000000, 0xffffffff] + [
            sign * (1 << k) for sign in (-1, 1) for k in range(32)]
        directed = [(v + delta) & MASK32 for v in boundaries
                    for delta in range(-260, 261)]
    return list(dict.fromkeys(directed + [rng.getrandbits(32) for _ in range(65536)]))


def qualify(fixture, root, target, mode, opt):
    fn, engine, module, machine = compile_jit(fixture, root, mode, target, opt)
    path = root / (mode + ".ll")
    retained = root / (mode + "-O" + str(opt) + ".ll")
    path.rename(retained)
    ir = retained.read_text()
    to_word = mode.startswith("cvt_w")
    if to_word:
        assert "icmp ult i32" in ir and "1325400064" in ir
        assert "fptosi float" in ir and "select i1" in ir
    else:
        assert "fptosi float" in ir and "to i64" in ir
        assert "ashr i32" in ir and "xor i32" in ir
    oracle = cvt_w_oracle if to_word else cvt_s_oracle
    fd = 1 if mode.endswith("_alias") else 6
    backing, state = aligned_state()
    rng = random.Random(5900)
    for index in range(32):
        state.fpr[index] = rng.getrandbits(64)
    state.fpu_acc = 0xdeadbeef
    state.fpu_acc_overflow = 1
    state.hi, state.lo, state.hi1, state.lo1 = (rng.getrandbits(64) for _ in range(4))
    for index in range(1, 32):
        state.gpr[index][0], state.gpr[index][1] = rng.getrandbits(64), rng.getrandbits(64)
    # Use x86 Linux's FE_INVALID to ensure the out-of-range arm never
    # introduces a host invalid FP conversion. Default host FP masks are
    # unchanged; do not change MXCSR or guest FCSR rounding policy.
    libc = ctypes.CDLL(None)
    clear = libc.feclearexcept
    check = libc.fetestexcept
    clear.argtypes = check.argtypes = [ctypes.c_int]
    clear.restype = check.restype = ctypes.c_int
    count = 0
    for word in corpus(to_word):
        state.pc = ENTRY_PC
        state.exit_reason = 0
        state.fcsr = rng.getrandbits(32)
        state.fpr[1] = (rng.getrandbits(32) << 32) | word
        if fd != 1:
            state.fpr[fd] = rng.getrandbits(64)
        expected = bytearray(bytes(state))
        dest = type(state).fpr.offset + 8 * fd
        expected[dest:dest + 8] = oracle(word).to_bytes(8, "little")
        pc = type(state).pc.offset
        reason = type(state).exit_reason.offset
        expected[pc:pc + 4] = (ENTRY_PC + 4).to_bytes(4, "little")
        expected[reason:reason + 4] = (3).to_bytes(4, "little")
        assert clear(1) == 0
        result = fn(ctypes.byref(state), None)
        invalid = check(1)
        assert result == 3 and bytes(state) == expected and not invalid, (
            mode, opt, hex(word), hex(state.fpr[fd]), hex(oracle(word)), invalid)
        count += 1
    assert count == (69119 if to_word else 89466)
    _ = backing, engine, module, machine
    return retained, count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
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
    total = 0
    for opt in (0, 3):
        for mode in ("cvt_w", "cvt_w_alias", "cvt_s_w", "cvt_s_w_alias"):
            ir, count = qualify(args.fixture.resolve(), root, target, mode, opt)
            total += count
            for arch in ("x86-64", "x86-64-v3"):
                obj = ir.with_name(ir.stem + "-" + arch + ".o")
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-ffp-contract=off", "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "--section-headers", obj])
                obj.with_suffix(".asm").write_text(assembly)
                obj.with_suffix(".sections.txt").write_text(sections)
                rows.append(dict(mode=mode, target=arch, opt=opt, **object_metrics(assembly, sections)))
    assert total == 634340
    result = dict(executions=total, rows=rows, clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
