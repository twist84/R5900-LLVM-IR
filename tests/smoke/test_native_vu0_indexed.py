"""Production indexed VU0 memory differential against original C++ helper."""
import argparse
import ctypes
import itertools
import json
import pathlib
import random
import subprocess
import sys

import llvmlite.binding as llvm

from test_vu0_transfer_ir_runtime import (
    EEState, VU0State, Runtime, SYNC_CALLBACK, ENTRY_PC, RUNTIME_BACKING_BYTES,
    aligned_instance, register_runtime_symbols, UNEXPECTED_TRACES,
)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

BASE_VECTOR = ((0, 0), (0, 31), (1, 3), (15, 0), (15, 31))
EDGES = (0, 1, 0xff, 0x100, 0xffff, 0xfffe, 0x8000, 0x7fff)


def execute(fn, word, op, mask, base, vector, trial, scenario, guest):
    rng = random.Random(5900 + trial)
    cb, cpu = aligned_instance(EEState)
    vb, vu = aligned_instance(VU0State)
    ab, alt = aligned_instance(VU0State)
    rb = ctypes.create_string_buffer(RUNTIME_BACKING_BYTES)
    rt = Runtime.from_buffer(rb)
    cpu.pc = ENTRY_PC
    for i in range(1, 32):
        cpu.gpr[i].lo, cpu.gpr[i].hi = rng.getrandbits(64), rng.getrandbits(64)
    for i in range(32):
        cpu.vu0[i].lo, cpu.vu0[i].hi = rng.getrandbits(64), rng.getrandbits(64)
    for state in (vu, alt):
        for i in range(32):
            state.vi[i] = rng.getrandbits(32)
        state.vi[base] = (rng.getrandbits(16) << 16) | EDGES[trial]
        state.data_memory[:] = rng.randbytes(4096)
        state.micro_memory[:] = rng.randbytes(4096)
        state.mac_flags, state.clip_flags, state.status_flags = (
            rng.getrandbits(32) for _ in range(3))
        state.cycle, state.ee_cycle = rng.getrandbits(64), rng.getrandbits(64)
    rt.vu0_state = ctypes.addressof(vu)
    calls = []

    @SYNC_CALLBACK
    def sync(user, cpu_ptr, state_ptr, mode, pc):
        calls.append((mode, pc, ctypes.addressof(state_ptr.contents) == ctypes.addressof(vu)))
        if scenario in ("mutate", "replace", "fail_mutate", "remove"):
            cpu_ptr.contents.vu0[vector].lo = 0x123456789abcdef0
            state_ptr.contents.vi[base] = 0x9876ffff
            state_ptr.contents.data_memory[4080:4096] = bytes(range(16))
        if scenario == "replace":
            rt.vu0_state = ctypes.addressof(alt)
        elif scenario == "remove":
            rt.vu0_state = None
        return {"fail": 3, "fail_mutate": 3, "bad_result": 99}.get(scenario, 0)

    rt.vu0_sync = ctypes.cast(sync, ctypes.c_void_p).value
    ptr = ctypes.addressof(rb)
    if scenario == "no_rt":
        ptr = None
    elif scenario == "no_state":
        rt.vu0_state = None
    elif scenario == "no_sync":
        rt.vu0_sync = None

    UNEXPECTED_TRACES.clear()
    if guest:
        result = fn(ctypes.byref(cpu), ptr)
        assert not UNEXPECTED_TRACES
    else:
        status = fn(ctypes.byref(cpu), ptr, word, ENTRY_PC)
        result = 3 if status == 0 else 4
        cpu.pc = ENTRY_PC + (4 if status == 0 else 0)
        cpu.exit_reason = result
    state_id = 0 if not rt.vu0_state else (2 if rt.vu0_state == ctypes.addressof(alt) else 1)
    _ = cb, vb, ab, rb, sync
    return result, bytes(cpu), bytes(vu), bytes(alt), calls, state_id


def qualify(fixture, root, target, reference, op, mask, base, vector, opt):
    fs, ft = (base, vector) if op % 2 == 0 else (vector, base)
    word = (0x4a000000 | (mask << 21) | (ft << 16) | (fs << 11) |
            ((op >> 2) << 6) | (0x3c | (op & 3)))
    mode = f"ir_vcmp_{word:08x}"
    ir = root / f"{mode}-O{opt}.ll"
    subprocess.run([fixture, ir, mode], check=True)
    source = ir.read_text()
    assert "vu0_indexed_sync_" in source and "vu0_indexed_commit_" in source
    assert "call i32 @ee_vu0_macro_indexed_memory(" not in source
    module = llvm.parse_assembly(source)
    module.verify()
    machine = target.create_target_machine(opt=opt)
    module.triple = llvm.get_default_triple()
    module.data_layout = str(machine.target_data)
    if opt == 3:
        pto = llvm.PipelineTuningOptions(speed_level=3)
        pb = llvm.create_pass_builder(machine, pto)
        pm = pb.getModulePassManager()
        pm.run(module, pb)
        module.verify()
    engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), machine)
    engine.add_module(module)
    engine.finalize_object()
    address = engine.get_function_address("guest_vu0_transfer_test")
    assert address
    fn = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(EEState), ctypes.c_void_p)(address)
    scenarios = ["normal", "mutate", "replace", "fail", "fail_mutate",
                 "bad_result", "no_rt", "no_state", "no_sync"]
    # Nonempty memory operations in the reference require a live post-sync
    # state. Empty masks have defined behavior even if the callback removes it.
    if mask == 0:
        scenarios.append("remove")
    count = 0
    for trial, scenario in itertools.product(range(len(EDGES)), scenarios):
        args = (word, op, mask, base, vector, trial, scenario)
        want = execute(reference, *args, False)
        got = execute(fn, *args, True)
        assert got == want, (hex(word), opt, trial, scenario, got[0], want[0],
                             got[4], want[4], "CPU/VU/memory/observations")
        count += 1
    return ir, count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=pathlib.Path, required=True)
    parser.add_argument("--library", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    target = llvm.Target.from_default_triple()
    library = register_runtime_symbols(args.library.resolve())
    reference = library.ee_vu0_macro_indexed_memory
    reference.argtypes = [ctypes.POINTER(EEState), ctypes.c_void_p,
                          ctypes.c_uint32, ctypes.c_uint32]
    reference.restype = ctypes.c_uint32
    clang, _, objdump = discover_tools()
    rows = []
    total = 0
    for opt, op, mask, (base, vector) in itertools.product(
            (0, 3), range(0x34, 0x38), range(16), BASE_VECTOR):
        ir, count = qualify(args.fixture.resolve(), root, target, reference,
                            op, mask, base, vector, opt)
        total += count
        if (base, vector) == (1, 3) and mask in (0, 1, 3, 5, 7, 15):
            for arch in ("x86-64", "x86-64-v3"):
                obj = ir.with_name(ir.stem + "-" + arch + ".o")
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "--section-headers", obj])
                obj.with_suffix(".asm").write_text(assembly)
                obj.with_suffix(".sections.txt").write_text(sections)
                rows.append(dict(op=op, mask=mask, opt=opt, target=arch,
                                 **object_metrics(assembly, sections)))
    assert total == 46400, total
    (root / "results.json").write_text(json.dumps(
        dict(executions=total, modules=640, metrics=rows, clang=run([clang, "--version"])), indent=2))
    print(json.dumps(dict(executions=total, modules=640)))


if __name__ == "__main__":
    main()
