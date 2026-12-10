"""Check real independently emitted/compiled VU1 libraries across policies."""
import argparse
import hashlib
import json
import pathlib
import re
import subprocess

POLICIES = {"strict": 20, "v5": 0x80000018, "v6": 0x80000019,
            "v7": 0x8000001a, "v8": 0x8000001d, "v9": 0x8000001e}
FILES = {"generated.ll", "native.so", "loader", "capture.bin"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.artifacts.resolve()
    if {p.name for p in root.iterdir()} != {"vu1-policy-" + p for p in POLICIES}:
        raise RuntimeError("missing or unexpected policy artifact")
    manifests = {}
    libraries = {}
    loaders = {}
    for policy, abi in POLICIES.items():
        directory = root / ("vu1-policy-" + policy)
        manifest = json.loads((directory / "manifest.json").read_text())
        if manifest["abi"] != abi or set(manifest["sha256"]) != FILES:
            raise RuntimeError(f"{policy}: artifact manifest differs")
        for name in FILES:
            if hashlib.sha256((directory / name).read_bytes()).hexdigest() != manifest["sha256"][name]:
                raise RuntimeError(f"{policy}: artifact bytes differ from manifest")
        text = (directory / "generated.ll").read_text()
        found = re.findall(r"(?m)^@vu1_metadata = private constant \[5 x i32\] \[i32 (\d+),", text)
        if found != [str(abi)]:
            raise RuntimeError(f"{policy}: actual generated ABI differs")
        manifests[policy] = manifest
        libraries[policy] = directory / "native.so"
        loaders[policy] = directory / "loader"
        loaders[policy].chmod(0o755)
    identities = {(m["pc"], m["sha256"]["capture.bin"]) for m in manifests.values()}
    if len(identities) != 1:
        raise RuntimeError("independent emitters did not consume identical capture bytes/PC")
    if len({m["sha256"]["native.so"] for m in manifests.values()}) != len(POLICIES):
        raise RuntimeError("non-distinct native libraries")
    rows = []
    for policy, loader in loaders.items():
        others = [p for p in POLICIES if p != policy]
        # The native fixture checks positive admission, rejection with the
        # ABI diagnostic, retained program count and zero native executions.
        output = subprocess.run([loader, "policy-admission", libraries[policy],
                                 *(libraries[p] for p in others)],
                                text=True, capture_output=True, check=True)
        rows.append(dict(loader=policy, admitted=policy, refused=others,
                         stdout=output.stdout.strip()))
        print(f"{policy}: matching artifact admitted, {len(others)} incompatible libraries refused")
    args.output.write_text(json.dumps(dict(
        manifests=manifests, positive=len(POLICIES),
        negative=len(POLICIES)*(len(POLICIES)-1), cases=rows), indent=2))


if __name__ == "__main__":
    main()
