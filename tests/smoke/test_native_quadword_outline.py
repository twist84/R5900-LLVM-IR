"""Compare repeated native quadword fallbacks with the original inline form."""
import argparse
import ctypes as c
import itertools
import json
import pathlib
import random
import re
import subprocess
import sys

import llvmlite.binding as llvm

from test_vu0_transfer_ir_runtime import (
    EEState, ENTRY_PC, RUNTIME_BACKING_BYTES, aligned_instance,
    register_trace_symbols, UNEXPECTED_TRACES,
)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

P, U, Q = c.c_void_p, c.c_uint32, c.c_uint64
COUNTS = (1, 2, 4, 8, 16)
SCENARIOS = ("direct", "edge", "fused", "scalar", "traced_scalar",
             "traced_fifo", "trace_disables", "write_enables", "short", "null_rt")


def restore_inline(ir, count):
    pattern = r"(?m)^define internal void @ee_store_quadword_outlined\([^\n]+\) noinline \{\n.*?^\}\n"
    matches = list(re.finditer(pattern, ir, re.S | re.M))
    if count == 1:
        assert not matches and "@ee_store_quadword_outlined(" not in ir
        return ir
    assert len(matches) == 1
    assert ir.count("call void @ee_store_quadword_outlined(") == count
    match = matches[0]
    original = ir[:match.start()] + ir[match.end():]
    return original.replace("call void @ee_store_quadword_outlined(",
                            "call void @ee_store_quadword(")


def offsets(ir):
    check = re.search(r"(?m)^fastmem_quad_check_\d+:\n(.*?)(?=^\w[^\n]*:\n)",
                      ir, re.S | re.M)
    assert check
    fields = re.findall(r"getelementptr i8, ptr %rt, i64 (\d+)", check.group(1))
    assert len(fields) >= 3, fields
    size, base, trace = map(int, fields[:3])
    assert all(0 <= x < RUNTIME_BACKING_BYTES - 16 for x in (size, base, trace))
    return size, base, trace


