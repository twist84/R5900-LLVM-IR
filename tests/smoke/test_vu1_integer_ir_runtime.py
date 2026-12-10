#!/usr/bin/env python3
"""Verify and execute the initial VU1 integer IR against the real interpreter."""
import ctypes
import argparse
import json
import pathlib
import random
import subprocess
import sys
import tempfile

import llvmlite.binding as llvm


def verify_fmac(ir):
    # Exercise the generated result/exception tuple independently of
    # the interpreter differential, at both optimization levels.
    assert "@vu_fmac(" in ir
    # Correction eligibility depends on bits 15..22 of the product.
    # Keep the packed comparison narrow and the normalization shift fixed.
    add4 = ir.split(" @vu_add4(", 1)[1].split("\n}", 1)[0]
    assert "@llvm.umax.v4i32" in add4 and "@llvm.umin.v4i32" in add4
    assert "@llvm.abs.v4i32" in add4
    assert "%sign_source = select <4 x i1> %zero" in add4
    mul4 = ir.split(" @vu_mul4(", 1)[1].split("\n}", 1)[0]
    assert "trunc <4 x i64> %full to <4 x i32>" in mul4
    assert "icmp eq <4 x i32> %boundary_bits, zeroinitializer" in mul4
    assert "lshr <4 x i32> %sig, %shift" not in mul4
    # Exhaust every possible low-23-bit remainder mathematically by
    # testing all upper eight bits with representative lower 15 bits.
    for upper in range(256):
        for lower in (0, 1, 0x3fff, 0x7fff):
            rem = (upper << 15) | lower
            assert (rem < 32768) == ((rem & 0x7f8000) == 0)
    wrapper = """
define void @test_fmac(i32 %op, i32 %acc, i32 %a, i32 %b, i32 %latch, ptr %out) {
  %latched = icmp ne i32 %latch, 0
  %r = call { i32, i1, i1, i32 } @vu_fmac(i32 %op, i32 %acc, i32 %a, i32 %b, i1 %latched)
  %bits = extractvalue { i32, i1, i1, i32 } %r, 0
  %o = extractvalue { i32, i1, i1, i32 } %r, 1
  %u = extractvalue { i32, i1, i1, i32 } %r, 2
  %sticky = extractvalue { i32, i1, i1, i32 } %r, 3
  %oi = zext i1 %o to i32
  %ui = zext i1 %u to i32
  %p1 = getelementptr i32, ptr %out, i32 1
  %p2 = getelementptr i32, ptr %out, i32 2
  %p3 = getelementptr i32, ptr %out, i32 3
  store i32 %bits, ptr %out
  store i32 %oi, ptr %p1
  store i32 %ui, ptr %p2
  store i32 %sticky, ptr %p3
  ret void
}

define void @test_clz26_4(ptr %in, ptr %out) {
  %v = load <4 x i32>, ptr %in, align 4
  %r = call <4 x i32> @vu_clz26_4(<4 x i32> %v)
  store <4 x i32> %r, ptr %out, align 4
  ret void
}

define void @test_fmac4(i32 %op, ptr %in, ptr %out) {
  %acc = load <4 x i32>, ptr %in, align 4
  %ap = getelementptr i32, ptr %in, i32 4
  %bp = getelementptr i32, ptr %in, i32 8
  %lp = getelementptr i32, ptr %in, i32 12
  %a = load <4 x i32>, ptr %ap, align 4
  %b = load <4 x i32>, ptr %bp, align 4
  %l = load <4 x i32>, ptr %lp, align 4
  %latch = icmp ne <4 x i32> %l, zeroinitializer
  %r = call { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } @vu_fmac4(i32 %op, <4 x i32> %acc, <4 x i32> %a, <4 x i32> %b, <4 x i1> %latch)
  %bits = extractvalue { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %r, 0
  %o = extractvalue { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %r, 1
  %u = extractvalue { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %r, 2
  %s = extractvalue { <4 x i32>, <4 x i1>, <4 x i1>, <4 x i32> } %r, 3
  %oi = zext <4 x i1> %o to <4 x i32>
  %ui = zext <4 x i1> %u to <4 x i32>
  %p1 = getelementptr i32, ptr %out, i32 4
  %p2 = getelementptr i32, ptr %out, i32 8
  %p3 = getelementptr i32, ptr %out, i32 12
  store <4 x i32> %bits, ptr %out, align 4
  store <4 x i32> %oi, ptr %p1, align 4
  store <4 x i32> %ui, ptr %p2, align 4
  store <4 x i32> %s, ptr %p3, align 4
  ret void
}
"""
    # Literal hardware cancellation/multiplier vectors and modeled MAC
    # priority controls. The latter require additional console validation.
    cases = [
        ((1, 0, 0x0080008b, 0x008000ea, 0), (0x803e0000, 0, 1, 0)),
        ((0, 0, 0x8080002c, 0x008000ec, 0), (0x00400000, 0, 1, 0)),
        ((0, 0, 0x80800036, 0x00829f6a, 0), (0x0027cd00, 0, 1, 0)),
        ((0, 0, 0x80c1aa65, 0x01200000, 0), (0x007cab36, 0, 1, 0)),
        ((2, 0, 0x3fffffff, 0x3f800000, 0), (0x3fffffff, 0, 0, 0)),
        ((2, 0, 0x3f800000, 0x3fffffff, 0), (0x3ffffffe, 0, 0, 0)),
        ((2, 0, 0x7fffffff, 0x3f800000, 0), (0x7fffffff, 0, 0, 0)),
        ((2, 0, 0x16a08bd5, 0x03f4fe21, 0), (0, 0, 1, 0)),
        ((3, 0x01000000, 0x00800000, 0x3f000000, 0), (0x01000000, 0, 0, 0x100)),
        ((3, 0x7fffffff, 0x7fffffff, 0xbf800000, 1), (0x7fffffff, 1, 0, 0x80)),
        ((4, 0x7fffffff, 0x7fffffff, 0x40000000, 1), (0xffffffff, 1, 0, 0)),
    ]
    for opt in (0, 3):
        module = llvm.parse_assembly(ir + wrapper)
        module.verify()
        target = llvm.Target.from_default_triple().create_target_machine(opt=opt)
        module.triple = llvm.get_default_triple()
        module.data_layout = str(target.target_data)
        engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), target)
        engine.add_module(module)
        engine.finalize_object()
        address = engine.get_function_address("test_fmac")
        assert address
        function = ctypes.CFUNCTYPE(None, *([ctypes.c_uint32] * 5),
                                    ctypes.POINTER(ctypes.c_uint32))(address)
        out = (ctypes.c_uint32 * 4)()
        for args, expected in cases:
            function(*args, out)
            assert tuple(out) == expected, (opt, args, tuple(out), expected)
        vector_address = engine.get_function_address("test_fmac4")
        assert vector_address
        word = ctypes.c_uint32
        ptr = ctypes.POINTER(word)
        vector = ctypes.CFUNCTYPE(None, word, ptr, ptr)(vector_address)
        vector_out = (word * 16)()
        # Check both sides of every power-of-two transition, including
        # the binary32 precision boundary and the maximum 26-bit input.
        clz_address = engine.get_function_address("test_clz26_4")
        assert clz_address
        clz = ctypes.CFUNCTYPE(None, ptr, ptr)(clz_address)
        clz_out = (word * 4)()
        clz_rng = random.Random(0x26)
        magnitudes = sorted({n for k in range(27)
                             for n in range((1 << k) - 8, (1 << k) + 9)
                             if 0 <= n < (1 << 26)})
        magnitudes.extend(clz_rng.randrange(1 << 26) for _ in range(4096))
        magnitudes.extend([0] * (-len(magnitudes) % 4))
        for i in range(0, len(magnitudes), 4):
            lanes = magnitudes[i:i + 4]
            clz((word * 4)(*lanes), clz_out)
            expected = tuple(32 - n.bit_length() for n in lanes)
            assert tuple(clz_out) == expected, (opt, lanes, tuple(clz_out), expected)
        # Exhaust exponent-pair combinations, including alignment
        # distances 24/25, signed zeros, cancellation and exponent 255.
        # Each vector tests all four input-sign combinations.
        for ea in range(256):
            for eb in range(256):
                fa = (ea * 65537 + eb * 17) & 0x7fffff
                fb = fa if ea == eb else (eb * 65537 + ea * 17) & 0x7fffff
                a = (ea << 23) | fa
                b = (eb << 23) | fb
                words = [0] * 4 + [a, a, a | 0x80000000, a | 0x80000000] + [
                    b, b | 0x80000000, b, b | 0x80000000] + [0] * 4
                for op in (0, 1):
                    vector(op, (word * 16)(*words), vector_out)
                    for lane in range(4):
                        function(op, 0, words[4 + lane], words[8 + lane], 0, out)
                        actual = tuple(vector_out[4 * field + lane] for field in range(4))
                        assert actual == tuple(out), (opt, op, ea, eb, lane, actual, tuple(out))
        print(f"VU1 ADD/SUB SIMD: 524288 exponent/sign lane tuples at O{opt} match scalar IR")
        rng = random.Random(0x5900)
        edges = [0, 0x80000000, 1, 0x807fffff, 0x00800000, 0x0080008b,
                 0x008000ea, 0x3f800000, 0x3f800001, 0x3f807fff, 0x3f808000,
                 0x3fffffff, 0xbf800000, 0x7f800000, 0x7fffffff, 0xffffffff]
        for op in range(5):
            for i in range(4096):
                words = [rng.choice(edges) if i < 1024 else rng.getrandbits(32)
                         for _ in range(12)]
                if 1024 <= i < 2048:
                    for lane in range(4):
                        a = rng.randrange(1, 1 << 23, 2)
                        rem = rng.choice((0, 1, 32767, 32768, 32769))
                        b = (pow(a, -1, 1 << 23) * rem) & 0x7fffff
                        words[4 + lane] = 0x3f800000 | a
                        words[8 + lane] = 0x3f800000 | b
                words.extend((i >> lane) & 1 for lane in range(4))
                vector(op, (word * 16)(*words), vector_out)
                for lane in range(4):
                    function(op, words[lane], words[4 + lane], words[8 + lane],
                             words[12 + lane], out)
                    actual = tuple(vector_out[4 * field + lane] for field in range(4))
                    assert actual == tuple(out), (opt, op, lane, words, actual, tuple(out))
        print(f"VU1 FMAC SIMD: 81920 lane tuples at O{opt} match scalar IR")


