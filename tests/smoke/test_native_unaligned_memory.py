"""Production unaligned merge JIT: direct RAM, fallback ABI, and store observations."""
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
from test_fpu_compare_ir_runtime import EEState, aligned_state

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from compare_fmac_codegen import discover_tools, object_metrics, run

ENTRY = 0x00100000
MASK64 = (1 << 64) - 1
MODES = ("lwl", "lwr", "ldl", "ldr", "swl", "swr", "sdl", "sdr")


def merge(name, address, value, memory):
    """Byte-index oracle, independent of the emitted shifts and masks."""
    width = 4 if name[1] == "w" else 8
    offset = address % width
    left = name[-1] == "l"
    write = name[0] == "s"
    src = value.to_bytes(8, "little")
    result = bytearray(memory if write else src[:width])
    for lane in range(width):
        if left and lane <= offset:
            reg_lane = width - 1 - offset + lane
        elif not left and lane >= offset:
            reg_lane = lane - offset
        else:
            continue
        if write:
            result[lane] = src[reg_lane]
        else:
            result[reg_lane] = memory[lane]
    if write:
        return bytes(result)
    low = int.from_bytes(result, "little")
    if width == 4:
        if left or offset == 0:
            return ctypes.c_int32(low).value & MASK64
        return (value & 0xffffffff00000000) | low
    return low


def register_callbacks(name, calls, context):
    write = name[0] == "s"
    value_type = None if write else ctypes.c_uint64
    callback_type = ctypes.CFUNCTYPE(value_type, ctypes.c_void_p,
                                    ctypes.c_uint32, ctypes.c_uint64)

    @callback_type
    def fallback(runtime, address, value):
        calls.append(("fallback", runtime, address, value))
        answer = merge(name, address, value, context["bus"])
        if write:
            context["bus"] = answer
            return None
        return answer

    @ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                      ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
                      ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint64,
                      ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64)
    def trace(runtime, pc, opcode, effective, affected, width, value, lane,
              base, sp, fp, ra):
        calls.append(("trace", runtime, pc, opcode, effective, affected, width,
                      value, lane, base, sp, fp, ra))
        if context["invalidate"]:
            # Gate must be evaluated after the original observation.
            ctypes.c_void_p.from_address(runtime + context["base_offset"]).value = None

    llvm.add_symbol("ee_mem_" + name, ctypes.cast(fallback, ctypes.c_void_p).value)
    llvm.add_symbol("ee_trace_guest_store", ctypes.cast(trace, ctypes.c_void_p).value)
    return fallback, trace


