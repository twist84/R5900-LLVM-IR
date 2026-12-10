"""Reduce matched native FMAC-region evidence; never enable a production policy."""
import argparse
import json
import math
import pathlib
import statistics


LENGTHS = (2, 4, 8, 16, 32)
ARMS = ("indirect", "direct")
ARCHES = ("x86-64", "x86-64-v3")
COST_FIELDS = ("text_bytes", "instructions", "conditional_branches",
               "jumps", "calls", "stack_reference_insns")


def break_even(admitted_delta, refused_delta, admission_cost):
    """Strict improvement requires p*A+(1-p)*R+cost < 0."""
    a = admitted_delta + admission_cost
    r = refused_delta + admission_cost
    if a < 0 and r < 0:
        return {"kind": "all", "fraction": 0.0}
    if a >= 0 and r >= 0:
        return {"kind": "none", "fraction": None}
    if a < r:
        return {"kind": "above", "fraction": r / (r - a)}
    return {"kind": "below", "fraction": -r / (a - r)}


def summarize_path(samples, admission_costs):
    admitted = [row[0] for row in samples]
    refused = [row[1] for row in samples]
    a = statistics.median(admitted)
    r = statistics.median(refused)
    return dict(
        median_admitted_delta_ns=a,
        median_refused_delta_ns=r,
        admitted_faster_rounds=sum(x < 0 for x in admitted),
        refused_faster_rounds=sum(x < 0 for x in refused),
        admitted_delta_range_ns=[min(admitted), max(admitted)],
        refused_delta_range_ns=[min(refused), max(refused)],
        maximum_extra_cost_if_all_admitted_ns=max(0.0, -a),
        scenarios=[dict(extra_admission_ns=cost, **break_even(a, r, cost))
                   for cost in admission_costs],
    )


def require_integer(value, name, minimum=0):
    if type(value) is not int or value < minimum:
        raise ValueError(f"invalid {name}: {value!r}")
    return value


def reduce_evidence(timing, qualification, admission_costs=(0.0, 2.0, 5.0, 10.0, 20.0)):
    if any(not math.isfinite(cost) or cost < 0 for cost in admission_costs):
        raise ValueError("extra admission cost must be finite and nonnegative")
    expected_counts = {"admitted": 80, "refused": 2720, "establish_failed": 200}
    if (qualification["comparisons"] != expected_counts or
            qualification["direct_comparisons"] != expected_counts or
            qualification["invalid_offer_checks"] != 40 or qualification["total"] != 6040):
        raise ValueError("incomplete differential qualification")
    if timing["native_count_checks"] != 50 or timing["timed_samples"] != 350:
        raise ValueError("incomplete timing qualification")
    rows = {}
    for row in timing["rows"]:
        key = (row["length"], row["opt"])
        if key in rows:
            raise ValueError(f"duplicate timing row {key}")
        rows[key] = row
    if set(rows) != {(n, opt) for n in LENGTHS for opt in (0, 3)}:
        raise ValueError("missing or unexpected timing rows")
    metrics = {}
    for row in qualification["metrics"]:
        key = (row["length"], row["opt"], row["target"])
        if key in metrics:
            raise ValueError(f"duplicate size row {key}")
        metrics[key] = row
    if set(metrics) != {(n, opt, arch) for n in (2, 8, 32)
                        for opt in (0, 3) for arch in ARCHES}:
        raise ValueError("missing or unexpected size rows")
    report = []
    keys = {"baseline", "indirect_admitted", "indirect_refused",
            "direct_admitted", "direct_refused"}
    for (length, opt), row in sorted(rows.items()):
        iterations = require_integer(row["iterations"], "iterations", 1)
        if iterations != max(1024, 32768 // length) or row["warmup"] != 128:
            raise ValueError("unmatched work configuration")
        if len(row["rounds"]) != 7 or row["count_checks"] != 5:
            raise ValueError("incomplete row")
        trials = set()
        deltas = {arm: [] for arm in ARMS}
        for sample in row["rounds"]:
            trial = require_integer(sample["trial"], "trial")
            if trial in trials:
                raise ValueError("duplicate paired trial")
            trials.add(trial)
            times = sample["elapsed_ns"]
            if set(times) != keys or len(sample["order"]) != 5 or set(sample["order"]) != keys:
                raise ValueError("unmatched timing arms")
            for name, value in times.items():
                require_integer(value, name, 1)
            baseline = times["baseline"]
            for arm in ARMS:
                deltas[arm].append((
                    (times[arm + "_admitted"] - baseline) / iterations,
                    (times[arm + "_refused"] - baseline) / iterations,
                ))
        if trials != set(range(7)):
            raise ValueError("unexpected trial identifiers")
        arms = {}
        for arm in ARMS:
            result = summarize_path(deltas[arm], admission_costs)
            result["size_deltas"] = {}
            for arch in ARCHES:
                metric = metrics.get((length, opt, arch))
                if metric is None:
                    continue
                before, after = metric["before"], metric["after" if arm == "indirect" else "direct"]
                result["size_deltas"][arch] = {
                    name: require_integer(after[name], name) -
                    require_integer(before[name], name) for name in COST_FIELDS
                }
            arms[arm] = result
        report.append(dict(length=length, opt=opt, arms=arms))
    return dict(
        rows=report, admission_cost_scenarios_ns=list(admission_costs),
        model="median paired deltas; fixed additional admission cost per attempted region",
        scope="synthetic quiet callback; no production grant computation or retail workload",
        production_admitted=False,
        limitations=[
            "Thresholds are conditional scenarios, not measured admission frequencies.",
            "Strict inequality excludes exact break-even; all/none/below are explicit.",
            "No size extrapolation for lengths 4 or 16; JIT timing and AOT size are distinct.",
            "No additive whole-game speedup estimate or automatic enablement.",
        ],
    )


def self_test():
    cases = [
        ((-10, 5, 0), ("above", 1 / 3)),
        ((-10, 5, 5), ("above", 2 / 3)),
        ((-10, 5, 10), ("none", None)),
        ((-10, -1, 0), ("all", 0.0)),
        ((5, -5, 0), ("below", 0.5)),
        ((0, 0, 0), ("none", None)),
        ((-10, 0, 0), ("above", 0.0)),
        ((0, -10, 0), ("below", 1.0)),
    ]
    for args, expected in cases:
        got = break_even(*args)
        assert (got["kind"], got["fraction"]) == expected, (args, got)
    result = summarize_path([(-10, 5), (-20, 9), (90, -2)], (0.0, 5.0))
    assert result["median_admitted_delta_ns"] == -10
    assert result["median_refused_delta_ns"] == 5
    assert result["admitted_faster_rounds"] == 2
    assert result["refused_faster_rounds"] == 1


def write_profitability(root):
    self_test()
    timing = json.loads((root / "timing.json").read_text())
    qualification = json.loads((root / "results.json").read_text())
    report = reduce_evidence(timing, qualification)
    (root / "profitability.json").write_text(json.dumps(report, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifact", type=pathlib.Path, nargs="?")
    args = parser.parse_args()
    self_test()
    if args.artifact is not None:
        write_profitability(args.artifact)
    else:
        print("COP2 profitability reducer self-test passed")
