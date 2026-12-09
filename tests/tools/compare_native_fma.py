"""Compare native MAC candidates, including the selected production guard."""
import argparse
import ctypes
import json
import pathlib
import random
import re
from compare_fmac_codegen import ROOT, run, object_metrics, wrapper, recorded_tools
from compare_native_add import shape, constant

def candidate(helpers, lanes, subtract, fused):
    word, flag, fp = shape(lanes)
    c = lambda n: constant(n, lanes)
    agg = "{ " + ", ".join((word, flag, flag, word)) + " }"
    helper = "vu_fmac" if lanes == 1 else "vu_fmac4"
    suffix = "f32" if lanes == 1 else "v4f32"
    decl = f"declare {fp} @llvm.fma.{suffix}({fp}, {fp}, {fp})\n"
    lines = [f"define internal {agg} @candidate({word} %acc, {word} %a, {word} %b) alwaysinline {{", "entry:"]
    # Conservative exponent bounds guarantee normal products and normal
    # nonzero cancellation results; zero payloads are explicitly flushed.
    for name in ("acc", "a", "b"):
        lines += [f"  %{name}e = and {word} %{name}, {c(0x7f800000)}",
                  f"  %{name}delta = sub {word} %{name}e, {c(100 << 23)}",
                  f"  %{name}normal = icmp ule {word} %{name}delta, {c(54 << 23)}",
                  f"  %{name}zero = icmp eq {word} %{name}e, zeroinitializer",
                  f"  %{name}ok = or {flag} %{name}normal, %{name}zero"]
    lines += [f"  %abok = and {flag} %aok, %bok",
              f"  %ok = and {flag} %abok, %accok"]
    if lanes == 4:
        lines += ["  %mask = bitcast <4 x i1> %ok to i4", "  %all = icmp eq i4 %mask, 15"]
    else:
        lines += ["  %all = or i1 %ok, false"]
    lines += ["  br i1 %all, label %native, label %fallback", "native:"]
    for name in ("acc", "a", "b"):
        lines += [f"  %{name}sign = and {word} %{name}, {c(-2147483648)}",
                  f"  %{name}bits = select {flag} %{name}zero, {word} %{name}sign, {word} %{name}",
                  f"  %{name}fp = bitcast {word} %{name}bits to {fp}"]
    if fused:
        lhs = "%afp"
        if subtract:
            lines += [f"  %neg = fneg {fp} %afp"]
            lhs = "%neg"
        lines += [f"  %sum = call {fp} @llvm.fma.{suffix}({fp} {lhs}, {fp} %bfp, {fp} %accfp)"]
    else:
        lines += [f"  %product = fmul {fp} %afp, %bfp",
                  f"  %sum = {'fsub' if subtract else 'fadd'} {fp} %accfp, %product"]
    lines += [f"  %bits = bitcast {fp} %sum to {word}",
              f"  %r = insertvalue {agg} zeroinitializer, {word} %bits, 0",
              f"  ret {agg} %r", "fallback:",
              f"  %strict = call {agg} @{helper}(i32 {4 if subtract else 3}, {word} %acc, {word} %a, {word} %b, {flag} {'false' if lanes == 1 else 'zeroinitializer'})",
              f"  ret {agg} %strict", "}", ""]
    return helpers + decl + "\n".join(lines)

def production_guard(helpers, lanes):
    source = (ROOT / "src/llvm/ee_native_mac_ir.h").read_text()
    names = ("k_native_mac_scalar_ir", "k_native_vu_mac_ir") if lanes == 1 else (
        "k_native_mac_packed_ir", "k_native_vu_mac4_ir")
    helper = "vu_fmac" if lanes == 1 else "vu_fmac4"
    old = "@" + helper + "("
    if helpers.count(old) != 1:
        raise RuntimeError("unexpected prior MAC helper definition")
    helpers = helpers.replace(old, "@" + helper + "_prior(", 1)
    for name in names:
        marker = name + '[] = R"IR('
        if source.count(marker) != 1:
            raise RuntimeError("production MAC helper definition differs")
        helpers += source.split(marker, 1)[1].split(')IR"', 1)[0]
    return helpers


