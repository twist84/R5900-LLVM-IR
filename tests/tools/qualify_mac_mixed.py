"""Reproduce the rejected A6.15.1 mixed MAC experiment from emitted V9r1 IR."""
import argparse
import ctypes
import hashlib
import itertools
import json
import pathlib
import re
import statistics
import time

from compare_fmac_codegen import discover_tools, run
from qualify_mac_admission_baseline import (
    WORD, FLAG, TUPLE, wrappers, corpus, admission, qualify as qualify_baseline,
)

W, F, T = WORD, FLAG, TUPLE


def once(source, old, new):
    if source.count(old) != 1:
        raise RuntimeError("unexpected source anchor: " + old)
    return source.replace(old, new, 1)


def helper_closure(source):
    functions = {}
    for match in re.finditer(r"^define [^\n]+\{\n.*?^\}", source, re.M | re.S):
        body = match.group(0)
        name = re.search(r"@([\w.]+)\(", body).group(1)
        if name in functions:
            raise RuntimeError("duplicate definition: " + name)
        functions[name] = body
    declarations = {}
    for line in source.splitlines():
        if line.startswith("declare "):
            match = re.search(r"@([\w.]+)\s*\(", line)
            if match:
                declarations[match.group(1)] = line
    pending = ["vu_fmac4", "vu_fmac4_prior", "native_mac_try", "native_mac_try4"]
    seen, bodies = set(), []
    while pending:
        name = pending.pop()
        if name in seen:
            continue
        seen.add(name)
        body = functions.get(name, declarations.get(name))
        if body is None:
            raise RuntimeError("missing dependency: " + name)
        bodies.append(body)
        pending.extend(re.findall(r"@([\w.]+)\(", body))
    return "\n\n".join(bodies) + "\n"


def mixed_helper(helpers):
    matches = re.findall(
        r"^define internal \{ <4 x i32>, i1 \} @native_mac_try4\([^\n]+\{\n.*?^\}",
        helpers, re.M | re.S)
    if len(matches) != 1:
        raise RuntimeError("packed guard definition differs")
    agg = f"{{ {W}, {F} }}"
    guard = matches[0].replace(f"{{ {W}, i1 }}", agg)
    guard = once(guard, "@native_mac_try4(", "@mixed_mac_try4(")
    guard = once(guard, "i1 %blocked)", f"{F} %latched)")
    start = guard.index("  %mask = bitcast")
    end = guard.index("multiply:\n", start) + len("multiply:\n")
    guard = guard[:start] + f"""  %unblocked = xor {F} %latched, <i1 true, i1 true, i1 true, i1 true>
  %eligible = and {F} %ok, %unblocked
""" + guard[end:]
    for name in ("acc", "a", "b"):
        guard = once(guard, f"  %{name}fp = bitcast {W} %{name}bits to <4 x float>",
                     f"  %{name}safe = select {F} %eligible, {W} %{name}bits, {W} zeroinitializer\n"
                     f"  %{name}fp = bitcast {W} %{name}safe to <4 x float>")
    start = guard.index("  %cancel_mask = bitcast")
    end = guard.index("accumulate:\n", start) + len("accumulate:\n")
    guard = guard[:start] + f"""  %not_cancel = xor {F} %cancel, <i1 true, i1 true, i1 true, i1 true>
  %admitted = and {F} %eligible, %not_cancel
  %admission = bitcast {F} %admitted to i4
  %any = icmp ne i4 %admission, 0
  br i1 %any, label %accumulate, label %reject
accumulate:
""" + guard[end:]
    guard = once(guard, "%result0, i1 true, 1", f"%result0, {F} %admitted, 1")
    lines = [f"define internal {T} @mixed_mac4(i32 %op, {W} %acc, {W} %a, {W} %b, {F} %latched) alwaysinline {{",
             "entry:", "  %subtract = icmp eq i32 %op, 4",
             f"  %candidate = call {agg} @mixed_mac_try4({W} %acc, {W} %a, {W} %b, i1 %subtract, {F} %latched)",
             f"  %bits = extractvalue {agg} %candidate, 0",
             f"  %mask = extractvalue {agg} %candidate, 1",
             f"  %m = bitcast {F} %mask to i4",
             "  %all = icmp eq i4 %m, 15",
             "  br i1 %all, label %native, label %fallback", "native:",
             f"  %fast = insertvalue {T} zeroinitializer, {W} %bits, 0",
             f"  ret {T} %fast", "fallback:",
             f"  %old = call {T} @vu_fmac4_prior(i32 %op, {W} %acc, {W} %a, {W} %b, {F} %latched) noinline",
             "  %none = icmp eq i4 %m, 0", "  br i1 %none, label %prior, label %merge",
             "prior:", f"  ret {T} %old", "merge:"]
    for field, typ in enumerate((W, F, F, W)):
        fast = "%bits" if field == 0 else "zeroinitializer"
        previous = "zeroinitializer" if field == 0 else f"%r{field - 1}"
        lines.extend((f"  %old{field} = extractvalue {T} %old, {field}",
                      f"  %new{field} = select {F} %mask, {typ} {fast}, {typ} %old{field}",
                      f"  %r{field} = insertvalue {T} {previous}, {typ} %new{field}, {field}"))
    return guard + "\n" + "\n".join(lines + [f"  ret {T} %r3", "}", ""])


