"""Compare live MAC and proven-dead MAC STATUS reductions exactly."""
import argparse
import ctypes
import json
import pathlib
import random

from compare_fmac_codegen import ROOT, object_metrics, recorded_tools, run


def reference():
    # Transcribe the production scalar lane/group assembly and sticky merge.
    lines = ["define internal { i32, i32 } @reference(<4 x i32> %bits, <4 x i1> %under, <4 x i1> %over, <4 x i32> %events, i32 %mask, i32 %old, i1 %live) alwaysinline {",
             "  %old_status = and i32 %old, 4080"]
    mac, status = "0", "%old_status"
    for lane in range(4):
        bit = 8 >> lane
        lines += [f"  %active_bits{lane} = and i32 %mask, {bit}",
                  f"  %active{lane} = icmp ne i32 %active_bits{lane}, 0",
                  f"  %v{lane} = extractelement <4 x i32> %bits, i32 {lane}",
                  f"  %exp{lane} = and i32 %v{lane}, 2139095040",
                  f"  %z{lane} = icmp eq i32 %exp{lane}, 0",
                  f"  %s{lane} = icmp slt i32 %v{lane}, 0",
                  f"  %u{lane} = extractelement <4 x i1> %under, i32 {lane}",
                  f"  %o{lane} = extractelement <4 x i1> %over, i32 {lane}",
                  f"  %e{lane} = extractelement <4 x i32> %events, i32 {lane}",
                  f"  %event{lane} = select i1 %active{lane}, i32 %e{lane}, i32 0",
                  f"  %status{lane} = or i32 {status}, %event{lane}"]
        status = f"%status{lane}"
        for group, name in enumerate("zsuo"):
            key = f"{lane}_{group}"
            lines += [f"  %valid{key} = and i1 %active{lane}, %{name}{lane}",
                      f"  %flag{key} = select i1 %valid{key}, i32 {bit << (4*group)}, i32 0",
                      f"  %mac{key} = or i32 {mac}, %flag{key}"]
            mac = f"%mac{key}"
    for group in range(4):
        lines += [f"  %g{group} = and i32 {mac}, {15 << (4*group)}",
                  f"  %any{group} = icmp ne i32 %g{group}, 0",
                  f"  %f{group} = select i1 %any{group}, i32 {(1<<group)|(1<<(group+6))}, i32 0",
                  f"  %st{group} = or i32 {status}, %f{group}"]
        status = f"%st{group}"
    lines += [f"  %out = select i1 %live, i32 {mac}, i32 0",
              "  %r0 = insertvalue { i32, i32 } zeroinitializer, i32 %out, 0",
              f"  %r1 = insertvalue {{ i32, i32 }} %r0, i32 {status}, 1",
              "  ret { i32, i32 } %r1", "}", ""]
    return "\n".join(lines)


def compile_case(candidate, live, directory, clang, objdump, flags):
    name = "candidate" if candidate else "reference"
    helper = "vu_flags_reduce" if candidate else "reference"
    if candidate:
        source = (ROOT / "src/llvm/ee_vu_flag_reduce_ir.h").read_text()
        marker = 'k_vu_flag_reduce_ir[] = R"IR('
        if source.count(marker) != 1:
            raise RuntimeError("flag helper differs")
        body = "declare i32 @llvm.vector.reduce.or.v4i32(<4 x i32>)\n"
        body += source.split(marker, 1)[1].split(')IR"', 1)[0]
    else:
        body = reference()
    ir = directory / (name + ".ll")
    ir.write_text(body + f"""
define i64 @probe(ptr %bp, ptr %ep, i32 %under, i32 %over, i32 %mask, i32 %old) {{
  %bits = load <4 x i32>, ptr %bp, align 4
  %events = load <4 x i32>, ptr %ep, align 4
  %ui = trunc i32 %under to i4
  %oi = trunc i32 %over to i4
  %u = bitcast i4 %ui to <4 x i1>
  %o = bitcast i4 %oi to <4 x i1>
  %r = call {{ i32, i32 }} @{helper}(<4 x i32> %bits, <4 x i1> %u, <4 x i1> %o, <4 x i32> %events, i32 %mask, i32 %old, i1 {"true" if live else "false"})
  %mac = extractvalue {{ i32, i32 }} %r, 0
  %status = extractvalue {{ i32, i32 }} %r, 1
  %m = zext i32 %mac to i64
  %s = zext i32 %status to i64
  %high = shl i64 %s, 32
  %packed = or i64 %m, %high
  ret i64 %packed
}}
""")
    obj = ir.with_suffix(".o")
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "--section-headers", obj])
    ir.with_suffix(".asm").write_text(asm)
    ir.with_suffix(".sections.txt").write_text(sections)
    lib = ir.with_suffix(".so")
    run([clang, *flags, "-shared", obj, "-o", lib])
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    ptr = ctypes.POINTER(ctypes.c_uint32)
    fn.argtypes = [ptr, ptr] + [ctypes.c_uint32] * 4
    fn.restype = ctypes.c_uint64
    return dll, fn, object_metrics(asm, sections)


