"""Check the real EE metadata agrees with both translator policy queries."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_recomp_discovery_cache import make_elf, compile_ir


def main():
    ee, vu, expected, *runners = sys.argv[1:]
    for translator in (ee, vu, *runners):
        query = subprocess.run([translator, "--arithmetic-policy"], check=True,
                               capture_output=True, text=True)
        assert query.stdout.strip() == expected, query.stdout
        assert not query.stderr, query.stderr
    abi = {"strict-booth-v1": 20,
           "full-significand-native-root-conversion-add-mac-v5": 0x80000018,
           "native-direct-mul-v6": 0x80000019,
           "native-mixed-add-v7": 0x8000001a,
           "native-estimate-x86-64-v8r1": 0x8000001d,
           "native-efu-x86-64-v9r1": 0x8000001e}[expected]
    for tool in (vu, *runners):
        query = subprocess.run([tool, "--vu1-aot-abi"], check=True,
                               capture_output=True, text=True)
        assert query.stdout.strip() == str(abi) and not query.stderr, query
    for runner in runners:
        host_fma = subprocess.run([runner, "--host-fma"], check=True,
                                  capture_output=True, text=True)
        assert host_fma.stdout.strip() in ("0", "1") and not host_fma.stderr, host_fma
        opposite = ("strict-booth-v1" if expected != "strict-booth-v1"
                    else "full-significand-native-root-conversion-add-mac-v5")
        env = dict(os.environ, PS2_EE_ARITHMETIC_POLICY=opposite)
        denied = subprocess.run([runner], capture_output=True, text=True, env=env)
        assert denied.returncode == 2, denied
        assert "EE arithmetic policy differs" in denied.stderr, denied
        # The identity query must work without starting any guest or loading
        # a native library, including when the inherited policy is different.
        query = subprocess.run([runner, "--arithmetic-policy"], check=True,
                               capture_output=True, text=True, env=env)
        assert query.stdout.strip() == expected and not query.stderr, query
    with tempfile.TemporaryDirectory(prefix="fmac-policy-") as tmp:
        root = Path(tmp)
        elf = root / "test.elf"
        make_elf(elf)
        result = compile_ir(ee, elf, root / "ir", 0x00100040)
        assert result.returncode == 0, result.stdout + result.stderr
        metadata = json.loads((root / "ir" / "ee_functions.json").read_text())
        assert metadata["arithmetic_policy"] == expected, metadata
    print("EE metadata, translator and runner identities:", expected)


if __name__ == "__main__":
    main()
