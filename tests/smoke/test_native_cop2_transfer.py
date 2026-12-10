"""Compare specialized COP2 transfers with the unchanged native runtime ABI."""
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
    EEState, VU0State, Runtime, SYNC_CALLBACK, CONTROL_CALLBACK,
    ENTRY_PC, RUNTIME_BACKING_BYTES, aligned_instance, register_runtime_symbols,
    UNEXPECTED_TRACES,
)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

OPS = {1: "qmfc2", 2: "cfc2", 5: "qmtc2", 6: "ctc2"}


def configurations():
    for rs in OPS:
        indices = (0, 1, 6, 31) if rs in (1, 5) else range(32)
        for index, interlock in itertools.product(indices, (0, 1)):
            yield rs, index, 8, interlock
        for index, gpr, interlock in itertools.product((0, 6, 31), (0, 31), (0, 1)):
            yield rs, index, gpr, interlock


def native_path(rs, index):
    return rs != 6 or index not in (16, 28, 31)


def invoke(fn, rs, index, gpr, interlock, scenario, seed, guest):
    rng = random.Random(seed)
    cpu_back, cpu = aligned_instance(EEState)
    vu_back, vu = aligned_instance(VU0State)
    alt_back, alt = aligned_instance(VU0State)
    runtime_back = ctypes.create_string_buffer(RUNTIME_BACKING_BYTES)
    runtime = Runtime.from_buffer(runtime_back)
    cpu.pc = ENTRY_PC
    for i in range(1, 32):
        cpu.gpr[i].lo, cpu.gpr[i].hi = rng.getrandbits(64), rng.getrandbits(64)
    for i in range(32):
        cpu.vu0[i].lo, cpu.vu0[i].hi = rng.getrandbits(64), rng.getrandbits(64)
    for state in (vu, alt):
        for i in range(32):
            state.vi[i] = rng.getrandbits(32)
        for name in ("mac_flags", "clip_flags", "status_flags", "vpu_status", "fbrst", "cmsar1", "tpc"):
            setattr(state, name, rng.getrandbits(32))
    cpu.fcsr, cpu.fpu_acc = rng.getrandbits(32), rng.getrandbits(32)
    cpu.hi, cpu.lo, cpu.hi1, cpu.lo1 = (rng.getrandbits(64) for _ in range(4))
    calls = []
    mode = (1 if rs in (1, 2) else 2) if interlock else 0
    runtime.vu0_state = ctypes.addressof(vu)
    mutation = [rng.getrandbits(64) for _ in range(4)]

    @SYNC_CALLBACK
    def sync(user, cpu_ptr, state_ptr, callback_mode, pc):
        calls.append(("sync", callback_mode, pc,
                      ctypes.addressof(state_ptr.contents) == ctypes.addressof(vu)))
        if scenario in ("mutate", "replace", "remove", "fail_mutate"):
            if gpr:
                cpu_ptr.contents.gpr[gpr].lo = mutation[0]
                cpu_ptr.contents.gpr[gpr].hi = mutation[1]
            if index:
                cpu_ptr.contents.vu0[index].lo = mutation[2]
                cpu_ptr.contents.vu0[index].hi = mutation[3]
                state_ptr.contents.vi[index] = mutation[2] & 0xffffffff
        if scenario == "replace":
            runtime.vu0_state = ctypes.addressof(alt)
        elif scenario == "remove":
            runtime.vu0_state = None
        return {"fail": 3, "fail_mutate": 3, "bad_result": 99}.get(scenario, 0)

    @CONTROL_CALLBACK
    def control(user, cpu_ptr, state_ptr, reg, value, pc):
        calls.append(("control", reg, value, pc,
                      ctypes.addressof(state_ptr.contents) == ctypes.addressof(alt)))
        return 3 if scenario == "control_fail" else 0

    runtime.vu0_sync = ctypes.cast(sync, ctypes.c_void_p).value
    runtime.vu0_control = ctypes.cast(control, ctypes.c_void_p).value
    rt = ctypes.addressof(runtime_back)
    if scenario == "no_rt":
        rt = None
    elif scenario == "no_state":
        runtime.vu0_state = None
    elif scenario == "no_sync":
        runtime.vu0_sync = None
    elif scenario == "no_control":
        runtime.vu0_control = None

    UNEXPECTED_TRACES.clear()
    if guest:
        result = fn(ctypes.byref(cpu), rt)
        assert not UNEXPECTED_TRACES
    else:
        status = fn(ctypes.byref(cpu), rt, gpr, index, mode, ENTRY_PC)
        result = 3 if status == 0 else 4
        cpu.pc = ENTRY_PC + (4 if status == 0 else 0)
        cpu.exit_reason = result
    _ = cpu_back, vu_back, alt_back, runtime_back, sync, control
    pointer_kind = (0 if not runtime.vu0_state else
                    2 if runtime.vu0_state == ctypes.addressof(alt) else 1)
    return result, bytes(cpu), bytes(vu), bytes(alt), calls, pointer_kind