def qualify(fixture, output, target, name, variant, opt):
    ir = output / f"{name}-{variant}-O{opt}.ll"
    metadata = subprocess.check_output(
        [fixture, ir, name, str(opt), str(variant)], text=True).splitlines()[-1]
    runtime_size, word_base, word_size, other_base, other_size, trace_offset, opcode = map(int, metadata.split())
    width = 4 if name[1] == "w" else 8
    write = name[0] == "s"
    base_offset, size_offset = (word_base, word_size) if width == 4 else (other_base, other_size)
    # Never assume the layout or size of the host runtime ABI.
    assert all(0 <= off < runtime_size for off in (base_offset, size_offset, trace_offset))
    calls = []
    context = {"base_offset": base_offset}
    callbacks = register_callbacks(name, calls, context)
    text = ir.read_text()
    assert "fastmem_merge_direct_" in text and "fastmem_merge_slow_" in text
    assert ("call void @ee_mem_" if write else "call i64 @ee_mem_") + name + "(" in text
    module = llvm.parse_assembly(text)
    module.verify()
    machine = target.create_target_machine(opt=opt)
    module.triple = llvm.get_default_triple()
    module.data_layout = str(machine.target_data)
    engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), machine)
    engine.add_module(module)
    engine.finalize_object()
    address = engine.get_function_address("guest_unaligned_test")
    assert address
    fn = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(EEState),
                          ctypes.c_void_p)(address)
    rng = random.Random(5900)
    kinds = ["direct", "edge", "short", "disabled", "null_base", "null_rt", "alias", "wrap"]
    if write:
        kinds.append("trace_invalidate")
    count = 0
    direct_count = fallback_count = 0
    for kind, offset, trial in itertools.product(kinds, range(width), range(8)):
        raw_address = 16 + offset
        if kind == "alias":
            raw_address |= 0x80000000
        elif kind == "wrap":
            raw_address = (0x100000000 - width) + offset
        aligned = raw_address & ~(width - 1)
        initial = bytes(rng.getrandbits(8) for _ in range(64))
        ram = bytearray(initial)
        buf = (ctypes.c_uint8 * len(ram)).from_buffer(ram)
        runtime = ctypes.create_string_buffer(runtime_size)
        rt = None if kind == "null_rt" else ctypes.addressof(runtime)
        limit = 64
        if kind == "edge":
            limit = aligned + width
        elif kind == "short":
            limit = aligned + width - 1
        elif kind == "disabled":
            limit = 0
        ctypes.c_uint32.from_buffer(runtime, size_offset).value = limit
        ctypes.c_void_p.from_buffer(runtime, base_offset).value = (
            None if kind == "null_base" else ctypes.addressof(buf))
        traced = write and rt is not None and (trial % 2 or kind == "trace_invalidate")
        ctypes.c_uint8.from_buffer(runtime, trace_offset).value = int(bool(traced))
        context["invalidate"] = kind == "trace_invalidate"
        context["bus"] = bytes(rng.getrandbits(8) for _ in range(width))
        bus_before = context["bus"]
        direct = kind in ("direct", "edge")
        direct_count += int(direct)
        fallback_count += int(not direct)
        backing, cpu = aligned_state()
        cpu.pc = ENTRY
        for i in range(1, 32):
            cpu.gpr[i][0], cpu.gpr[i][1] = rng.getrandbits(64), rng.getrandbits(64)
        base = (rng.getrandbits(32) << 32) | ((raw_address + (3 if variant == 3 else 0)) & 0xffffffff)
        cpu.gpr[8][0] = base
        rt_reg = 8 if variant == 1 else (0 if variant == 2 else 9)
        value = cpu.gpr[rt_reg][0]
        expected_state = bytearray(bytes(cpu))
        expected_ram = bytearray(initial)
        expected_bus = bus_before
        memory = initial[aligned:aligned + width] if direct else bus_before
        answer = merge(name, raw_address, value, memory)
        if write:
            if direct:
                expected_ram[aligned:aligned + width] = answer
            else:
                expected_bus = answer
        elif rt_reg:
            at = EEState.gpr.offset + 16 * rt_reg
            expected_state[at:at + 8] = answer.to_bytes(8, "little")
        for field, value32 in ((EEState.pc.offset, ENTRY + 4), (EEState.exit_reason.offset, 3)):
            expected_state[field:field + 4] = value32.to_bytes(4, "little")
        expected_calls = []
        if traced:
            expected_calls.append(("trace", rt, ENTRY, opcode, raw_address, aligned, width,
                                   value, 0, base, cpu.gpr[29][0], cpu.gpr[30][0], cpu.gpr[31][0]))
        if not direct:
            expected_calls.append(("fallback", rt, raw_address, value))
        calls.clear()
        result = fn(ctypes.byref(cpu), rt)
        label = (name, variant, opt, kind, offset, trial)
        assert result == 3 and bytes(cpu) == expected_state, (label, "guest state")
        assert ram == expected_ram and context["bus"] == expected_bus, (label, "memory")
        assert calls == expected_calls, (label, calls, expected_calls)
        count += 1
        _ = backing, callbacks
    return ir, dict(executions=count, direct=direct_count, fallback=fallback_count)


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
    rows, metrics = [], []
    for name, variant, opt in itertools.product(MODES, range(4), (0, 3)):
        ir, result = qualify(args.fixture.resolve(), root, target, name, variant, opt)
        rows.append(dict(name=name, variant=variant, opt=opt, **result))
        if variant == 0:
            for arch in ("x86-64", "x86-64-v3"):
                obj = ir.with_name(ir.stem + "-" + arch + ".o")
                run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
                     "-O" + str(opt), "-x", "ir", "-c", ir, "-o", obj])
                assembly = run([objdump, "-d", "--no-show-raw-insn", obj])
                sections = run([objdump, "--section-headers", obj])
                obj.with_suffix(".asm").write_text(assembly)
                obj.with_suffix(".sections.txt").write_text(sections)
                metrics.append(dict(name=name, opt=opt, target=arch,
                                    **object_metrics(assembly, sections)))
    totals = {k: sum(r[k] for r in rows) for k in ("executions", "direct", "fallback")}
    assert totals == dict(executions=26112, direct=6144, fallback=19968), totals
    result = dict(totals=totals, rows=rows, metrics=metrics, clang=run([clang, "--version"]))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(totals, sort_keys=True))


if __name__ == "__main__":
    main()
