#!/usr/bin/env python3
"""Compare matched VU1 packages with synchronous or asynchronous retail replay."""
import argparse
import itertools
import json
import os
from pathlib import Path
import shutil
import statistics
import sys

from replay_ee_dedup_experiment import (
    read_json, record_count, replay_environment, run_one, sha, terminal_budget,
)
from replay_ee_graphics_sweep import aot_identity, validate_run


def package_identity(root, runner):
    receipt_path = root / "vu1-package-receipt.json"
    receipt = read_json(receipt_path)
    rows = receipt["programs"]
    names = [row["capture"] for row in rows]
    if not names or names != sorted(set(names)):
        raise ValueError("packaging inventory must contain unique, sorted captures")
    suffix = ".dll" if os.name == "nt" else ".so"
    extension = ".obj" if os.name == "nt" else ".o"
    individual = aot_identity(root / "individual")
    combined = aot_identity(root / "combined")
    expected = {Path(row["capture"]).stem + suffix: row["individual_library_sha256"]
                for row in rows}
    if individual != {"target": receipt["target"], "libraries": expected} or combined != {
            "target": receipt["target"],
            "libraries": {"vu1-aot" + suffix: receipt["combined_library_sha256"]}}:
        raise ValueError("VU1 shared libraries do not match the package receipt")
    for index, row in enumerate(rows):
        if sha(root / "static" / f"program_{index}{extension}") != row["object_sha256"]:
            raise ValueError("static VU1 object differs from the package receipt")
    for mode in ("individual", "combined"):
        if (root / mode / "vu1-profile-mode.txt").read_text().strip() != "off":
            raise ValueError("use an uninstrumented package set")
    return {
        "receipt_sha256": sha(receipt_path),
        "runner_sha256": sha(runner),
        "program_count": len(rows),
        "individual": individual,
        "combined": combined,
        "shared_library_bytes": {
            mode: sum((root / mode / name).stat().st_size for name in arm["libraries"])
            for mode, arm in (("individual", individual), ("combined", combined))
        },
        "runner_bytes": runner.stat().st_size,
    }


