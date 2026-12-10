"""Test-only FMAC region dispatch using actual emitted arithmetic helpers.

The offer bit is an externally qualified fixture assumption, NOT a production
capability or an idle test. Production emission is never modified.
"""
import argparse
import ctypes
import itertools
import json
import pathlib
import random
import re
import subprocess

import llvmlite.binding as llvm

from test_native_vu0_cold_exit import measure
from test_vu0_transfer_ir_runtime import (
    EEState, VU0State, Runtime, SYNC_CALLBACK, ENTRY_PC, RUNTIME_BACKING_BYTES,
    aligned_instance, register_runtime_symbols, UNEXPECTED_TRACES,
)
from compare_fmac_codegen import discover_tools, run
from vu0_sync_region_timing import build_bench, qualify_and_time, write_results
from vu0_sync_region_profitability import write_profitability
from vu0_sync_region_census import scan_module, summarize


GUEST = "guest_vu0_transfer_test"
SYNC = "  %vu = call ptr @ee_vu0_ir_sync(ptr %cpu, ptr %rt, i32 %pc)"
OBSERVER = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_uint32,
                            ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
                            ctypes.c_uint64, ctypes.c_uint64)


def function(text, name):
    matches = list(re.finditer(
        r"(?m)^define [^\n]*@" + re.escape(name) + r"\([^\n]*\) [^\n]*\{\n"
        r"[\s\S]*?^\}\n", text))
    assert len(matches) == 1, (name, len(matches))
    return matches[0]


def direct_region_body(body, insert, names):
    # Preserve the single shared failure exit. All duplicated predecessors
    # must supply the same guest PC to its phi, including late failures.
    shared_at = body.index('\nvu0_failure_shared:\n', insert) + 1
    tail = body[insert:shared_at]
    shared = body[shared_at:]
    labels = set(re.findall(r'(?m)^([-.\w]+):$', tail))
    values = set(re.findall(r'(?m)^  %([-.\w]+) = ', tail))
    assert labels and values and not labels & values
    rename = {name: 'region_q_' + name for name in labels | values}
    assert all('%' + name not in body for name in rename.values())
    clone = re.sub(r'%([-.\w]+)', lambda m: '%' + rename.get(m[1], m[1]), tail)
    clone = re.sub(r'(?m)^([-.\w]+):$', lambda m: rename[m[1]] + ':', clone)
    for name in names:
        clone, count = re.subn(r'call i32 @' + re.escape(name) + r'\(',
                              'call i32 @' + name + '_qualified(', clone)
        assert count > 0
    phi = re.search(r'(?m)^  %[-.\w]+ = phi i32 (.*)$', shared)
    assert phi
    edges = re.findall(r'\[ (\d+), %([-.\w]+) \]', phi[1])
    assert len(edges) == len(set(label for _, label in edges))
    extra = [(pc, rename[label]) for pc, label in edges if label in labels]
    assert extra and len(extra) == tail.count('br label %vu0_failure_shared')
    shared = shared[:phi.end()] + ''.join(f', [ {pc}, %{label} ]' for pc, label in extra) + shared[phi.end():]
    return (body[:insert] + '  %region_offer = icmp eq i32 %test_offer, 1\n'
            '  br i1 %region_offer, label %region_qualified, label %region_fallback\n'
            'region_fallback:\n' + tail + 'region_qualified:\n' + clone + shared)


