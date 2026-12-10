"""Qualify shared terminal VU0 failure blocks against individual exits."""
import argparse
import ctypes
import itertools
import json
import pathlib
import random
import re
import subprocess
import sys

import llvmlite.binding as llvm

from test_vu0_transfer_ir_runtime import (
    EEState, VU0State, Runtime, SYNC_CALLBACK, ENTRY_PC, RUNTIME_BACKING_BYTES,
    aligned_instance, register_runtime_symbols, UNEXPECTED_TRACES,
)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run


def restore_inline(text, expected_edges):
    """Restore only the two PC/reason stores and return at each failure edge."""
    match = re.search(r"(?m)^vu0_failure_shared:\n(.*?)^  ret i32 4\n",
                      text, re.MULTILINE | re.DOTALL)
    if expected_edges == 1:
        assert match is None
        return text
    assert match is not None
    body = match.group(1)
    edges = re.findall(r"\[ (\d+), %([A-Za-z0-9_]+) \]", body)
    assert len(edges) == expected_edges
    assert len({label for _, label in edges}) == expected_edges
    assert body.count("store i32 ") == 2
    text = text[:match.start()] + text[match.end():]
    for index, (pc, label) in enumerate(edges):
        anchor = label + ":\n  br label %vu0_failure_shared\n"
        assert text.count(anchor) == 1
        original = (
            f"{label}:\n"
            f"  %cold_original_pc_{index} = getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 6\n"
            f"  %cold_original_reason_{index} = getelementptr %ee_cpu_state, ptr %cpu, i32 0, i32 7\n"
            f"  store i32 {pc}, ptr %cold_original_pc_{index}\n"
            f"  store i32 4, ptr %cold_original_reason_{index}\n"
            "  ret i32 4\n"
        )
        text = text.replace(anchor, original)
    assert "vu0_failure_shared" not in text
    return text


def compile_guest(path, target, opt):
    module = llvm.parse_assembly(path.read_text())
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
    fn = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(EEState),
                          ctypes.c_void_p)(address)
    return fn, engine, module, machine


def execute(fn, count, stop, scenario, seed):
    rng = random.Random(seed)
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
        state.data_memory[:] = rng.randbytes(4096)
        state.micro_memory[:] = rng.randbytes(4096)
        state.status_flags = rng.getrandbits(32)
    rt.vu0_state = ctypes.addressof(vu)
    calls = []

    @SYNC_CALLBACK
    def sync(user, cpu_ptr, state_ptr, mode, pc):
        index = len(calls)
        calls.append((mode, pc, ctypes.addressof(state_ptr.contents) == ctypes.addressof(vu)))
        cpu_ptr.contents.gpr[8].hi = 0x12340000 + index
        state_ptr.contents.vi[6] = 0x45670000 + index
        if index == stop:
            if scenario == "replace":
                rt.vu0_state = ctypes.addressof(alt)
            elif scenario == "remove":
                rt.vu0_state = None
            elif scenario == "failed":
                return 3
            elif scenario == "bad_result":
                return 99
        return 0

    rt.vu0_sync = ctypes.cast(sync, ctypes.c_void_p).value
    ptr = ctypes.addressof(rb)
    if scenario == "no_rt":
        ptr = None
    elif scenario == "no_state":
        rt.vu0_state = None
    elif scenario == "no_sync":
        rt.vu0_sync = None
    UNEXPECTED_TRACES.clear()
    result = fn(ctypes.byref(cpu), ptr)
    assert not UNEXPECTED_TRACES
    if scenario in ("no_rt", "no_state", "no_sync"):
        expected_pc, expected_result, expected_calls = ENTRY_PC, 4, 0
    elif scenario in ("failed", "bad_result", "remove") and stop < count:
        expected_pc, expected_result, expected_calls = ENTRY_PC + stop * 4, 4, stop + 1
    else:
        expected_pc, expected_result, expected_calls = ENTRY_PC + count * 4, 3, count
    assert (cpu.pc, cpu.exit_reason, result, len(calls)) == (
        expected_pc, expected_result, expected_result, expected_calls), (
        count, stop, scenario, cpu.pc, cpu.exit_reason, result, calls)
    assert [pc for _, pc, _ in calls] == [ENTRY_PC + i * 4 for i in range(expected_calls)]
    _ = cb, vb, ab, rb, sync
    return result, bytes(cpu), bytes(vu), bytes(alt), calls


def measure(ir, arch, opt, clang, objdump):
    obj = ir.with_name(ir.stem + "-" + arch + f"-O{opt}.o")
    run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
         "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
    assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    obj.with_suffix(".asm").write_text(assembly)
    obj.with_suffix(".sections.txt").write_text(sections)
    return object_metrics(assembly, sections)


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
    rows, total = [], 0
    modes = [(f"cold_vu0_chain_{n}", n, n) for n in (1, 2, 4, 8, 16)]
    modes.append(("cold_vu0_mixed", 3, 4))
    for mode, count, edges in modes:
        shared = root / (mode + "-shared.ll")
        subprocess.run([args.fixture.resolve(), shared, mode], check=True)
        inline = root / (mode + "-inline.ll")
        inline.write_text(restore_inline(shared.read_text(), edges))
        if mode == "cold_vu0_mixed":
            assert len(re.findall(r"\[ " + str(ENTRY_PC + 4) + r", %", shared.read_text())) == 2
        for opt in (0, 3):
            baseline = compile_guest(inline, target, opt)
            revised = compile_guest(shared, target, opt)
            cases = [(stop, scenario) for stop in range(count + 1)
                     for scenario in ("failed", "bad_result", "replace")]
            cases += [(0, scenario) for scenario in ("no_rt", "no_state", "no_sync")]
            if mode == "cold_vu0_mixed":
                cases.append((1, "remove"))
            for (stop, scenario), seed in itertools.product(cases, range(5900, 5904)):
                want = execute(baseline[0], count, stop, scenario, seed)
                got = execute(revised[0], count, stop, scenario, seed)
                assert want == got, (mode, opt, stop, scenario, seed)
                total += 1
            for arch in ("x86-64", "x86-64-v3"):
                rows.append(dict(mode=mode, sites=edges, opt=opt, target=arch,
                                 before=measure(inline, arch, opt, clang, objdump),
                                 after=measure(shared, arch, opt, clang, objdump)))
    assert total == 1112, total
    result = dict(comparisons=total, metrics=rows, clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(dict(comparisons=total, measurement_rows=len(rows))))
    _ = library


if __name__ == "__main__":
    main()
