"""Development-only projected FMAC STATUS experiment, not a runtime pilot."""
import argparse
import ctypes
import hashlib
import json
import pathlib

from compare_fmac_codegen import ROOT, discover_tools, object_metrics, run
from compare_vu_flag_reduce import oracle, samples
from qualify_vu1_residency import symbol_bytes

# A caller must prove MAC and the low FMAC current nibble dead.
# The projection still preserves live FDIV current/sticky and all FMAC sticky.
PREFIX = """
declare i32 @llvm.vector.reduce.or.v4i32(<4 x i32>)
define i32 @probe(ptr %bp, ptr %ep, i32 %under, i32 %over, i32 %mask, i32 %old) {
entry:
  %bits = load <4 x i32>, ptr %bp, align 4
  %events = load <4 x i32>, ptr %ep, align 4
  %ui = trunc i32 %under to i4
  %oi = trunc i32 %over to i4
  %u = bitcast i4 %ui to <4 x i1>
  %o = bitcast i4 %oi to <4 x i1>
"""
BASELINE = """
  %r = call { i32, i32 } @vu_flags_reduce(<4 x i32> %bits, <4 x i1> %u, <4 x i1> %o, <4 x i32> %events, i32 %mask, i32 %old, i1 false)
  %status = extractvalue { i32, i32 } %r, 1
  %projected = and i32 %status, 4080
  ret i32 %projected
}
"""
CANDIDATE = """
  %m = insertelement <4 x i32> poison, i32 %mask, i32 0
  %broadcast = shufflevector <4 x i32> %m, <4 x i32> poison, <4 x i32> zeroinitializer
  %selected = and <4 x i32> %broadcast, <i32 8, i32 4, i32 2, i32 1>
  %active = icmp ne <4 x i32> %selected, zeroinitializer
  %exp = and <4 x i32> %bits, <i32 2139095040, i32 2139095040, i32 2139095040, i32 2139095040>
  %z = icmp eq <4 x i32> %exp, zeroinitializer
  %s = icmp slt <4 x i32> %bits, zeroinitializer
  %zf = select <4 x i1> %z, <4 x i32> <i32 64, i32 64, i32 64, i32 64>, <4 x i32> zeroinitializer
  %sf = select <4 x i1> %s, <4 x i32> <i32 128, i32 128, i32 128, i32 128>, <4 x i32> zeroinitializer
  %uf = select <4 x i1> %u, <4 x i32> <i32 256, i32 256, i32 256, i32 256>, <4 x i32> zeroinitializer
  %of = select <4 x i1> %o, <4 x i32> <i32 512, i32 512, i32 512, i32 512>, <4 x i32> zeroinitializer
  %zs = or <4 x i32> %zf, %sf
  %uo = or <4 x i32> %uf, %of
  %current_events = or <4 x i32> %zs, %uo
  %all_events = or <4 x i32> %current_events, %events
  %lanes = select <4 x i1> %active, <4 x i32> %all_events, <4 x i32> zeroinitializer
  %sticky = call i32 @llvm.vector.reduce.or.v4i32(<4 x i32> %lanes)
  %old_live = and i32 %old, 4080
  %result = or i32 %old_live, %sticky
  ret i32 %result
}
"""


def compile_probe(out, clang, objdump, arch, opt, candidate, helper):
    stem = ("lane-events" if candidate else "projected-baseline") + f"-{arch}-O{opt}"
    ir = out / (stem + ".ll")
    ir.write_text(PREFIX + (CANDIDATE if candidate else BASELINE + helper),
                  encoding="utf-8")
    obj = ir.with_suffix(".o")
    lib = ir.with_suffix(".so")
    flags = ["--target=x86_64-unknown-linux-gnu", "-march=" + arch,
             "-O" + str(opt), "-ffp-contract=off"]
    run([clang, *flags, "-fPIC", "-x", "ir", "-c", ir, "-o", obj])
    run([clang, *flags, "-shared", obj, "-o", lib])
    asm = run([objdump, "-d", "--no-show-raw-insn", obj])
    sections = run([objdump, "-h", obj])
    obj.with_suffix(".asm").write_text(asm, encoding="utf-8")
    obj.with_suffix(".sections.txt").write_text(sections, encoding="utf-8")
    dll = ctypes.CDLL(str(lib))
    fn = dll.probe
    ptr = ctypes.POINTER(ctypes.c_uint32)
    fn.argtypes = [ptr, ptr] + [ctypes.c_uint32] * 4
    fn.restype = ctypes.c_uint32
    return dll, fn, dict(**object_metrics(asm, sections),
                         symbol_bytes=symbol_bytes(obj, "probe"),
                         ir_sha256=hashlib.sha256(ir.read_bytes()).hexdigest())


