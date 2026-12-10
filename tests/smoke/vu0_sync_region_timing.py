"""Native callback/loop timing for the isolated FMAC-region experiment."""
import ctypes
import json
import pathlib
import platform
import random
import statistics
import subprocess


class BenchResult(ctypes.Structure):
    _fields_ = [(name, ctypes.c_uint64) for name in
                ("elapsed_ns", "cpu_digest", "vu_digest", "attempts", "slots", "calls")]
    _fields_ += [("pc", ctypes.c_uint32), ("exit", ctypes.c_uint32)]


def build_bench(root, cxx):
    source = pathlib.Path(__file__).resolve().with_name("vu0_sync_region_bench.cpp")
    repo = source.parents[2]
    output = root / "vu0-sync-region-bench.so"
    command = [cxx, "-std=c++23", "-O3", "-Wall", "-Wextra", "-Werror",
               "-shared", "-fPIC", "-I", repo / "include" / "ee",
               source, "-o", output]
    subprocess.run(command, check=True)
    lib = ctypes.CDLL(str(output))
    fn = lib.vu0_sync_bench
    fn.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                   ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint32,
                   ctypes.c_uint32, ctypes.POINTER(BenchResult)]
    fn.restype = ctypes.c_uint32
    return lib, fn, [str(part) for part in command]


def invoke(bench, guest, length, offer, seed, warmup, iterations, counted):
    result = BenchResult()
    status = bench(ctypes.cast(guest, ctypes.c_void_p), length, offer, seed,
                   warmup, iterations, counted, ctypes.byref(result))
    assert status == 0, (length, offer, status)
    assert result.attempts == (warmup + iterations) * length
    assert result.elapsed_ns > 0
    state = (result.cpu_digest, result.vu_digest, result.attempts,
             result.slots, result.pc, result.exit)
    return state, result.calls, result.elapsed_ns


def qualify_and_time(bench, variants, length, opt):
    # All five arms share exactly the same seed, warmup and native loop.
    # Baseline has no region grant and is the denominator for both modes.
    arms = {
        "baseline": (variants[0], 0, length),
        "indirect_admitted": (variants[1], 1, 1),
        "indirect_refused": (variants[1], 0, length),
        "direct_admitted": (variants[2], 1, 1),
        "direct_refused": (variants[2], 0, length),
    }
    expected = None
    for name, (guest, offer, calls_per_entry) in arms.items():
        state, calls, _ = invoke(bench, guest, length, offer, 5900, 0, 17, 1)
        assert calls == calls_per_entry * 17, (length, opt, name, calls)
        if expected is None:
            expected = state
        assert state == expected, (length, opt, name, "native count qualification")

    # Fixed guest-work target. Report each raw paired sample, not a single
    # cherry-picked minimum. Alternate order with a deterministic shuffle.
    iterations = max(1024, 32768 // length)
    warmup = 128
    rounds = []
    for trial in range(7):
        order = list(arms)
        random.Random(5900 + length * 31 + opt * 101 + trial).shuffle(order)
        seed = 5900 + trial
        expected = None
        times = {}
        for name in order:
            guest, offer, _ = arms[name]
            state, calls, elapsed = invoke(bench, guest, length, offer, seed,
                                           warmup, iterations, 0)
            assert calls == 0
            if expected is None:
                expected = state
            assert state == expected, (length, opt, name, trial, "timed state")
            times[name] = elapsed
        rounds.append(dict(trial=trial, seed=seed, order=order, elapsed_ns=times))
    medians = {
        name: statistics.median(row["elapsed_ns"][name] / iterations for row in rounds)
        for name in arms
    }
    ratios = {
        name: statistics.median(
            row["elapsed_ns"][name] / row["elapsed_ns"]["baseline"] for row in rounds)
        for name in arms
    }
    return dict(length=length, opt=opt, warmup=warmup, iterations=iterations,
                count_checks=len(arms), rounds=rounds, median_ns_per_entry=medians,
                median_paired_ratio=ratios)


def write_results(root, rows, command, host_cpu):
    assert len(rows) == 10
    assert sum(row["count_checks"] for row in rows) == 50
    assert sum(len(row["rounds"]) * len(row["median_ns_per_entry"])
               for row in rows) == 350
    metadata = dict(rows=rows, native_count_checks=50, timed_samples=350,
                    build_command=command, platform=platform.platform(),
                    machine=platform.machine(), host_cpu=host_cpu,
                    scope="native quiet callback; generic JIT target; test offer only")
    (root / "timing.json").write_text(json.dumps(metadata, indent=2))