def qualify(fixture, root, target, library, rs, index, gpr, interlock, opt):
    word = (0x12 << 26) | (rs << 21) | (gpr << 16) | (index << 11) | interlock
    mode = f"transfer_{word:08x}"
    ir = root / f"{mode}-O{opt}.ll"
    subprocess.run([fixture, ir, mode], check=True)
    text = ir.read_text()
    name = "ee_vu0_" + OPS[rs]
    if native_path(rs, index):
        assert "vu0_transfer_sync_" in text and "vu0_transfer_commit_" in text
        assert "call i32 @" + name + "(" not in text
    else:
        assert "call i32 @" + name + "(" in text
    module = llvm.parse_assembly(text)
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
    reference = getattr(library, name)
    reference.argtypes = [ctypes.POINTER(EEState), ctypes.c_void_p] + [ctypes.c_uint32] * 4
    reference.restype = ctypes.c_uint32
    scenarios = ["normal", "mutate", "replace", "fail", "fail_mutate",
                 "bad_result", "no_rt", "no_state", "no_sync"]
    # The reference STATUS/FBRST/CMSAR1 path requires a valid VU pointer
    # after successful sync; do not invoke its undefined null dereference.
    if native_path(rs, index):
        scenarios.append("remove")
    if rs == 6 and index in (28, 31):
        scenarios += ["no_control", "control_fail"]
    count = 0
    for trial, scenario in itertools.product(range(8), scenarios):
        args = (rs, index, gpr, interlock, scenario, 5900 + trial)
        want = invoke(reference, *args, False)
        got = invoke(fn, *args, True)
        assert got == want, (mode, opt, scenario, trial, got[0], want[0],
                             got[4], want[4], "CPU/VU state or callbacks")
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
    clang, _, objdump = discover_tools()
    rows = []
    total = 0
    for opt in (0, 3):
        for rs, index, gpr, interlock in configurations():
            ir, count = qualify(args.fixture.resolve(), root, target, library,
                                rs, index, gpr, interlock, opt)
            total += count
            if index in (0, 6, 16, 20, 28, 31) and gpr == 8 and interlock == 0:
                for arch in ("x86-64", "x86-64-v3"):
                    obj = ir.with_name(ir.stem + "-" + arch + ".o")
                    run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                         "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
                    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                    sections = run([objdump, "--section-headers", obj])
                    obj.with_suffix(".asm").write_text(assembly)
                    obj.with_suffix(".sections.txt").write_text(sections)
                    rows.append(dict(rs=rs, index=index, opt=opt, target=arch,
                                     **object_metrics(assembly, sections)))
    result = dict(executions=total, rows=rows, clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(dict(executions=total, modules=2 * len(list(configurations())))))


if __name__ == "__main__":
    main()