def qualify(baseline, candidate):
    vec = ctypes.c_uint32 * 4
    checked = 0
    for bits, events, u, o, mask, old in samples(64):
        # Actual FMAC product events are Z/S/U sticky bits only.
        assert all(e & ~0x1c0 == 0 for e in events)
        _, status = oracle(bits, events, u, o, mask, old)
        want = status & 0xff0
        args = (vec(*bits), vec(*events), u, o, mask, old)
        if baseline(*args) != want or candidate(*args) != want:
            raise RuntimeError(f"projected STATUS differs: mask={mask}, old={old:#x}")
        checked += 1
    return checked


def projection_laws():
    # Independent exhaustive word model; FMAC overwrites bits 0..3,
    # preserves I/D and ORs sticky. Q replaces only I/D current.
    # FSSET preserves the current six bits and replaces all sticky.
    checks = 0
    fsset_counterexamples = 0
    history_counterexamples = 0
    for old in range(4096):
        for current in range(16):
            for product in range(8):
                sticky = product << 6
                full = (old & 0xff0) | sticky | current | (current << 6)
                projected = (old & 0xff0) | sticky | (current << 6)
                # A later FMAC overwrites current, even after Q retires.
                next_current = current ^ 15
                for q in (0, 16, 32, 48):
                    q_full = (full & ~0x30) | q | (q << 6)
                    q_projected = (projected & ~0x30) | q | (q << 6)
                    next_full = (q_full & 0xff0) | next_current | (next_current << 6)
                    next_projected = (q_projected & 0xff0) | next_current | (next_current << 6)
                    if next_full != next_projected:
                        raise RuntimeError("projection does not survive overwrite")
                    checks += 1
                # A history publication or FSSET may expose omitted bits.
                fsset = 0xac0
                fsset_counterexamples += ((full & 63) | fsset) != ((projected & 63) | fsset)
                history_counterexamples += (full & 0x3cf) != (projected & 0x3cf)
    assert checks == 2097152
    assert fsset_counterexamples == history_counterexamples == 491520
    return dict(overwrite_checks=checks, fsset_counterexamples=fsset_counterexamples,
                history_counterexamples=history_counterexamples)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    clang, _, objdump = discover_tools()
    source = (ROOT / "src/llvm/ee_vu_flag_reduce_ir.h").read_text(encoding="utf-8")
    marker = 'k_vu_flag_reduce_ir[] = R"IR('
    assert source.count(marker) == 1
    helper = source.split(marker, 1)[1].split(')IR"', 1)[0]
    report = dict(clang=run([clang, "--version"]), objdump=run([objdump, "--version"]),
                  projection_laws=projection_laws(), rows=[])
    for arch in ("x86-64", "x86-64-v3"):
        for opt in (0, 3):
            baseline_lib, baseline, baseline_metrics = compile_probe(
                out, clang, objdump, arch, opt, False, helper)
            candidate_lib, candidate, candidate_metrics = compile_probe(
                out, clang, objdump, arch, opt, True, helper)
            checked = qualify(baseline, candidate)
            assert checked == 66560
            report["rows"].append(dict(arch=arch, opt=opt, comparisons=checked,
                baseline=baseline_metrics, candidate=candidate_metrics))
            (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