def verify_minmax(ir):
    wrapper = """
define i32 @test_max(i32 %a, i32 %b) {
  %r = call i32 @vu_max(i32 %a, i32 %b)
  ret i32 %r
}
define i32 @test_min(i32 %a, i32 %b) {
  %r = call i32 @vu_min(i32 %a, i32 %b)
  ret i32 %r
}
"""
    # Explicit reference pairs: (a, b, max, min). Check both operand orders.
    vectors = [
        (0x80000000, 0, 0, 0x80000000),
        (0, 1, 1, 0),
        (1, 2, 2, 1),
        (0x80000001, 0x80000002, 0x80000001, 0x80000002),
        (0x80000000, 0x80000001, 0x80000000, 0x80000001),
        (0x7f800000, 0x7f800001, 0x7f800001, 0x7f800000),
        (0xff800000, 0xff800001, 0xff800000, 0xff800001),
        (0x7f7fffff, 0x7f800000, 0x7f800000, 0x7f7fffff),
        (0xffffffff, 0x7fffffff, 0x7fffffff, 0xffffffff),
    ]
    signature = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32)
    for opt in (0, 3):
        module = llvm.parse_assembly(ir + wrapper)
        module.verify()
        target = llvm.Target.from_default_triple().create_target_machine(opt=opt)
        module.triple = llvm.get_default_triple()
        module.data_layout = str(target.target_data)
        engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), target)
        engine.add_module(module)
        engine.finalize_object()
        addresses = [engine.get_function_address(name) for name in ("test_max", "test_min")]
        assert all(addresses)
        vmax, vmin = map(signature, addresses)
        for a, b, maximum, minimum in vectors:
            for x, y in ((a, b), (b, a)):
                assert vmax(x, y) == maximum, (opt, x, y, "MAX")
                assert vmin(x, y) == minimum, (opt, x, y, "MINI")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixture")
    parser.add_argument("cases", nargs="*")
    parser.add_argument("--pipeline-policy", choices=("strict", "v5", "v6", "v7", "v8", "v9"))
    parser.add_argument("--output", type=pathlib.Path)
    args = parser.parse_args()
    if args.pipeline_policy and args.cases:
        parser.error("pipeline qualification selects its own cases")
    reports = []
    baselines = {}
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    with tempfile.TemporaryDirectory() as directory:
        cases = ("integer", "normal", "wrap", "stores", "branches", "direct-branches", "branch-wrap", "acc", "acc-branches", "conversions", "flags", "q", "q-readiness", "p", "p-readiness", "random",
                 "normal-cache", "stores-cache", "acc-cache", "acc-branches-cache",
                 "branches-dead-mac", "branches-defer-mac")
        # Keep explicit qualification variants separate from the default
        # suite so routine differential runs do not multiply their work.
        mac_cases = ("normal", "wrap", "direct-branches", "acc-branches", "flags",
                     "mac-history", "q", "p")
        status_cases = ("integer", "normal", "wrap", "stores", "acc", "conversions", "flags", "q")
        region_cases = ("mac-history", "region-wrap", "region-loop", "flags", "normal", "branches", "direct-branches")
        extra_cases = (("mac-history", "region-wrap", "region-loop") +
                       tuple(case + "-region-ssa" for case in region_cases) +
                       tuple(case + "-dead-mac" for case in set(mac_cases + status_cases)) +
                       tuple(case + "-status-chain" for case in status_cases) +
                       tuple(case + "-sticky-status" for case in status_cases) +
                       ("lane-liveness", "lane-window") +
                       tuple(case + "-lane-window" for case in ("lane-window", "integer", "flags", "q")) +
                       tuple(case + "-dead-lanes" for case in ("lane-liveness", "lane-window", "normal", "wrap",
                           "integer", "flags", "q", "acc", "stores")))
        selected = (("q", "q-readiness", "p", "p-readiness") if args.pipeline_policy
                    else args.cases or cases)
        assert all(case in cases + extra_cases for case in selected)
        for case in selected:
            path = pathlib.Path(directory) / f"{case}.ll"
            region_ssa = case.endswith("-region-ssa")
            if region_ssa:
                case = case.removesuffix("-region-ssa")
            lane_window = case.endswith("-lane-window")
            if lane_window:
                case = case.removesuffix("-lane-window")
            dead_lanes = case.endswith("-dead-lanes")
            if dead_lanes:
                case = case.removesuffix("-dead-lanes")
            sticky_status = case.endswith("-sticky-status")
            if sticky_status:
                case = case.removesuffix("-sticky-status")
            status_chain = case.endswith("-status-chain")
            if status_chain:
                case = case.removesuffix("-status-chain")
            dead_mac = case.endswith("-dead-mac")
            defer_mac = case.endswith("-defer-mac")
            if dead_mac:
                case = case.removesuffix("-dead-mac")
            if defer_mac:
                case = case.removesuffix("-defer-mac")
            readiness = case.endswith("-readiness")
            register_cache = case.endswith("-cache")
            if readiness:
                case = case.removesuffix("-readiness")
            if register_cache:
                case = case.removesuffix("-cache")
            options = (["--region-ssa"] if region_ssa else
                       ["--scalar-readiness"] if readiness else
                       ["--register-cache"] if register_cache else
                       ["--lane-window"] if lane_window else
                       ["--dead-lanes"] if dead_lanes else
                       ["--sticky-status"] if sticky_status else
                       ["--status-chain"] if status_chain else
                       ["--dead-mac"] if dead_mac else ["--defer-mac"] if defer_mac else [])
            expected = list(map(int, subprocess.check_output(
                [args.fixture, str(path), case] + options,
                text=True).split()))
            ir = path.read_text(encoding="utf-8")
            if register_cache and case == "normal":
                assert "; partial vector SSA reuse" in ir
            if case in ("branches", "direct-branches", "branch-wrap"):
                import re
                guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1]
                assert "switch i32 %current_pc" in guest
                entry = guest.split("dispatch:\n", 1)[0]
                assert re.search(r"br label %pair_\d+\n$", entry)
                bodies = re.findall(r"body_\d+:\n(.*?)(?=\n(?:body|pair|next|retire)_\d+:)",
                                    guest, re.S)
                assert bodies
                if case == "direct-branches":
                    assert any("load i32, ptr %npc" not in body for body in bodies)
                    assert any("load i32, ptr %npc" in body for body in bodies)
                    assert any("load i1, ptr %ending" not in body for body in bodies)
                    assert re.search(r"br label %retire_\d+\n", guest)
                else:
                    assert all("load i32, ptr %npc" in body for body in bodies)
                    assert all("load i1, ptr %ending" in body for body in bodies)
                assert re.search(r"pair_\d+:\n.*?icmp ult i32.*?\n.*?label %body_\d+, label %fail", guest, re.S)
                if case == "direct-branches":
                    assert re.search(r"next_\d+:\n  br label %pair_\d+", guest)
                    assert re.search(r"next_\d+:\n  %\w+ = icmp eq i32 .*?\n"
                                     r"  br i1 .*?, label %pair_\d+, label %pair_\d+", guest)
                else:
                    assert re.search(r"next_\d+:\n  %\w+ = icmp eq i32 .*?\n"
                                     r"  br i1 .*?, label %pair_\d+, label %alternate_\d+", guest)
                    assert re.search(r"alternate_\d+:\n  %\w+ = icmp eq i32 .*?\n"
                                     r"  br i1 .*?, label %pair_\d+, label %dispatch", guest)
            if case in ("normal", "flags", "branches"):
                guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
                packed = "call { i32, i32 } @vu_flags_reduce(" in guest
                projected = "call i32 @vu_status_sticky(" in guest
                if sticky_status and case == "normal":
                    # The terminal zero/single-lane producer can use the
                    # scalar path: all earlier packed reductions may project.
                    assert projected and not defer_mac
                else:
                    assert packed != defer_mac
                    assert not projected
            if case in ("normal", "flags"):
                guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1].split("\n}", 1)[0]
                assert "call <4 x i32> @vu_extreme4(" in guest
                if case == "flags":
                    assert "call i32 @vu_clip6_simd(" in guest
            if case == "stores":
                # The full-width memory path must be explicit in the
                # emitted IR, not dependent on backend scalar combining.
                assert any("load <4 x i32>, ptr " in line and line.endswith(", align 1")
                           for line in ir.splitlines())
                assert any("store <4 x i32> " in line and line.endswith(", align 1")
                           for line in ir.splitlines())
            if case == "acc-branches":
                guest = ir.split("define dso_local i32 @ee_vu1_program(", 1)[1]
                assert "%acc_local = alloca <4 x i32>" in guest
                assert "%vf_local_" in guest
                assert "ptr %vf_backing_" in guest
                assert "store <4 x i32>" in guest
            if case == "acc":
                verify_fmac(ir)
                verify_minmax(ir)
            for opt in (0, 3):
                module = llvm.parse_assembly(ir)
                module.verify()
                target = llvm.Target.from_default_triple().create_target_machine(opt=opt)
                module.triple = llvm.get_default_triple()
                module.data_layout = str(target.target_data)
                engine = llvm.create_mcjit_compiler(llvm.parse_assembly(""), target)
                engine.add_module(module)
                engine.finalize_object()
                address = engine.get_function_address("ee_vu1_program")
                assert address, (case, opt)
                function = ctypes.CFUNCTYPE(
                    ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint16),
                    ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                    ctypes.c_uint32, ctypes.c_uint32,
                    ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(ctypes.c_uint8),
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.POINTER(ctypes.c_uint32),
                    ctypes.c_void_p, ctypes.c_void_p,
                    ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                    ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32))(address)
                vi = (ctypes.c_uint16 * 16)(0, 0xfffe, 5)
                immediate = ctypes.c_uint32(0x12345678)
                tpc = ctypes.c_uint32(0)
                vf = (ctypes.c_uint32 * 128)()
                vf[3] = 0x3f800000
                vf[8:12] = [0x3f800000, 0x80000001, 0x7fffffff, 0xbf800000]
                vf[12:16] = [0x40000000, 0x80000000, 0x7f7fffff, 0x3f800000]
                vf[24:28] = [11, 22, 33, 44]
                vf[52:56] = [55, 66, 77, 88]
                vf[84:88] = [0x3f800001, 0xbf800001, 0x7fffffff, 0x00800000]
                vf[88:92] = [0x40000000, 0x3f800000, 0x80000000, 0x00800001]
                vf[103] = 0x12345678
                acc = (ctypes.c_uint32 * 4)(0x3f000000, 0xbf800000, 0x80000000, 0x7fffffff)
                mac = ctypes.c_uint32(0x1234)
                status = ctypes.c_uint32(0x30)
                clip = ctypes.c_uint32(0x345678)
                q = ctypes.c_uint32(0x3f800000)
                p = ctypes.c_uint32(0x12345678)
                r = ctypes.c_uint32(0x54321)
                data = (ctypes.c_uint8 * 16384)(
                    *((i * 13 + (i >> 8)) & 255 for i in range(16384)))
                if case == "conversions":
                    edges = [
                        0, 0x80000000, 1, 0x807fffff, 0x00800000, 0x80800000,
                        0x3f7fffff, 0xbf7fffff, 0x3f800000, 0xbf800000,
                        0x3fc00000, 0xbfc00000, 0x4effffff, 0xceffffff,
                        0x4f000000, 0xcf000000, 0x7fffffff, 0xffffffff,
                        0x7f800000, 0xff800000, 0x00ffffff, 0x01000001,
                        0x7ffffffe, 0x80000001, 0x01000000, 0x01000001,
                        0x01ffffff, 0x02000001, 0xfeffffff, 0x3f000000,
                        0x40000000, 0xc0000000,
                    ]
                    random = 0x12345678
                    for i in range(128):
                        random = (random * 1664525 + 1013904223) & 0xffffffff
                        value = edges[i] if i < len(edges) else random
                        offset = 0x3000 + i * 4
                        data[offset:offset + 4] = value.to_bytes(4, "little")
                cycles = ctypes.c_uint32(0)
                last_pc = ctypes.c_uint32(0)
                acc_overflow = ctypes.c_uint32(0)
                # Canonical VF0 is the entire P fixture input.
                # Record actual callback invocations, not inferred admission.
                efu = None
                callback_trace = []
                callback_errors = []
                if case == "p":
                    def callback(index, component, x, y, z, w):
                        event = (index, component, x, y, z, w)
                        callback_trace.append(event)
                        if (x, y, z, w) != (0, 0, 0, 0x3f800000):
                            callback_errors.append(event)
                            return 0
                        if (index, component) == (0x70, 0):
                            return 11 << 32
                        if index == 0x78 and component in (0, 3):
                            return (12 << 32) | (w if component == 3 else x)
                        callback_errors.append(event)
                        return 0
                    efu = ctypes.CFUNCTYPE(ctypes.c_uint64, *([ctypes.c_uint32] * 6))(callback)
                steps = function(vi, ctypes.byref(immediate), ctypes.byref(tpc),
                                 0x12345, 0x23456, vf, ctypes.byref(q),
                                 ctypes.byref(mac), ctypes.byref(status), data,
                                 ctypes.byref(cycles), ctypes.byref(last_pc), acc, ctypes.byref(clip), None, None,
                                 ctypes.byref(p), ctypes.byref(r), efu, ctypes.byref(acc_overflow))
                actual = [steps, cycles.value, tpc.value, immediate.value, last_pc.value,
                          *vi, *vf, mac.value, status.value, clip.value, q.value, p.value, r.value, *acc, acc_overflow.value, *data]
                assert not callback_errors, callback_errors
                if not args.pipeline_policy or args.pipeline_policy == "strict":
                    assert actual == expected, (case, opt, actual, expected)
                if args.pipeline_policy:
                    # Strict comparison is mandatory for the control state
                    # even when arithmetic policy changes floating results.
                    # State layout: 5 execution words, 16 VI, 128 VF,
                    # 6 flags/scalars, 4 ACC, overflow latch, 16 KiB data.
                    vf_base = 21
                    control = list(range(vf_base)) + list(range(149, 152))
                    control += [154, 159]
                    assert all(actual[i] == expected[i] for i in control), (
                        case, opt, [(i, actual[i], expected[i]) for i in control
                                    if actual[i] != expected[i]])
                    if case == "p":
                        # MFP observations and final P must be bit-exact;
                        # these operands are exact under every policy.
                        p_words = list(range(vf_base + 26 * 4, vf_base + 31 * 4)) + [153]
                        assert all(actual[i] == expected[i] for i in p_words)
                        assert actual[vf_base + 27 * 4:vf_base + 28 * 4] == [0x3f800000] * 4
                        assert actual[vf_base + 28 * 4:vf_base + 29 * 4] == [0x3f800000] * 4
                        assert actual[vf_base + 29 * 4:vf_base + 30 * 4] == [0] * 4
                        if args.pipeline_policy == "v9":
                            assert callback_trace == [(0x78, 0, 0, 0, 0, 0x3f800000)], callback_trace
                        else:
                            assert any(event[:2] == (0x70, 0) for event in callback_trace)
                            assert [event[:2] for event in callback_trace if event[0] == 0x78] == [
                                (0x78, 3), (0x78, 0)]
                    # No arithmetic tolerance between equivalent executions
                    # of the same policy on this same host.
                    baseline = baselines.setdefault(case, (actual, callback_trace))
                    assert actual == baseline[0] and callback_trace == baseline[1], (
                        case, opt, readiness, "same-policy state or callback trace changed")
                    reports.append(dict(policy=args.pipeline_policy, case=case, opt=opt,
                                        readiness=readiness, steps=steps, cycles=cycles.value,
                                        state_words=len(actual), callbacks=len(callback_trace),
                                        interpreter_differing_words=sum(a != b for a, b in zip(actual, expected))))
                if case == "q":
                    assert [vi[i] for i in (10, 11, 9, 13, 14)] == [0, 0, 0x820, 0x800, 0], (opt, list(vi))
    if args.pipeline_policy:
        if args.output is not None:
            args.output.write_text(json.dumps(reports, indent=2))
        print(json.dumps(reports, sort_keys=True))
    else:
        print("VU1 integer LLVM interpreter differential: PASS")


if __name__ == "__main__":
    main()