def oracle(bits, events, under, over, mask, old):
    mac, status = 0, old & 4080
    for lane, word in enumerate(bits):
        bit = 8 >> lane
        if mask & bit:
            tests = (word & 0x7f800000 == 0, bool(word & 0x80000000),
                     bool(under & (1 << lane)), bool(over & (1 << lane)))
            for group, take in enumerate(tests):
                if take:
                    mac |= bit << (4*group)
                    status |= (1 << group) | (1 << (group+6))
            status |= events[lane]
    return mac, status


def samples(count):
    # Exhaust every combination of Z/S/U/O lane predicates at full mask,
    # then every mask on a directed set and mixed random raw values.
    for mac in range(65536):
        words = [(0 if mac & (1 << (3-lane)) else 0x3f800000) |
                 (0x80000000 if mac & (1 << (7-lane)) else 0)
                 for lane in range(4)]
        u = sum((1 << lane) for lane in range(4) if mac & (1 << (11-lane)))
        o = sum((1 << lane) for lane in range(4) if mac & (1 << (15-lane)))
        yield words, [64, 128, 256, 448], u, o, 15, 0xa55
    rng = random.Random(5900)
    edge = [0, 1, 0x807fffff, 0x80000000, 0x3f800000,
            0x7f800000, 0xffffffff]
    for mask in range(16):
        for i in range(count):
            words = [rng.choice(edge) if i % 2 else rng.getrandbits(32)
                     for _ in range(4)]
            yield words, [rng.randrange(8) << 6 for _ in range(4)], rng.randrange(16), rng.randrange(16), mask, rng.getrandbits(32)


def qualify(live, old_fn, new_fn, count):
    vec = ctypes.c_uint32 * 4
    tested = 0
    for bits, events, u, o, mask, old in samples(count):
        mac, status = oracle(bits, events, u, o, mask, old)
        want = (status << 32) | (mac if live else 0)
        args = (vec(*bits), vec(*events), u, o, mask, old)
        if old_fn(*args) != want or new_fn(*args) != want:
            raise RuntimeError(f"flag mismatch: live={live}, mask={mask}, mac={mac:04x}")
        tested += 1
    return tested


def production_metrics(fixture, directory, clang, objdump, flags, opt):
    rows = []
    for case, option in (("normal", ""), ("flags", ""),
                         ("branches", "--dead-mac"), ("branches", "--defer-mac")):
        label = case + option
        out = directory / ("production-" + label)
        out.mkdir()
        ir = out / "guest.ll"
        run([fixture, ir, case] + ([option] if option else []))
        source = ir.read_text(encoding="utf-8")
        guest = source.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
        actual = "call { i32, i32 } @vu_flags_reduce(" in guest
        if actual == (option == "--defer-mac"):
            raise RuntimeError(f"unexpected flag reduction selection: {label}")
        obj = out / "guest.o"
        run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
        asm = run([objdump, "-d", "--no-show-raw-insn", obj])
        sections = run([objdump, "--section-headers", obj])
        (out / "guest.asm").write_text(asm)
        (out / "guest.sections.txt").write_text(sections)
        rows.append(dict(case=label, host_opt=opt, metrics=object_metrics(asm, sections)))
    (directory / "production.json").write_text(json.dumps(rows, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--samples", type=int, default=1024)
    parser.add_argument("--fixture", type=pathlib.Path)
    args = parser.parse_args()
    info = json.loads((args.codegen / "toolchain.json").read_text())
    if info["target"] != "x86_64-unknown-linux-gnu":
        parser.error("native little-endian x86-64 Linux required")
    clang, _, objdump = recorded_tools(info)
    flags = ["--target=" + info["target"], "-march=" + info["march"], "-O" + info["opt"]]
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    rows = []
    for live in (True, False):
        directory = out / ("live" if live else "dead")
        directory.mkdir()
        ref, old, old_metrics = compile_case(False, live, directory, clang, objdump, flags)
        dll, new, new_metrics = compile_case(True, live, directory, clang, objdump, flags)
        row = dict(mac_live=live, reference=old_metrics, candidate=new_metrics,
                   tested=qualify(live, old, new, args.samples))
        rows.append(row)
        print(json.dumps(row, sort_keys=True))
    (out / "results.json").write_text(json.dumps(rows, indent=2))
    if args.fixture is not None:
        production_metrics(args.fixture.resolve(), out, clang, objdump,
                           flags, info["opt"])
    (out / "toolchain.json").write_text(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
