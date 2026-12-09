"""Separate entry and out-of-line helper costs in qualified MAC objects.

Static instruction counts include all decoded paths within each symbol;
they are not dynamic instruction counts or a measurement of guest code.
Timing is the median of the retained five rotated benchmark repetitions.
"""
import argparse
import collections
import json
import math
import pathlib
import re
import statistics

CASES = ("scalar_madd", "scalar_msub", "packed_madd", "packed_msub")
POLICIES = ("strict", "product", "native-separate", "native-fused", "native-guarded-before", "native-guarded")
SYMBOL = re.compile(r"^\s*[0-9a-fA-F]+\s+<([^>]+)>:\s*$")
INSN = re.compile(r"^\s*[0-9a-fA-F]+:[ \t]+([a-zA-Z][\w.]*)[ \t]*([^\n]*)")
METRICS = ("instructions", "conditional_branches", "jumps", "calls",
           "stack_reference_insns", "stack_memory_insns", "simd_register_insns",
           "scalar_fp_arithmetic", "packed_fp_arithmetic", "fused_fp_arithmetic")


def counts(instructions):
    result = dict.fromkeys(METRICS, 0)
    for mnemonic, operands in instructions:
        m = mnemonic.lower()
        result["instructions"] += 1
        result["conditional_branches"] += m.startswith("j") and not m.startswith("jmp")
        result["jumps"] += m.startswith("jmp")
        result["calls"] += m.startswith("call")
        result["stack_reference_insns"] += bool(re.search(r"\b[re](?:sp|bp)\b", operands))
        # AT&T and Intel addressing forms. An RBP reference is not proof of
        # a spill, and push/pop traffic is not explicit memory addressing.
        result["stack_memory_insns"] += bool(re.search(
            r"\([^)]*\b[re](?:sp|bp)\b[^)]*\)|\[[^]]*\b[re](?:sp|bp)\b[^]]*\]", operands))
        result["simd_register_insns"] += bool(re.search(r"\b[xyz]mm\d+\b", operands))
        result["scalar_fp_arithmetic"] += bool(re.fullmatch(r"v?(?:add|sub|mul|div|sqrt)s[sd]", m))
        result["packed_fp_arithmetic"] += bool(re.fullmatch(r"v?(?:add|sub|mul|div|sqrt)p[sd]", m))
        result["fused_fp_arithmetic"] += bool(re.match(r"v(?:f|fn)m(?:add|sub)", m))
    return result


def decode(text):
    symbols = collections.defaultdict(list)
    current = None
    for line in text.splitlines():
        symbol = SYMBOL.match(line)
        if symbol:
            current = symbol.group(1)
            if current in symbols:
                raise RuntimeError("duplicate assembly symbol " + current)
            symbols[current] = []
            continue
        insn = INSN.match(line)
        if insn:
            if current is None:
                raise RuntimeError("instruction outside assembly symbol")
            symbols[current].append(insn.groups())
    if not symbols.get("entry"):
        raise RuntimeError("entry symbol missing from retained assembly")
    return {name: counts(insns) for name, insns in symbols.items() if insns}


def read_timings(path):
    groups = collections.defaultdict(dict)
    for line in path.read_text().splitlines():
        row = json.loads(line)
        if row["case"] not in CASES:
            continue
        key = (row["case"], row["policy"], row["workload"], row["mode"])
        repeat = row["repeat"]
        if repeat in groups[key] or not math.isfinite(row["ns_per_call"]) or row["ns_per_call"] <= 0:
            raise RuntimeError("invalid or duplicate timing " + str(key))
        groups[key][repeat] = row
    expected = {(c, p, w, m) for c in CASES for p in POLICIES
                for w in ("normal", "mixed") for m in ("independent", "dependent")}
    if set(groups) != expected:
        raise RuntimeError("MAC timing coverage differs")
    medians = {}
    for key, repeats in groups.items():
        if set(repeats) != set(range(5)) or len({r["checksum"] for r in repeats.values()}) != 1:
            raise RuntimeError("incomplete or non-deterministic timing " + str(key))
        medians[key] = statistics.median(r["ns_per_call"] for r in repeats.values())
    return medians


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fma", type=pathlib.Path, required=True)
    parser.add_argument("--timing", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    info = json.loads((args.fma / "toolchain.json").read_text())
    if json.loads((args.timing / "toolchain.json").read_text()) != info:
        raise RuntimeError("timing and assembly toolchain identities differ")
    original = json.loads((args.fma / "results.json").read_text())
    prior = {(r["case"], r["policy"]): r for r in original}
    if len(original) != len(prior) or set(prior) != {(c, p) for c in CASES for p in POLICIES}:
        raise RuntimeError("MAC assembly qualification coverage differs")
    medians = read_timings(args.timing / "timings.jsonl")
    rows = []
    for case in CASES:
        for policy in POLICIES:
            symbols = decode((args.fma / case / (policy + ".asm")).read_text())
            total = {k: sum(v[k] for v in symbols.values()) for k in METRICS}
            for metric in ("instructions", "conditional_branches", "jumps", "calls",
                           "simd_register_insns", "stack_reference_insns"):
                if total[metric] != prior[case, policy][metric]:
                    raise RuntimeError(f"assembly accounting differs: {case}/{policy}/{metric}")
            if policy in ("native-guarded", "native-guarded-before"):
                if total["fused_fp_arithmetic"] or not total["calls"]:
                    raise RuntimeError("guarded MAC contraction or fallback boundary differs")
                if case.startswith("packed") and not total["packed_fp_arithmetic"]:
                    raise RuntimeError("packed native MAC scalarised")
            timing = []
            for workload in ("normal", "mixed"):
                for mode in ("independent", "dependent"):
                    ns = medians[case, policy, workload, mode]
                    baseline = medians[case, "product", workload, mode]
                    before = medians[case, "native-guarded-before", workload, mode]
                    timing.append(dict(workload=workload, mode=mode, median_ns=ns,
                                       product_median_ns=baseline,
                                       speedup_vs_product=baseline / ns,
                                       previous_guard_median_ns=before,
                                       speedup_vs_previous_guard=before / ns))
            rows.append(dict(case=case, policy=policy, text_bytes=prior[case, policy]["text_bytes"],
                             total=total, entry=symbols["entry"],
                             out_of_line={k: v for k, v in symbols.items() if k != "entry"},
                             timings=timing))
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output / "report.json").write_text(json.dumps(dict(
        toolchain=info, rows=rows), indent=2))
    for row in rows:
        if row["policy"] == "native-guarded":
            print(json.dumps(row, sort_keys=True))


if __name__ == "__main__":
    main()