def restore_previous_cancellation(helpers, lanes):
    # Recreate the accepted v5 distance predicate only. Everything else,
    # including fallback and result assembly, comes from current production.
    word, flag, _ = shape(lanes)
    c = lambda n: constant(n, lanes)
    new = (f"  %delta = sub {word} %pe, %acce\n"
           f"  %biased = add {word} %delta, {c(8388608)}\n"
           f"  %near = icmp ule {word} %biased, {c(16777216)}")
    old = (f"  %higher = icmp uge {word} %pe, %acce\n"
           f"  %d1 = sub {word} %pe, %acce\n"
           f"  %d2 = sub {word} %acce, %pe\n"
           f"  %distance = select {flag} %higher, {word} %d1, {word} %d2\n"
           f"  %near = icmp ule {word} %distance, {c(8388608)}")
    if helpers.count(new) != 1:
        raise RuntimeError("production cancellation interval differs")
    return helpers.replace(new, old, 1)


def qualify_exponent_interval():
    for pe in range(256):
        for acce in range(256):
            delta = (pe - acce) << 23
            previous = abs(delta) <= (1 << 23)
            current = ((delta + (1 << 23)) & 0xffffffff) <= (2 << 23)
            if previous != current:
                raise RuntimeError("cancellation exponent interval differs")
    return 256 * 256


def admission_probe(lanes, subtract):
    word, _, _ = shape(lanes)
    helper = "native_mac_try" if lanes == 1 else "native_mac_try4"
    aggregate = "{ " + word + ", i1 }"
    boolean = "true" if subtract else "false"
    return f"""
define i32 @admission(ptr %accp, ptr %ap, ptr %bp) {{
  %acc = load {word}, ptr %accp, align 4
  %a = load {word}, ptr %ap, align 4
  %b = load {word}, ptr %bp, align 4
  %r = call {aggregate} @{helper}({word} %acc, {word} %a, {word} %b, i1 {boolean}, i1 false)
  %ok = extractvalue {aggregate} %r, 1
  %result = zext i1 %ok to i32
  ret i32 %result
}}
"""


def adapter(lanes, subtract, native, latched=False):
    kind = "scalar" if lanes == 1 else "packed"
    src = wrapper(kind, 4 if subtract else 3)
    word, flag, _ = shape(lanes)
    if native:
        old = f"@{'vu_fmac' if lanes == 1 else 'vu_fmac4'}(i32 {4 if subtract else 3}, {word} %acc, {word} %a, {word} %b, {flag} {'false' if lanes == 1 else 'zeroinitializer'})"
        if old not in src:
            raise RuntimeError("unexpected wrapper")
        src = src.replace(old, f"@candidate({word} %acc, {word} %a, {word} %b)")
    if latched:
        old = "i1 false)" if lanes == 1 else "<4 x i1> zeroinitializer)"
        new = "i1 true)" if lanes == 1 else "<4 x i1> <i1 true, i1 false, i1 false, i1 false>)"
        if src.count(old) != 1:
            raise RuntimeError("latch test call differs")
        src = src.replace(old, new, 1)
    src = src.replace("define void @probe(", "define internal void @probe(", 1)
    result = src + f"""
define void @entry(ptr %out, ptr %accp, ptr %ap, ptr %bp) {{
  %acc = load {word}, ptr %accp, align 4
  %a = load {word}, ptr %ap, align 4
  %b = load {word}, ptr %bp, align 4
  call void @probe(ptr %out, {word} %acc, {word} %a, {word} %b)
  ret void
}}
"""
    if latched:
        result = result.replace("@probe(", "@probe_latched(").replace("@entry(", "@entry_latched(")
    return result

