"""Production VU0 MAX/MINI/CLIP integer-oracle qualification and object metrics."""
import argparse
import ctypes
import json
import pathlib
import random
import subprocess
import sys

import llvmlite.binding as llvm

from test_vu0_transfer_ir_runtime import (
    EEState, VU0State, Runtime, U128, RUNTIME_BACKING_BYTES,
    ENTRY_PC, EE_EXIT_DISPATCH, EE_EXIT_UNSUPPORTED,
    VU0_SYNC_COMPLETE, VU0_SYNC_FAILED, UNEXPECTED_TRACES,
    aligned_instance, make_runtime, register_trace_symbols,
)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run


EDGES = (0, 1, 0x007fffff, 0x80000000, 0x80000001, 0x807fffff,
         0x00800000, 0x80800000, 0x3f800000, 0xbf800000,
         0x7f7fffff, 0xff7fffff, 0x7f800000, 0x7f800001,
         0xff800000, 0xff800001, 0x7fffffff, 0xffffffff)
VF0 = (0, 0, 0, 0x3f800000)


def raw_order(word):
    # Negative encodings are reversed, including exponent-zero payloads.
    return (~word & 0xffffffff) if word & 0x80000000 else word | 0x80000000


def magnitude(word):
    return (word & 0x7fffffff) if word & 0x7f800000 else 0


def pack(words):
    return U128(words[0] | (words[1] << 32), words[2] | (words[3] << 32))


def unpack(value):
    return (value.lo & 0xffffffff, value.lo >> 32,
            value.hi & 0xffffffff, value.hi >> 32)


def macro(op, mask, fs, ft, fd):
    return 0x4a000000 | (mask << 21) | (ft << 16) | (fs << 11) | (fd << 6) | op


def cases():
    # Full-vector, every destination mask, each broadcast, I, aliases,
    # VF0 read/discard, and CLIP with separate/aliased/zero operands.
    for maximum in (True, False):
        op = 0x2b if maximum else 0x2f
        for mask in range(16):
            yield op, mask, 1, 2, 3, maximum, "vector"
        for bc in range(4):
            yield (0x10 if maximum else 0x14) + bc, 15, 1, 2, 1, maximum, bc
        yield 0x1d if maximum else 0x1f, 10, 1, 2, 2, maximum, "i"
        yield op, 15, 0, 2, 3, maximum, "vector"
        yield op, 15, 1, 0, 3, maximum, "vector"
        yield op, 15, 1, 2, 0, maximum, "vector"
        yield op, 5, 1, 1, 1, maximum, "vector"
    for fs, ft in ((1, 2), (1, 1), (0, 2), (1, 0), (0, 0)):
        yield 0x3f, 15, fs, ft, 7, False, "clip"


