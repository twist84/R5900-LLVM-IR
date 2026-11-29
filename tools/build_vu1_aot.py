#!/usr/bin/env python3
"""Compile captured VU1 programs into opt-in native libraries.

Unsupported captures remain interpreter-only. Existing libraries are not
deleted; the runtime checks exact microcode bytes before every native entry.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time


def instrument_mul_corrections(ir):
    counts = (
        "@vu_mul_profile_counts = internal global [3 x i64] zeroinitializer, align 8\n"
        "declare i4 @llvm.ctpop.i4(i4)\n")
    ir = ir.replace("define internal ", counts + "define internal ", 1)
    start = re.search(
        r"(?m)^define internal [^\n]* @vu_mul4\([^\n]*\) alwaysinline \{\nentry:\n",
        ir)
    if start is None:
        raise ValueError("generated VU1 IR is missing the expected vu_mul4 entry")
    call_counter = """  %vu_mul_profile_call_ptr = getelementptr inbounds [3 x i64], ptr @vu_mul_profile_counts, i64 0, i64 0
  %vu_mul_profile_call_old = load i64, ptr %vu_mul_profile_call_ptr, align 8
  %vu_mul_profile_call_new = add i64 %vu_mul_profile_call_old, 1
  store i64 %vu_mul_profile_call_new, ptr %vu_mul_profile_call_ptr, align 8
"""
    ir = ir[:start.end()] + call_counter + ir[start.end():]
    correct = re.search(r"(?m)^correct:\n", ir[start.start():])
    if correct is None:
        raise ValueError("generated VU1 IR is missing the vu_mul4 correction path")
    correct_offset = start.start() + correct.end()
    correction_counter = """  %vu_mul_profile_correct_ptr = getelementptr inbounds [3 x i64], ptr @vu_mul_profile_counts, i64 0, i64 1
  %vu_mul_profile_correct_old = load i64, ptr %vu_mul_profile_correct_ptr, align 8
  %vu_mul_profile_correct_new = add i64 %vu_mul_profile_correct_old, 1
  store i64 %vu_mul_profile_correct_new, ptr %vu_mul_profile_correct_ptr, align 8
  %vu_mul_profile_lane_count = call i4 @llvm.ctpop.i4(i4 %mask)
  %vu_mul_profile_lane_wide = zext i4 %vu_mul_profile_lane_count to i64
  %vu_mul_profile_lanes_ptr = getelementptr inbounds [3 x i64], ptr @vu_mul_profile_counts, i64 0, i64 2
  %vu_mul_profile_lanes_old = load i64, ptr %vu_mul_profile_lanes_ptr, align 8
  %vu_mul_profile_lanes_new = add i64 %vu_mul_profile_lanes_old, %vu_mul_profile_lane_wide
  store i64 %vu_mul_profile_lanes_new, ptr %vu_mul_profile_lanes_ptr, align 8
"""
    ir = ir[:correct_offset] + correction_counter + ir[correct_offset:]
    accessor = """