def compile_case(root, out, case, lanes, subtract, policy, clang, objdump, flags):
    helpers = (root / ("approximate" if policy in ("product", "native-guarded", "native-guarded-before") else "strict") /
               (case + ".ll")).read_text().split("define void @probe(", 1)[0]
    native = policy in ("native-separate", "native-fused")
    if native:
        helpers = candidate(helpers, lanes, subtract, policy == "native-fused")
    elif policy in ("native-guarded", "native-guarded-before"):
        helpers = production_guard(helpers, lanes)
        if policy == "native-guarded-before":
            helpers = restore_previous_cancellation(helpers, lanes)
    ir = out / (policy + ".ll")
    ir.write_text(helpers + adapter(lanes, subtract, native))
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    if policy == "native-fused" and not re.search(r"\bvfn?madd|\bvfm?sub", asm):
        raise RuntimeError("FMA instruction missing")
    if policy in ("native-separate", "native-guarded", "native-guarded-before") and re.search(r"\bvfn?madd|\bvfm?sub", asm):
        raise RuntimeError("unexpected contraction")
    so = ir.with_suffix(".so")
    link_obj = obj
    if policy in ("product", "native-guarded", "native-guarded-before"):
        qualification = out / (policy + "-qualification.ll")
        extra = adapter(lanes, subtract, False, latched=True)
        if policy in ("native-guarded", "native-guarded-before"):
            extra += admission_probe(lanes, subtract)
        qualification.write_text(ir.read_text() + extra)
        link_obj = qualification.with_suffix(".o")
        run([clang, *flags, "-fPIC", "-x", "ir", "-c", qualification, "-o", link_obj])
    run([clang, *flags, "-shared", link_obj, "-o", so])
    lib = ctypes.CDLL(str(so))
    func = lib.entry
    func.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 4
    func.restype = None
    return lib, func, object_metrics(asm, sections)

def eligible(x):
    exp = (x >> 23) & 255
    return exp == 0 or 100 <= exp <= 154