def candidate_wrappers(subtract):
    source = wrappers(subtract)
    start = source.index("define void @baseline(")
    end = source.index("\n}", start) + 2
    candidate = source[start:end].replace("@baseline(", "@candidate(").replace(
        "@vu_fmac4(", "@mixed_mac4(")
    agg = f"{{ {W}, {F} }}"
    return source + "\n" + candidate + f"""
define i32 @mixed_admission(ptr %accp, ptr %ap, ptr %bp, i32 %latch) {{
  %acc = load {W}, ptr %accp, align 4
  %a = load {W}, ptr %ap, align 4
  %b = load {W}, ptr %bp, align 4
  %l = trunc i32 %latch to i4
  %latched = bitcast i4 %l to {F}
  %r = call {agg} @mixed_mac_try4({W} %acc, {W} %a, {W} %b, i1 {str(subtract).lower()}, {F} %latched)
  %admitted = extractvalue {agg} %r, 1
  %mask = bitcast {F} %admitted to i4
  %result = zext i4 %mask to i32
  ret i32 %result
}}
"""


def qualify(lib, subtract):
    histogram = qualify_baseline(lib, subtract)
    u32 = ctypes.c_uint32
    ptr = ctypes.POINTER(u32)
    word, output = u32 * 4, u32 * 16
    lib.candidate.argtypes = [ptr] * 4 + [u32]
    lib.candidate.restype = None
    lib.mixed_admission.argtypes = [ptr] * 3 + [u32]
    lib.mixed_admission.restype = u32
    changed = max_steps = flags = signs = zeros = 0
    for lanes in corpus(subtract):
        mask = sum(int(admission(*v, subtract)) << lane for lane, v in enumerate(lanes))
        args = [word(*(v[field] for v in lanes)) for field in range(3)]
        latch = sum(v[3] << lane for lane, v in enumerate(lanes))
        if lib.mixed_admission(*args, latch) != mask:
            raise RuntimeError("mixed admission mask differs")
        old, prior, actual = output(), output(), output()
        lib.baseline(old, *args, latch)
        lib.prior(prior, *args, latch)
        lib.candidate(actual, *args, latch)
        expected = list(prior)
        for lane, values in enumerate(lanes):
            if mask & (1 << lane):
                expected[lane] = lib.scalar_probe(*values) & 0xffffffff
                for field in (1, 2, 3):
                    expected[4 * field + lane] = 0
            changed += actual[lane] != old[lane]
            max_steps = max(max_steps, abs((actual[lane] & 0x7fffffff) -
                                           (old[lane] & 0x7fffffff)))
            flags += any(actual[4 * f + lane] != old[4 * f + lane] for f in (1, 2, 3))
            signs += (actual[lane] >> 31) != (old[lane] >> 31)
            zeros += ((actual[lane] & 0x7fffffff) == 0) != ((old[lane] & 0x7fffffff) == 0)
        if list(actual) != expected:
            raise RuntimeError(f"mixed tuple differs: {subtract=} {mask=} {lanes=}")
    return dict(masks=histogram, changed=changed, max_steps=max_steps,
                flags=flags, signs=signs, zeros=zeros)