def variants(text, count):
    guest = function(text, GUEST)
    body = guest.group()
    sig = f"@{GUEST}(ptr %cpu, ptr %rt)"
    assert body.count(sig) == 1
    # The fixture is a single straight-line guest block with one resume
    # address (plus the legacy zero sentinel). No alternate tail entry.
    switch = re.search(r"label %dispatch_unknown \[\n([\s\S]*?)^  \]", body, re.M)
    assert switch and sorted(map(int, re.findall(r"i32 (\d+), label %", switch[1]))) == [0, ENTRY_PC]
    calls = list(re.finditer(
        r"(?m)^  (%[-.\w]+) = call i32 @"
        r"(ee_vu0_ir_fmac_s[-.\w]+)\(ptr %cpu, ptr %rt, i32 (\d+),[^\n]*\)$",
        body))
    assert len(calls) == count
    assert [int(m[3]) for m in calls] == [ENTRY_PC + i * 4 for i in range(count)]
    first_success = re.search(
        r"(?m)^vu0_success_\d+:\n", body[calls[0].end():calls[1].start()])
    assert first_success
    insert = calls[0].end() + first_success.end()
    # Derive the state descriptor offset from the original emitted helper,
    # and independently verify against the fixture's runtime layout.
    sync = function(text, "ee_vu0_ir_sync").group()
    offset = re.search(r"%state_ptr = getelementptr i8, ptr %rt, i64 (\d+)", sync)
    assert offset and int(offset[1]) == Runtime.vu0_state.offset
    names = list(dict.fromkeys(m[2] for m in calls[1:]))
    clones, choices = [], []
    choices.append("  %region_offer = icmp eq i32 %test_offer, 1\n")
    for i, name in enumerate(names):
        original = function(text, name).group()
        assert original.count(SYNC) == 1
        clone = original.replace("@" + name + "(", "@" + name + "_qualified(", 1)
        # The explicit offer covers stable descriptor and no callback
        # effects. Keep the rest of the original helper byte-for-byte.
        clone = clone.replace(SYNC,
            f"  %region_state = getelementptr i8, ptr %rt, i64 {offset[1]}\n"
            "  %vu = load ptr, ptr %region_state")
        clones.append(clone)
        choices.append(f"  %region_helper_{i} = select i1 %region_offer, "
                       f"ptr @{name}_qualified, ptr @{name}\n")
    # One decision after successful first arithmetic. Selection is per
    # distinct specialization, not an idle check at each guest instruction.
    # Indirect calls are intentional test scaffolding, not final lowering.
    tail = body[insert:]
    for i, name in enumerate(names):
        tail, replaced = re.subn(
            r"call i32 @" + re.escape(name) + r"\(",
            f"call i32 %region_helper_{i}(", tail)
        assert replaced == sum(m[2] == name for m in calls[1:])
    revised = body[:insert] + "".join(choices) + tail
    assert "call i32 @" + calls[0][2] + "(" in revised
    signature = f"@{GUEST}(ptr %cpu, ptr %rt, i32 %test_offer)"
    baseline = text[:guest.start()] + body.replace(sig, signature) + text[guest.end():]
    candidate = (text[:guest.start()] + revised.replace(sig, signature) +
                 text[guest.end():] + "\n".join(clones))
    direct = (text[:guest.start()] +
              direct_region_body(body, insert, names).replace(sig, signature) +
              text[guest.end():] + "\n".join(clones))
    direct_body = function(direct, GUEST).group()
    assert direct_body.count("br i1 %region_offer") == 1
    assert "call i32 %region_helper_" not in direct_body
    assert direct_body.count("call i32 @ee_vu0_ir_fmac_s") == count * 2 - 1
    return baseline, candidate, direct, len(names)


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
    address = engine.get_function_address(GUEST)
    assert address
    fn = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.POINTER(EEState),
                          ctypes.c_void_p, ctypes.c_uint32)(address)
    return fn, engine, module, machine