def qualify(compiled, lanes, count, subtract):
    rng = random.Random(5900)
    words = ctypes.c_uint32 * lanes
    outputs = ctypes.c_uint32 * (lanes * 4)
    stats = {p: dict(tested=0, eligible_calls=0, changed=0, flags_changed=0,
                     sign_changed=0, cancellation_changed=0, max_encoding_steps=0)
             for p in compiled if p != "strict"}
    guarded = compiled["native-guarded"][0]
    before = compiled["native-guarded-before"][0]
    for dll in (guarded, before):
        dll.admission.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 3
        dll.admission.restype = ctypes.c_uint32
    for policy in ("product", "native-guarded", "native-guarded-before"):
        latched = compiled[policy][0].entry_latched
        latched.argtypes = [ctypes.POINTER(ctypes.c_uint32)] * 4
        latched.restype = None
    guarded_stats = stats["native-guarded"]
    for name in ("native-guarded", "native-guarded-before"):
        stats[name].update(fallback_calls=0, latch_checks=0, max_admitted_product_steps=0,
                           equivalent_calls=0)
    for i in range(count):
        values = [[rng.getrandbits(32) for _ in range(lanes)] for _ in range(3)]
        if i % 4:
            values = [[(x & 0x807fffff) | (rng.randrange(100, 155) << 23)
                       for x in v] for v in values]
        if i % 4 == 2:
            # Directed cancellation: product equals a (b=1).
            values[2] = [0x3f800000] * lanes
            values[0] = [x ^ (0 if subtract else 0x80000000) for x in values[1]]
        if i % 4 == 3:
            values[0][0] = rng.choice([0, 1, 0x80000000, 0x807fffff])
        args = [words(*v) for v in values]
        strict = outputs()
        compiled["strict"][1](strict, *args)
        admitted = all(eligible(x) for v in values for x in v)
        guard_admitted = bool(guarded.admission(*args))
        if guard_admitted != bool(before.admission(*args)):
            raise RuntimeError("cancellation guard admission changed")
        before_result, after_result = outputs(), outputs()
        compiled["native-guarded-before"][1](before_result, *args)
        compiled["native-guarded"][1](after_result, *args)
        if list(before_result) != list(after_result):
            raise RuntimeError("cancellation guard result changed")
        for name in ("native-guarded", "native-guarded-before"):
            stats[name]["equivalent_calls"] += 1
        if guard_admitted and not admitted:
            raise RuntimeError("guard admitted an invalid exponent")
        prior = outputs()
        compiled["product"][1](prior, *args)
        if i % 16 == 0:
            old_latched, new_latched = outputs(), outputs()
            compiled["product"][0].entry_latched(old_latched, *args)
            for name in ("native-guarded", "native-guarded-before"):
                compiled[name][0].entry_latched(new_latched, *args)
                if list(old_latched) != list(new_latched):
                    raise RuntimeError("latched MAC fallback differs")
                stats[name]["latch_checks"] += 1
        for p, row in stats.items():
            result = outputs()
            compiled[p][1](result, *args)
            if p in ("native-guarded", "native-guarded-before"):
                if not guard_admitted:
                    row["fallback_calls"] += 1
                    if list(result) != list(prior):
                        raise RuntimeError("prior product-policy MAC fallback differs")
                else:
                    for lane in range(lanes):
                        old, new = prior[lane], result[lane]
                        delta = abs((old & 0x7fffffff) - (new & 0x7fffffff))
                        row["max_admitted_product_steps"] = max(row["max_admitted_product_steps"], delta)
                        if (delta > 8 or ((old ^ new) & 0x80000000) or
                                ((old & 0x7fffffff) == 0) != ((new & 0x7fffffff) == 0) or
                                any(prior[f * lanes + lane] != result[f * lanes + lane] for f in (1, 2, 3))):
                            raise RuntimeError(f"admitted MAC differs from product policy: {old:08x} -> {new:08x}")
            elif p.startswith("native") and not admitted and list(result) != list(strict):
                raise RuntimeError("strict fallback changed")
            row["eligible_calls"] += guard_admitted if p in ("native-guarded", "native-guarded-before") else admitted
            for lane in range(lanes):
                a, b = strict[lane], result[lane]
                row["tested"] += 1
                row["changed"] += a != b
                row["sign_changed"] += (a >> 31) != (b >> 31)
                flag_diff = any(strict[f * lanes + lane] != result[f * lanes + lane]
                                for f in (1, 2, 3))
                row["flags_changed"] += flag_diff
                x, y = a & 0x7fffffff, b & 0x7fffffff
                row["cancellation_changed"] += (x == 0) != (y == 0)
                row["max_encoding_steps"] = max(row["max_encoding_steps"], abs(x-y))
                if p in ("native-separate", "native-fused") and admitted and flag_diff:
                    raise RuntimeError("admitted native flags changed")
    if not guarded_stats["eligible_calls"] or not guarded_stats["fallback_calls"]:
        raise RuntimeError("production MAC admission and fallback must both be exercised")
    return stats

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=32768)
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    clang, _, objdump = recorded_tools(info)
    if info["target"] != "x86_64-unknown-linux-gnu" or info["march"] != "x86-64-v3":
        parser.error("requires x86-64-v3 Linux")
    if not 1024 <= args.samples <= 1000000:
        parser.error("invalid sample count")
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"], "-ffp-contract=off"]
    args.output.mkdir(parents=True, exist_ok=False)
    rows = []
    print(f"Exhaustive cancellation exponent pairs: {qualify_exponent_interval()}")
    for lanes in (1, 4):
        for subtract in (False, True):
            case = ("scalar" if lanes == 1 else "packed") + ("_msub" if subtract else "_madd")
            out = args.output / case
            out.mkdir()
            compiled = {p: compile_case(args.codegen, out, case, lanes, subtract, p, clang, objdump, flags)
                        for p in ("strict", "product", "native-separate", "native-fused", "native-guarded-before", "native-guarded")}
            stats = qualify(compiled, lanes, args.samples, subtract)
            for p, (_, _, metrics) in compiled.items():
                row = dict(case=case, policy=p, **metrics, **stats.get(p, {}))
                rows.append(row)
                print(json.dumps(row, sort_keys=True))
    (args.output / "results.json").write_text(json.dumps(rows, indent=2))
    (args.output / "toolchain.json").write_text(json.dumps(info, indent=2))

if __name__ == "__main__":
    main()