def exercise(fixture, root, target, opt, case):
    op, mask, fs, ft, fd, maximum, source = case
    word = macro(op, mask, fs, ft, fd)
    mode = f"ir_vcmp_{word:08x}"
    ir = root / f"{mode}-O{opt}.ll"
    subprocess.run([fixture, ir, mode], check=True)
    text = ir.read_text()
    assert "call i32 @ee_vu0_macro_fmac(" not in text
    assert "call i32 @ee_vu0_macro_scalar(" not in text
    if source == "clip":
        assert "call i32 @vu_clip6_simd(" in text
        assert "call i32 @ee_vu0_ir_misc(" in text
    else:
        assert "call <4 x i32> @vu_extreme4(" in text
        assert "call i32 @ee_vu0_ir_fmac_s" in text
    module = llvm.parse_assembly(text)
    module.verify()
    machine = target.create_target_machine(opt=opt)
    module.triple = llvm.get_default_triple()
    module.data_layout = str(machine.target_data)
    engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), machine)
    engine.add_module(module)
    engine.finalize_object()
    addr = engine.get_function_address("guest_vu0_transfer_test")
    assert addr
    function = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(EEState),
                                ctypes.c_void_p)(addr)
    rng = random.Random(5900)
    count = 0
    for trial in range(len(EDGES) ** 2 + 257):
        _, cpu = aligned_instance(EEState)
        _, vu = aligned_instance(VU0State)
        cpu.pc = ENTRY_PC
        def value():
            return rng.choice(EDGES) if rng.randrange(3) else rng.getrandbits(32)
        for i in range(4):
            # Directed cross-sign/denormal/exponent-255 coverage, then random.
            words = tuple(EDGES[(trial + i * 5 + j) % len(EDGES)]
                          if trial < len(EDGES) ** 2 else value() for j in range(4))
            if trial < len(EDGES) ** 2:
                words = tuple(EDGES[(trial // len(EDGES) + j) % len(EDGES)]
                              if i == 1 else
                              EDGES[(trial % len(EDGES) + j) % len(EDGES)]
                              if i == 2 else x for j, x in enumerate(words))
            cpu.vu0[i] = pack(words)
        vu.vi[21] = value()
        vu.mac_flags = rng.getrandbits(16)
        vu.status_flags = rng.getrandbits(12)
        vu.clip_flags = rng.getrandbits(32)
        vu.vi[16], vu.vi[17], vu.vi[18] = (vu.status_flags, vu.mac_flags, vu.clip_flags)
        vu.acc = pack(tuple(value() for _ in range(4)))
        vu.acc_overflow_mask = rng.randrange(16)
        # Use both success and failure, with the same input oracle.
        failure = trial == len(EDGES) ** 2 + 256
        runtime, sync_ref, control_ref, sync, control = make_runtime(
            vu, sync_result=VU0_SYNC_FAILED if failure else VU0_SYNC_COMPLETE)
        backing = ctypes.create_string_buffer(RUNTIME_BACKING_BYTES)
        ctypes.memmove(ctypes.addressof(backing), ctypes.addressof(runtime),
                       ctypes.sizeof(Runtime))
        expected_vf = [unpack(v) for v in cpu.vu0]
        expected_vu = bytearray(bytes(vu))
        lhs = VF0 if fs == 0 else expected_vf[fs]
        rhs = VF0 if ft == 0 else expected_vf[ft]
        if not failure:
            if source == "clip":
                flags = 0
                for j in range(3):
                    if magnitude(lhs[j]) > magnitude(rhs[3]):
                        flags |= 1 << (2 * j + int(bool(lhs[j] & 0x80000000)))
                clip = ((vu.clip_flags << 6) & 0xffffff) | flags
                expected_vu[VU0State.clip_flags.offset:VU0State.clip_flags.offset+4] = clip.to_bytes(4, "little")
                vi18 = VU0State.vi.offset + 18 * 4
                expected_vu[vi18:vi18+4] = clip.to_bytes(4, "little")
            elif fd:
                if source == "i":
                    rhs = (vu.vi[21],) * 4
                elif isinstance(source, int):
                    rhs = (rhs[source],) * 4
                select = max if maximum else min
                expected_vf[fd] = tuple(
                    select(lhs[j], rhs[j], key=raw_order) if mask & (8 >> j)
                    else expected_vf[fd][j] for j in range(4))
        UNEXPECTED_TRACES.clear()
        result = function(ctypes.byref(cpu), ctypes.cast(backing, ctypes.c_void_p))
        expected_exit = EE_EXIT_UNSUPPORTED if failure else EE_EXIT_DISPATCH
        label = (mode, opt, trial)
        assert result == cpu.exit_reason == expected_exit, label
        assert cpu.pc == ENTRY_PC + (0 if failure else 4), label
        assert [unpack(v) for v in cpu.vu0] == expected_vf, label
        assert bytes(vu) == expected_vu, label
        assert sync["calls"] == [(1, ENTRY_PC)] and not control["calls"], label
        assert not UNEXPECTED_TRACES, label
        count += 1
    return count, ir


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    register_trace_symbols()
    target = llvm.Target.from_default_triple()
    clang, _, objdump = discover_tools()
    rows, counts = [], []
    for opt in (0, 3):
        count = 0
        for case in cases():
            n, ir = exercise(args.fixture.resolve(), root, target, opt, case)
            count += n
            op, mask, fs, ft, fd, _, source = case
            if (mask, fs, ft) != (15, 1, 2) or not (
                    source == "clip" or (source == "vector" and fd == 3)):
                continue
            for arch in ("x86-64", "x86-64-v3"):
                obj = ir.with_name(ir.stem + "-" + arch + ".o")
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-ffp-contract=off", "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "--section-headers", obj])
                obj.with_suffix(".asm").write_text(assembly)
                rows.append(dict(op=hex(op), opt=opt, target=arch,
                                 **object_metrics(assembly, sections)))
        counts.append(dict(opt=opt, executions=count))
    result = dict(execution=counts, production_metrics=rows,
                  clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