TIMING_C = r"""
#include <stdint.h>
#include <stddef.h>
typedef void (*mac_fn)(uint32_t *, const uint32_t *, const uint32_t *, const uint32_t *, uint32_t);
uint64_t bench(mac_fn f, const uint32_t *inputs, size_t n, unsigned rounds)
{
    uint64_t sum = 0;
    uint32_t out[16];
    for (unsigned r = 0; r < rounds; ++r)
        for (size_t i = 0; i < n; ++i)
        {
            const uint32_t *p = inputs + i * 13;
            f(out, p, p + 4, p + 8, p[12]);
            sum += out[(r + i) & 15];
        }
    return sum;
}
"""


def timings(lib, bench, subtract):
    groups = {name: [] for name in ("all", "none", "mixed")}
    for lanes in corpus(subtract):
        mask = sum(int(admission(*v, subtract)) << i for i, v in enumerate(lanes))
        name = "all" if mask == 15 else "none" if mask == 0 else "mixed"
        groups[name].append([v[f] for f in range(3) for v in lanes] +
                            [sum(v[3] << i for i, v in enumerate(lanes))])
    rows = []
    for name, data in groups.items():
        flat = [x for row in data for x in row]
        buf = (ctypes.c_uint32 * len(flat))(*flat)
        n, rounds = len(data), max(1, 200000 // len(data))
        samples, checks = {v: [] for v in ("baseline", "candidate")}, {}
        for variant in samples:
            bench(getattr(lib, variant), buf, n, 2)
        for i in range(7):
            order = ("baseline", "candidate") if i % 2 == 0 else ("candidate", "baseline")
            for variant in order:
                start = time.perf_counter_ns()
                checks[variant] = bench(getattr(lib, variant), buf, n, rounds)
                samples[variant].append((time.perf_counter_ns() - start) / (n * rounds))
        med = {v: statistics.median(s) for v, s in samples.items()}
        rows.append(dict(group=name, count=n, calls_per_repeat=n * rounds,
                         ns=med, ratio=med["candidate"] / med["baseline"],
                         samples=samples, checksums=checks))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", required=True, type=pathlib.Path,
                        help="actual emitted V9r1 combined EE LLVM IR")
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    raw = args.module.read_bytes()
    helpers = helper_closure(raw.decode())
    (out / "helpers.ll").write_text(helpers)
    (out / "timing.c").write_text(TIMING_C)
    run([clang, "-O3", "-shared", "-fPIC", out / "timing.c", "-o", out / "timing.so"])
    timer = ctypes.CDLL(str(out / "timing.so"))
    timer.bench.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32),
                            ctypes.c_size_t, ctypes.c_uint]
    timer.bench.restype = ctypes.c_uint64
    report = dict(module_sha256=hashlib.sha256(raw).hexdigest(),
                  helpers_sha256=hashlib.sha256(helpers.encode()).hexdigest(),
                  clang=run([clang, "--version"]), rows=[])
    for subtract, arch, opt in itertools.product((False, True), ("x86-64", "x86-64-v3"), (0, 3)):
        stem = out / f"{'msub' if subtract else 'madd'}-{arch}-O{opt}"
        ir, obj, library = (stem.with_suffix(ext) for ext in (".ll", ".o", ".so"))
        ir.write_text(helpers + mixed_helper(helpers) + candidate_wrappers(subtract))
        run([clang, "--target=x86_64-unknown-linux-gnu", "-march=" + arch,
             "-O" + str(opt), "-ffp-contract=off", "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
        run([clang, "-shared", obj, "-o", library])
        asm = run([objdump, "-d", "--no-show-raw-insn", obj])
        obj.with_suffix(".asm").write_text(asm)
        if re.search(r"\bv(?:f|fn)m(?:add|sub)", asm):
            raise RuntimeError("unexpected contraction")
        lib = ctypes.CDLL(str(library))
        result = qualify(lib, subtract)
        row = dict(subtract=subtract, arch=arch, opt=opt,
                   ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest(), **result)
        if opt == 3:
            row["timing"] = timings(lib, timer.bench, subtract)
        report["rows"].append(row)
        print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