def execute(fn, observer_offset, scenario, stop, seed, offer):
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
        state.acc.lo, state.acc.hi = rng.getrandbits(64), rng.getrandbits(64)
        state.acc_overflow_mask = rng.getrandbits(4)
        state.mac_flags = rng.getrandbits(16)
        state.status_flags = rng.getrandbits(12)
        state.data_memory[:] = rng.randbytes(4096)
        state.micro_memory[:] = rng.randbytes(4096)
        if scenario == "active":
            state.vpu_status = state.running = state.q_pending = 1
            state.e_bit = state.m_bit = 1
    rt.vu0_state = ctypes.addressof(vu)
    calls, observations, effects = [], [], []

    @SYNC_CALLBACK
    def alternate(user, cpu_ptr, state_ptr, mode, pc):
        calls.append((mode, pc, 2))
        state_ptr.contents.vi[6] ^= pc
        effects.append(pc)
        return 0

    @SYNC_CALLBACK
    def sync(user, cpu_ptr, state_ptr, mode, pc):
        index = len(calls)
        calls.append((mode, pc, 1 if ctypes.addressof(state_ptr.contents) ==
                      ctypes.addressof(vu) else 2))
        if scenario in ("mutate", "active", "cmsar1", "profile") or (
                scenario == "first_mutate" and index == 0):
            cpu_ptr.contents.gpr[8].hi ^= pc
            state_ptr.contents.vi[6] ^= pc
            effects.append(pc)
        if index == stop:
            if scenario == "replace":
                rt.vu0_state = ctypes.addressof(alt)
            elif scenario == "replace_callback":
                rt.vu0_sync = ctypes.cast(alternate, ctypes.c_void_p).value
            elif scenario == "remove":
                rt.vu0_state = None
            elif scenario == "failed":
                return 3
            elif scenario == "bad_result":
                return 99
        return 0

    @OBSERVER
    def observer(user, pc, opcode, kind, service, attempt, slot):
        observations.append((pc, opcode, kind, service, attempt, slot))
        cpu.gpr[9].hi ^= pc
        return True

    rt.vu0_sync = ctypes.cast(sync, ctypes.c_void_p).value
    ptr = ctypes.addressof(rb)
    if scenario == "observer":
        ctypes.c_void_p.from_buffer(rb, observer_offset).value = ctypes.cast(observer, ctypes.c_void_p).value
    elif scenario == "no_rt":
        ptr = None
    elif scenario == "no_state":
        rt.vu0_state = None
    elif scenario == "no_sync":
        rt.vu0_sync = None
    UNEXPECTED_TRACES.clear()
    result = fn(ctypes.byref(cpu), ptr, offer)
    assert not UNEXPECTED_TRACES
    # Compare all backing bytes except process-local pointer identities;
    # compare descriptor/callback identities separately.
    descriptor = (0 if not rt.vu0_state else
                  2 if rt.vu0_state == ctypes.addressof(alt) else 1)
    callback = (0 if not rt.vu0_sync else
                2 if rt.vu0_sync == ctypes.cast(alternate, ctypes.c_void_p).value else 1)
    backing = bytearray(rb.raw)
    for offset in (Runtime.vu0_state.offset, Runtime.vu0_sync.offset, observer_offset):
        backing[offset:offset + ctypes.sizeof(ctypes.c_void_p)] = b"\0" * ctypes.sizeof(ctypes.c_void_p)
    _ = cb, vb, ab, rb, sync, alternate, observer
    return (result, bytes(cpu), bytes(vu), bytes(alt), bytes(backing),
            descriptor, callback, observations, effects), calls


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
    clang, cxx, objdump = discover_tools()
    bench_lib, bench, bench_command = build_bench(root, cxx)
    timing_rows = []
    rows, counts = [], {"admitted": 0, "refused": 0, "establish_failed": 0}
    direct_counts = dict(counts)
    invalid_offer_checks = 0
    for n in (2, 4, 8, 16, 32):
        raw = root / f"chain-{n}-raw.ll"
        subprocess.run([args.fixture.resolve(), raw, f"sync_fmac_chain_{n}"], check=True)
        original = raw.read_text()
        census = scan_module(original)
        assert census == dict(recognized_guest_functions=1, regions=[dict(
            function=GUEST, block_pc=ENTRY_PC, first_pc=ENTRY_PC,
            last_pc=ENTRY_PC + (n - 1) * 4, length=n, within_pilot_bound=True)])
        observer = function(original, "ee_observe_timing_event").group()
        match = re.search(r"%cb_ptr = getelementptr i8, ptr %rt, i64 (\d+)", observer)
        assert match
        observer_offset = int(match[1])
        assert observer_offset + ctypes.sizeof(ctypes.c_void_p) <= RUNTIME_BACKING_BYTES
        before, after, guarded, helpers = variants(original, n)
        baseline = root / f"chain-{n}-baseline.ll"
        revised = root / f"chain-{n}-candidate.ll"
        baseline.write_text(before)
        revised.write_text(after)
        direct = root / f"chain-{n}-direct.ll"
        direct.write_text(guarded)
        for opt in (0, 3):
            a = compile_guest(baseline, target, opt)
            b = compile_guest(revised, target, opt)
            c = compile_guest(direct, target, opt)
            cases = [(scenario, 0, 1, "admitted") for scenario in ("quiet", "first_mutate")]
            cases += [(scenario, 0, 1, "establish_failed")
                      for scenario in ("failed", "bad_result", "no_rt", "no_state", "no_sync")]
            cases += [(scenario, 0, 0, "refused")
                      for scenario in ("quiet", "mutate", "active", "cmsar1", "profile", "observer")]
            cases += [(scenario, stop, 0, "refused") for stop in range(n)
                      for scenario in ("failed", "bad_result", "replace", "replace_callback", "remove")]
            for (scenario, stop, offer, category), seed in itertools.product(cases, range(5900, 5904)):
                want, old_calls = execute(a[0], observer_offset, scenario, stop, seed, 0)
                got, new_calls = execute(b[0], observer_offset, scenario, stop, seed, offer)
                assert got == want, (n, opt, scenario, stop, seed, "state/effect mismatch")
                direct_result = execute(c[0], observer_offset, scenario, stop, seed, offer)
                assert direct_result == (got, new_calls), (
                    n, opt, scenario, stop, seed, "direct/indirect mismatch")
                direct_counts[category] += 1
                if category == "admitted":
                    assert len(old_calls) == n and new_calls == old_calls[:1]
                    assert [pc for _, pc, _ in old_calls] == [ENTRY_PC + i * 4 for i in range(n)]
                    assert want[0] == 3
                else:
                    assert new_calls == old_calls, (n, opt, scenario, stop, seed, "callback trace")
                if category == "establish_failed":
                    assert want[0] == 4
                    state = EEState.from_buffer_copy(want[1])
                    assert state.pc == ENTRY_PC and state.exit_reason == 4
                elif scenario in ("failed", "bad_result"):
                    state = EEState.from_buffer_copy(want[1])
                    assert want[0] == 4 and state.exit_reason == 4
                    assert state.pc == ENTRY_PC + stop * 4
                    assert len(old_calls) == stop + 1
                counts[category] += 1
            for invalid_offer in (2, 0xffffffff):
                want = execute(a[0], observer_offset, "mutate", 0, 5900, 0)
                for candidate in (b, c):
                    got = execute(candidate[0], observer_offset, "mutate", 0, 5900, invalid_offer)
                    assert got == want, (n, opt, invalid_offer, "invalid offer")
                    invalid_offer_checks += 1
            timing_rows.append(qualify_and_time(bench, (a[0], b[0], c[0]), n, opt))
            if n in (2, 8, 32):
                for arch in ("x86-64", "x86-64-v3"):
                    rows.append(dict(length=n, opt=opt, target=arch, selections=helpers,
                                     before=measure(baseline, arch, opt, clang, objdump),
                                     after=measure(revised, arch, opt, clang, objdump),
                                     direct=measure(direct, arch, opt, clang, objdump)))
    assert counts == {"admitted": 80, "refused": 2720, "establish_failed": 200}, counts
    assert direct_counts == counts and invalid_offer_checks == 40
    assert len(rows) == 12
    result = dict(comparisons=counts, direct_comparisons=direct_counts,
                  invalid_offer_checks=invalid_offer_checks,
                  total=sum(counts.values()) + sum(direct_counts.values()) + invalid_offer_checks,
                  metrics=rows,
                  clang=run([clang, "--version"]),
                  scope="test-only explicit offer; indirect versus direct guard; native quiet callback timing")
    write_results(root, timing_rows, bench_command, str(llvm.get_host_cpu_name()))
    (root / "results.json").write_text(json.dumps(result, indent=2))
    write_profitability(root)
    census = summarize([root / f"chain-{n}-raw.ll" for n in (2, 4, 8, 16, 32)])
    assert census["recognized_regions"] == 5
    (root / "census.json").write_text(json.dumps(census, indent=2))
    print(json.dumps(dict(comparisons=counts, direct_comparisons=direct_counts,
                          invalid_offer_checks=invalid_offer_checks,
                          total=result["total"], rows=len(rows))))
    _ = library, bench_lib


if __name__ == "__main__":
    main()