def execute(fn, count, fields, scenario, seed):
    rng = random.Random(seed)
    cpu_back, cpu = aligned_instance(EEState)
    runtime = c.create_string_buffer(RUNTIME_BACKING_BYTES)
    ram = (c.c_uint8 * 1024)(*rng.randbytes(1024))
    address = c.addressof(runtime)
    size_off, base_off, trace_off = fields
    size = c.c_uint32.from_buffer(runtime, size_off)
    base = P.from_buffer(runtime, base_off)
    trace = c.c_uint8.from_buffer(runtime, trace_off)
    base.value = c.addressof(ram)
    size.value = (1024 if scenario == "direct" else
                  0x100 + count * 16 if scenario == "edge" else
                  0x10f if scenario == "short" else 0)
    trace.value = int(scenario in ("traced_scalar", "traced_fifo", "trace_disables"))
    cpu.pc = ENTRY_PC
    for i in range(1, 32):
        cpu.gpr[i].lo, cpu.gpr[i].hi = rng.getrandbits(64), rng.getrandbits(64)
    cpu.gpr[9].lo = (rng.getrandbits(32) << 32) | 0x100
    cpu.vu0[6].lo, cpu.vu0[6].hi = rng.getrandbits(64), rng.getrandbits(64)
    memory, events = {}, []

    @c.CFUNCTYPE(U, P, U, Q, Q)
    def fused(rt, addr, lo, hi):
        events.append(("try", addr, lo, hi))
        if scenario != "fused":
            return 0
        memory[addr], memory[addr + 8] = lo, hi
        return 1

    @c.CFUNCTYPE(U, P, U)
    def fifo(rt, addr):
        events.append(("fifo_check", addr))
        return int(scenario == "traced_fifo")

    @c.CFUNCTYPE(None, P, U, Q)
    def scalar(rt, addr, value):
        events.append(("scalar", addr, value))
        memory[addr] = value
        if scenario == "write_enables":
            trace.value = 1

    @c.CFUNCTYPE(None, P, U, Q, Q)
    def pair(rt, addr, lo, hi):
        events.append(("pair", addr, lo, hi))
        memory[addr], memory[addr + 8] = lo, hi

    @c.CFUNCTYPE(None, P, U, U, U, U, U, Q, U, Q, Q, Q, Q)
    def observe(rt, pc, op, eff, affected, width, value, lane, b, sp, fp, ra):
        events.append(("trace", pc, op, eff, affected, width, value, lane, b, sp, fp, ra))
        if scenario == "trace_disables":
            trace.value = 0

    @c.CFUNCTYPE(U, P, P, U, U, U, U)
    def unexpected_exception(*args):
        events.append(("exception",))
        return 1

    callbacks = dict(ee_mem_try_write128_ram=fused, ee_mem_is_quadword_fifo=fifo,
                     ee_mem_write64=scalar, ee_mem_write128_words=pair,
                     ee_raise_exception=unexpected_exception)
    for name, callback in callbacks.items():
        llvm.add_symbol(name, c.cast(callback, P).value)
    register_trace_symbols(observe)
    UNEXPECTED_TRACES.clear()
    result = fn(c.byref(cpu), None if scenario == "null_rt" else address)
    assert not UNEXPECTED_TRACES
    assert result == 3 and cpu.pc == ENTRY_PC + 4 * count and cpu.exit_reason == 3
    assert ("exception",) not in events
    if scenario in ("direct", "edge"):
        assert not events
    if scenario == "traced_fifo":
        assert [e[0] for e in events] == ["try", "fifo_check", "trace", "trace", "pair"] * count
    if scenario == "traced_scalar":
        assert [e[0] for e in events] == ["try", "fifo_check", "trace", "scalar", "trace", "scalar"] * count
    if scenario == "trace_disables":
        assert sum(e[0] == "trace" for e in events) == 1
    if scenario == "fused":
        assert [e[0] for e in events] == ["try"] * count
    _ = cpu_back, callbacks
    return bytes(cpu), bytes(ram), memory, events, trace.value


def execute_module(ir, target, opt, count, fields, scenario, seed):
    # MCJIT binds external symbols at finalization, so install per-execution
    # callbacks before finalization via the invocation closure below.
    module = llvm.parse_assembly(ir)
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

    def invoke(cpu, rt):
        engine.finalize_object()
        addr = engine.get_function_address("guest_vu0_transfer_test")
        assert addr
        fn = c.CFUNCTYPE(U, c.POINTER(EEState), P)(addr)
        return fn(cpu, rt)

    return execute(invoke, count, fields, scenario, seed)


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
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    target = llvm.Target.from_default_triple()
    clang, _, objdump = discover_tools()
    rows, total = [], 0
    for count in COUNTS:
        outlined = root / f"quad-{count}-outlined.ll"
        subprocess.run([args.fixture.resolve(), outlined, f"quad_cold_chain_{count}"], check=True)
        revised = outlined.read_text()
        baseline = restore_inline(revised, count)
        inline = root / f"quad-{count}-inline.ll"
        inline.write_text(baseline)
        fields = offsets(revised)
        for opt in (0, 3):
            for scenario, seed in itertools.product(SCENARIOS, range(5900, 5904)):
                want = execute_module(baseline, target, opt, count, fields, scenario, seed)
                got = execute_module(revised, target, opt, count, fields, scenario, seed)
                assert want == got, (count, opt, scenario, seed)
                total += 1
            for arch in ("x86-64", "x86-64-v3"):
                rows.append(dict(sites=count, target=arch, opt=opt,
                                 before=measure(inline, arch, opt, clang, objdump),
                                 after=measure(outlined, arch, opt, clang, objdump)))
    assert total == 400
    (root / "results.json").write_text(json.dumps(
        dict(comparisons=total, metrics=rows, clang=run([clang, "--version"])), indent=2))
    print(json.dumps(dict(comparisons=total, rows=len(rows))))


if __name__ == "__main__":
    main()