define dso_local dllexport void @ee_vu1_mul_profile(ptr %out) nounwind {
entry:
  %count_ptr = getelementptr inbounds [3 x i64], ptr @vu_mul_profile_counts, i64 0, i64 0
  %count = load i64, ptr %count_ptr, align 8
  store i64 %count, ptr %out, align 8
  %correction_ptr = getelementptr inbounds [3 x i64], ptr @vu_mul_profile_counts, i64 0, i64 1
  %corrections = load i64, ptr %correction_ptr, align 8
  %correction_out = getelementptr inbounds i64, ptr %out, i64 1
  store i64 %corrections, ptr %correction_out, align 8
  %lanes_ptr = getelementptr inbounds [3 x i64], ptr @vu_mul_profile_counts, i64 0, i64 2
  %lanes = load i64, ptr %lanes_ptr, align 8
  %lanes_out = getelementptr inbounds i64, ptr %out, i64 2
  store i64 %lanes, ptr %lanes_out, align 8
  ret void
}
"""
    info_export = re.search(r"(?m)^define dso_local dllexport ptr @ee_vu1_aot_info\(", ir)
    if info_export is None:
        ir += accessor
    else:
        ir = ir[:info_export.start()] + accessor + ir[info_export.start():]
    return ir


def build_library(clang, ir, library, opt, march):
    command = [clang, f"-O{opt}", "-shared", "-fuse-ld=lld",
               "-Wno-override-module", str(ir), "-o", str(library)]
    if march == "native":
        command.append("-march=native")
    if os.name == "nt":
        # Generated code can require __chkstk for register spills or other
        # large stack frames. Keep the Windows stack probes and link the
        # normal MSVC support libraries. /noentry still prevents CRT startup.
        command += ["-Wl,/noentry"]
    else:
        command += ["-fPIC"]
    subprocess.run(command, check=True)


PACKAGE_SYMBOLS = {
    "ee_vu1_aot_info": "ptr",
    "ee_vu1_aot_code": "ptr",
    "ee_vu1_program": "i32",
    "ee_vu1_mul_profile": "void",
}


def package_program(ir, index, profiled):
    names = [name for name in PACKAGE_SYMBOLS if name != "ee_vu1_mul_profile" or profiled]
    for name in names:
        ir, count = re.subn(r"@" + name + r"(?=\()", f"@{name}_{index}", ir)
        if count != 1:
            raise ValueError(f"expected one generated definition for {name}")
    ir = ir.replace("dso_local dllexport ", "dso_local hidden ")
    ir = re.sub(r"(?m)^@_fltused = [^\n]*\n", "", ir)
    if os.name != "nt":
        ir = re.sub(r"(?m)^define dso_local (?!hidden )", "define dso_local hidden ", ir)
    return ir


def table_ir(count, profiled, shared):
    lines = []
    rows = []
    for index in range(count):
        pointers = []
        for name, ret in PACKAGE_SYMBOLS.items():
            if name == "ee_vu1_mul_profile" and not profiled:
                pointers.append("ptr null")
                continue
            symbol = f"@{name}_{index}"
            # Only addresses are used here. The program ABI stays in the
            # generated object and the runtime's typed descriptor.
            lines.append(f"declare hidden {ret} {symbol}(...)")
            pointers.append(f"ptr {symbol}")
        rows.append("[4 x ptr] [" + ", ".join(pointers) + "]")
    lines += [
        f"@programs = private constant [{count} x [4 x ptr]] [",
        ",\n".join(rows),
        "]",
        f"@table = private constant {{i32, i32, ptr}} {{i32 1, i32 {count}, ptr @programs}}",
    ]
    if shared and os.name == "nt":
        lines.append("@_fltused = dso_local global i32 9875, align 4")
    linkage = " dllexport" if shared and os.name == "nt" else ""
    entry = "ee_vu1_aot_table_v1" if shared else "ee_vu1_aot_static_table_v1"
    lines.append(f"define dso_local{linkage} ptr @{entry}() {{ ret ptr @table }}")
    return "\n".join(lines) + "\n"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build_package_set(args, clang, recomp, captures, out, suffix):
    started = time.perf_counter()
    legacy = out / "individual"
    combined = out / "combined"
    static = out / "static"
    programs = out / "programs"
    for directory in (legacy, combined, static, programs):
        directory.mkdir(parents=True)
    flags = [f"-O{args.opt}", "-Wno-override-module"]
    if args.march == "native":
        flags.append("-march=native")
    if os.name != "nt":
        flags.append("-fPIC")
    shared_flags = ["-shared", "-fuse-ld=lld"]
    if os.name == "nt":
        shared_flags += ["-Wl,/noentry"]

    def compile_ir(ir, obj):
        subprocess.run([clang, *flags, "-c", str(ir), "-o", str(obj)], check=True)

    def link_shared(objects, library):
        # Keep large capture inventories within Windows command-line limits.
        response = library.with_suffix(".rsp")
        response.write_text("\n".join(f'"{path.as_posix()}"' for path in objects),
                            encoding="utf-8")
        subprocess.run([clang, *shared_flags, "@" + str(response),
                        "-o", str(library)], check=True)
        response.unlink()

    ext = ".obj" if os.name == "nt" else ".o"

    def build_one(item):
        index, capture = item
        capture_hash = digest(capture)
        start = int(capture.stem.split("-", 1)[0], 16)
        ir = programs / (capture.stem + ".ll")
        subprocess.run([str(recomp.resolve()), str(capture.resolve()), hex(start), str(ir)],
                       check=True)
        if digest(capture) != capture_hash:
            raise ValueError(f"capture changed during compilation: {capture.name}")
        source = ir.read_text(encoding="utf-8")
        if args.profile_mul_corrections:
            source = instrument_mul_corrections(source)
            ir.write_text(source, encoding="utf-8")
        distinct_ir = programs / f"program_{index}.ll"
        distinct_ir.write_text(package_program(source, index, args.profile_mul_corrections),
                               encoding="utf-8")
        obj = static / f"program_{index}{ext}"
        compile_ir(distinct_ir, obj)
        legacy_obj = programs / f"individual_{index}{ext}"
        compile_ir(ir, legacy_obj)
        library = legacy / (capture.stem + suffix)
        link_shared([legacy_obj], library)
        return obj, {
            "capture": capture.name, "capture_sha256": capture_hash, "entry_pc": start,
            "ir_sha256": digest(ir), "packaged_ir_sha256": digest(distinct_ir),
            "object_sha256": digest(obj), "individual_object_sha256": digest(legacy_obj),
            "individual_library_sha256": digest(library),
        }

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(build_one, enumerate(captures)))
    objects, inventory = zip(*results)
    for directory, shared in ((combined, True), (static, False)):
        ir = directory / "table.ll"
        ir.write_text(table_ir(len(inventory), args.profile_mul_corrections, shared),
                      encoding="utf-8")
        compile_ir(ir, directory / ("table" + ext))
    library = combined / ("vu1-aot" + suffix)
    link_shared([combined / ("table" + ext), *objects], library)
    manifest = static / "vu1-objects.cmake"
    object_lines = [f'    "${{CMAKE_CURRENT_LIST_DIR}}/{obj.name}"' for obj in objects]
    manifest.write_text("\n".join([
        "set(EE_VU1_AOT_OBJECTS", f'    "${{CMAKE_CURRENT_LIST_DIR}}/table{ext}"',
        *object_lines, ")", "",
    ]), encoding="utf-8")
    for directory in (legacy, combined):
        (directory / "vu1-build-target.txt").write_text(args.march + "\n", encoding="utf-8")
        (directory / "vu1-profile-mode.txt").write_text(
            ("mul-corrections" if args.profile_mul_corrections else "off") + "\n",
            encoding="utf-8")
    (out / "vu1-package-receipt.json").write_text(json.dumps({
        "compiler": subprocess.check_output([clang, "--version"], text=True),
        "compiler_flags": flags, "shared_linker_flags": shared_flags,
        "target": args.march, "programs": inventory,
        "combined_library_sha256": digest(library),
        "build_seconds": time.perf_counter() - started,
    }, indent=2) + "\n", encoding="utf-8")
    print(f"VU1 AOT packaging set: {len(inventory)} programs in {out}", flush=True)
    return 0


def matching_captures(capture_dir, baseline, suffix, march):
    target = (baseline / "vu1-build-target.txt").read_text(encoding="utf-8").strip()
    if target != march:
        raise ValueError(f"baseline target {target!r} differs from requested target {march!r}")
    names = sorted(path.stem for path in baseline.glob("*" + suffix))
    if not names:
        raise ValueError("baseline VU1 library inventory is empty")
    captures = [capture_dir / (name + ".bin") for name in names]
    missing = [path.name for path in captures if not path.is_file()]
    if missing:
        raise ValueError(f"missing baseline capture files: {missing}")
    return captures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--capture", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--opt", choices=("0", "1", "2", "3"), default="3")
    parser.add_argument("--march", choices=("generic", "native"), default="generic",
                        help="native tunes for this host only; use a separate output directory")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--match-inventory", type=Path,
                        help="rebuild exactly the captures represented in the baseline library directory; requires fresh output")
    parser.add_argument("--profile-mul-corrections", action="store_true",
                        help="instrument vector FMAC multiply and exact-correction counts in this separate diagnostic inventory")
    parser.add_argument("--package-set", action="store_true",
                        help="build matched individual, static and combined configurations")
    args = parser.parse_args()
    suffix = ".dll" if os.name == "nt" else ".so"
    executable = "vu1_recomp.exe" if os.name == "nt" else "vu1_recomp"
    recomp = args.build_dir / executable
    if not recomp.is_file():
        recomp = args.build_dir / "Release" / executable
    clang = shutil.which("clang")
    if clang is None and os.name == "nt":
        candidate = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "LLVM/bin/clang.exe"
        if candidate.is_file():
            clang = str(candidate)
    if clang is None or not recomp.is_file():
        parser.error("clang and the built vu1_recomp executable are required")
    out = args.out.resolve()
    if args.match_inventory is not None:
        baseline = args.match_inventory.resolve()
        if out == baseline or (out.exists() and any(out.iterdir())):
            parser.error("--match-inventory requires a fresh output directory")
        try:
            captures = matching_captures(args.capture, baseline, suffix, args.march)
        except (OSError, ValueError) as error:
            parser.error(str(error))
        print(f"Matched baseline VU1 inventory: {len(captures)} captures", flush=True)
    else:
        captures = sorted(args.capture.glob("*.bin"))
    if not captures:
        parser.error("no captured VU1 programs")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.package_set:
        if args.match_inventory is None:
            parser.error("--package-set requires --match-inventory")
        try:
            return build_package_set(args, clang, recomp, captures, out, suffix)
        except (OSError, ValueError, subprocess.CalledProcessError) as error:
            parser.error(str(error))
    out.mkdir(parents=True, exist_ok=True)

    # A target-specific library can execute unsupported instructions on a
    # different host. Never mix portable and tuned libraries in one set.
    target_marker = out / "vu1-build-target.txt"
    if target_marker.exists():
        if target_marker.read_text(encoding="utf-8").strip() != args.march:
            parser.error("VU1 target changed; use a separate output directory")
    elif args.march == "native" and any(out.glob("*" + suffix)):
        parser.error("unidentified existing libraries; use a fresh native output directory")
    target_marker.write_text(args.march + "\n", encoding="utf-8")
    profile_marker = out / "vu1-profile-mode.txt"
    profile_mode = "mul-corrections" if args.profile_mul_corrections else "off"
    if (args.profile_mul_corrections and not profile_marker.exists() and
            any(out.glob("*" + suffix))):
        parser.error("profiled VU1 libraries require a fresh output directory")
    if profile_marker.exists() and profile_marker.read_text(encoding="utf-8").strip() != profile_mode:
        parser.error("VU1 profile mode changed; use a separate output directory")
    profile_marker.write_text(profile_mode + "\n", encoding="utf-8")
    print(f"VU1 AOT target: {args.march}", flush=True)

    def build_one(capture):
        start = int(capture.stem.split("-", 1)[0], 16)
        with tempfile.TemporaryDirectory(prefix="vu1-", dir=out) as directory:
            ir = Path(directory) / "program.ll"
            result = subprocess.run([str(recomp.resolve()), str(capture.resolve()),
                                     hex(start), str(ir)],
                                    capture_output=True, text=True)
            if result.returncode == 3:
                return False
            result.check_returncode()
            if args.profile_mul_corrections:
                ir.write_text(instrument_mul_corrections(ir.read_text(encoding="utf-8")),
                              encoding="utf-8")
            library = Path(directory) / ("program" + suffix)
            build_library(clang, ir, library, args.opt, args.march)
            library.replace(out / (capture.stem + suffix))
            return True

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(build_one, captures))
    print(f"VU1 AOT: {sum(results)}/{len(results)} captures compiled; "
          f"{len(results) - sum(results)} interpreter-only")
    if args.match_inventory is not None and not all(results):
        missing = [capture.name for capture, ok in zip(captures, results) if not ok]
        parser.error(f"baseline captures no longer compile: {missing}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
