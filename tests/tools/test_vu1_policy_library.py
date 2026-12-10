"""Test generated VU1 shared-library admission in Linux standalone CI.

Wrong-ABI variants change only the metadata of a valid generated module;
they are not independently built historical arithmetic implementations.
"""
import argparse
import hashlib
import json
import pathlib
import re
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recomp", type=pathlib.Path)
    parser.add_argument("fixture", type=pathlib.Path)
    parser.add_argument("abi", type=lambda value: int(value, 0))
    parser.add_argument("--retain", type=pathlib.Path)
    args = parser.parse_args()
    recomp, fixture = args.recomp.resolve(), args.fixture.resolve()
    abi = args.abi
    clang = shutil.which("clang")
    if clang is None:
        raise RuntimeError("clang required for compiled VU1 admission")
    query = subprocess.run([recomp, "--vu1-aot-abi"], check=True,
                           capture_output=True, text=True)
    assert query.stdout.strip() == str(abi) and not query.stderr, query
    with tempfile.TemporaryDirectory(prefix="vu1-policy-library-") as tmp:
        root = pathlib.Path(tmp)
        capture = root / "capture"
        subprocess.run([fixture, "capture", capture], check=True)
        ir = root / "current.ll"
        for binary in sorted(capture.glob("*.bin")):
            pc = int(binary.name.split("-")[0], 16)
            result = subprocess.run([recomp, binary, hex(pc), ir],
                                    capture_output=True, text=True)
            if result.returncode == 3:
                continue
            result.check_returncode()
            break
        else:
            raise RuntimeError("no supported VU1 capture emitted")
        text = ir.read_text()
        pattern = re.compile(r"(?m)^(@vu1_metadata = private constant \[5 x i32\] \[i32 )(\d+)(,)")
        matches = list(pattern.finditer(text))
        assert len(matches) == 1 and int(matches[0].group(2)) == abi, matches
        variants = [abi] + [v for v in (20, 0x80000014, 0x80000015, 0x80000016,
                                        0x80000017, 0x80000018, 0x80000019, 0x8000001a, 0x8000001b, 0x8000001c,
                                        0x8000001d, 0x8000001e) if v != abi]
        libraries = []
        for candidate in variants:
            source = root / f"abi-{candidate:08x}.ll"
            # The retained matching artifact must come from the actual
            # emitter, with no metadata rewriting.
            if candidate == abi:
                shutil.copyfile(ir, source)
            else:
                source.write_text(pattern.sub(
                    lambda m: m.group(1) + str(candidate) + m.group(3), text))
            library = source.with_suffix(".so")
            subprocess.run([clang, "-O3", "-shared", "-fPIC", "-x", "ir",
                            source, "-o", library], check=True)
            libraries.append(library)
        subprocess.run([fixture, "policy-admission", *libraries], check=True)
        if args.retain is not None:
            out = args.retain.resolve()
            out.mkdir(parents=True, exist_ok=False)
            files = {"generated.ll": ir, "native.so": libraries[0],
                     "loader": fixture, "capture.bin": binary}
            hashes = {}
            for name, origin in files.items():
                destination = out / name
                shutil.copyfile(origin, destination)
                hashes[name] = hashlib.sha256(destination.read_bytes()).hexdigest()
            (out / "manifest.json").write_text(json.dumps(dict(
                abi=abi, pc=pc, sha256=hashes), indent=2))
        print(f"VU1 ABI {abi:#010x}: admitted current library, "
              f"refused {len(libraries)-1} obsolete/opposite ABI variants")


if __name__ == "__main__":
    main()