def startup_profile(stderr, expected_libraries, programs):
    prefix = "VU1 AOT startup: "
    with stderr.open(encoding="utf-8", errors="replace") as stream:
        rows = [json.loads(line[len(prefix):]) for line in stream if line.startswith(prefix)]
    if (len(rows) != 1 or rows[0]["libraries"] != expected_libraries or
            rows[0]["programs"] != programs):
        raise ValueError("VU1 startup profile inventory differs")
    return rows[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("runner", "elf", "disc", "ee-image",
                 "packages", "recording", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--max-dispatches", type=int, default=40000000)
    parser.add_argument("--timeout-seconds", type=int, default=600)
    parser.add_argument("--repeats", type=int, default=6,
                        help="1 for a correctness pilot, 6 for every mode ordering")
    workers = parser.add_mutually_exclusive_group()
    workers.add_argument("--async", dest="async_workers", action="store_true",
                         help="enable both VU1 and GS workers for every arm")
    workers.add_argument("--async-vu1", action="store_true", help="enable only the VU1 worker")
    workers.add_argument("--async-gs", action="store_true", help="enable only the GS worker")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--control-only", action="store_true",
                           help="repeat the individual-DLL arm to test replay stability")
    selection.add_argument("--mode", choices=("individual", "combined", "static"),
                           help="run only this packaging mode")
    args = parser.parse_args()
    for key, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, key, value.resolve())
    try:
        if args.repeats < 1 or not 1 <= args.max_dispatches <= 0xffffffff:
            raise ValueError("invalid repetitions or dispatch limit")
        if args.control_only and args.repeats < 2:
            raise ValueError("--control-only requires at least two repetitions")
        archive = Path(str(args.output) + ".zip")
        protected = (args.disc, args.ee_image, args.packages,
                     args.recording, args.runner, args.elf)
        if args.output.exists() or archive.exists() or any(
                path.is_relative_to(protected_path) or protected_path.is_relative_to(path)
                for path in (args.output, archive) for protected_path in protected):
            raise ValueError("use a fresh output directory outside protected inputs")
        polls = record_count(args.recording)
        env = replay_environment(Path(__file__).resolve().parents[1])
        async_vu1 = args.async_workers or args.async_vu1
        async_gs = args.async_workers or args.async_gs
        env.update(SDBZ_VU1_ASYNC=str(int(async_vu1)), SDBZ_GS_ASYNC=str(int(async_gs)),
                   SDBZ_RUNTIME_PROFILE="0",
                   SDBZ_PROFILE_PCS="0", SDBZ_REPORT_BOUNDARY_TIMING="0",
                   SDBZ_REPORT_HOTSPOTS="0", SDBZ_PAD0_REPLAY=str(args.recording))
        env.pop("SDBZ_VU1_AOT", None)
        input_paths = {"elf": args.elf, "ee_image": args.ee_image, "recording": args.recording}
        if env.get("SDBZ_MEMCARD"):
            input_paths["memcard"] = Path(env["SDBZ_MEMCARD"])
        inputs = {key: sha(path) for key, path in input_paths.items()}
        packages = package_identity(args.packages, args.runner)
        arms = {"individual": str(args.packages / "individual"),
                "combined": str(args.packages / "combined"), "static": "static"}
        selected_mode = "individual" if args.control_only else args.mode
        if selected_mode:
            arms = {selected_mode: arms[selected_mode]}
        libraries = {"individual": packages["program_count"], "combined": 1, "static": 0}
        orders = list(itertools.permutations(arms))
        runs = {name: [] for name in arms}
        result = {
            "schema": "vu1-packaging-async-v1" if async_vu1 or async_gs else "vu1-packaging-sync-v1",
            "inputs": inputs, "packages": packages,
            "environment": {key: value for key, value in sorted(env.items())
                            if key.startswith(("SDBZ_", "EE_WEBGPU_")) or key == "PS2_SCALE"},
            "control_only": args.control_only, "selected_mode": selected_mode,
            "recorded_polls": polls, "max_dispatches": args.max_dispatches,
            "orders": [], "runs": runs, "correctness_accepted": False, "error": None,
        }
        args.output.mkdir(parents=True)
        reference = args.output / f"{next(iter(arms))}-1"
        try:
            for repeat in range(args.repeats):
                order = orders[repeat % len(orders)]
                result["orders"].append(order)
                for mode in order:
                    directory = args.output / f"{mode}-{repeat + 1}"
                    print(f"VU1 packaging {mode} {repeat + 1}/{args.repeats}", flush=True)
                    run = run_one(args, args.ee_image, directory, dict(env, SDBZ_VU1_AOT=arms[mode]))
                    run["directory"] = directory.name
                    runs[mode].append(run)
                    if not terminal_budget(directory, args.max_dispatches):
                        raise ValueError(f"{directory.name} exited {run['returncode']} before terminal budget")
                    measured = read_json(directory / "report.json")["vu1_aot"]["programs"]
                    if measured != packages["program_count"]:
                        raise ValueError(f"{directory.name} registered {measured} programs")
                    run.update(validate_run(args, directory, reference, args.recording, polls, run))
                    run["startup"] = startup_profile(directory / "stderr.log", libraries[mode], measured)
            result["inputs_unchanged"] = (
                all(sha(path) == inputs[key] for key, path in input_paths.items()) and
                package_identity(args.packages, args.runner) == packages)
            if not result["inputs_unchanged"]:
                raise ValueError("packaging or replay inputs changed")
            result["whole_run_wall_seconds"] = {
                mode: {name: stat(run["wall_seconds"] for run in arm)
                       for name, stat in (("median", statistics.median),
                                          ("min", min), ("max", max))}
                for mode, arm in runs.items()
            }
            result["median_startup_ns"] = {
                mode: {field: statistics.median(run["startup"][field] for run in arm)
                       for field in ("load_ns", "symbol_lookup_ns", "registration_ns")}
                for mode, arm in runs.items()
            }
            result["correctness_accepted"] = True
        except (KeyError, OSError, ValueError) as error:
            result["error"] = str(error)
        finally:
            (args.output / "comparison.json").write_text(
                json.dumps(result, indent=2) + "\n", encoding="utf-8")
            print("VU1 packaging archive:", shutil.make_archive(str(args.output),
                                                                "zip", args.output), flush=True)
        if not result["correctness_accepted"]:
            raise ValueError(result["error"])
    except (KeyError, OSError, ValueError) as error:
        print(f"VU1 packaging refused: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
