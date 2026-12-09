"""Check the real EE metadata agrees with both translator policy queries."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from test_recomp_discovery_cache import make_elf, compile_ir


def main():
    ee, vu, expected = sys.argv[1:]
    for translator in (ee, vu):
        query = subprocess.run([translator, "--arithmetic-policy"], check=True,
                               capture_output=True, text=True)
        assert query.stdout.strip() == expected, query.stdout
        assert not query.stderr, query.stderr
    with tempfile.TemporaryDirectory(prefix="fmac-policy-") as tmp:
        root = Path(tmp)
        elf = root / "test.elf"
        make_elf(elf)
        result = compile_ir(ee, elf, root / "ir", 0x00100040)
        assert result.returncode == 0, result.stdout + result.stderr
        metadata = json.loads((root / "ir" / "ee_functions.json").read_text())
        assert metadata["arithmetic_policy"] == expected, metadata
    print("EE metadata and both translator identities:", expected)


if __name__ == "__main__":
    main()
