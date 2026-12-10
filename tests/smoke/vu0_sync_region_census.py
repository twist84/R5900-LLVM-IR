"""Conservative inventory of contiguous synchronized FMACs in raw EE IR.

This counts recognizable emitted sites, not executed regions or host grants.
Optimized, differently formatted or unsupported IR can be undercounted.
"""
import argparse
import collections
import hashlib
import json
import pathlib
import re


FUNCTION = re.compile(r"(?m)^define i32 @([-.\w]+)\(ptr %cpu, ptr %rt\) \{\n([\s\S]*?)^\}\n")
BLOCK = re.compile(r"(?m)^bb_0x([0-9a-fA-F]+):\n")
SITE = re.compile(
    r"(?m)^  ; 0x(?P<comment>[0-9a-fA-F]+): [-.\w]+\n"
    r"  call void @ee_count_guest_instruction\(ptr %rt, i32 (?P<count_pc>\d+), i32 (?P<word>\d+)\)\n"
    r"  %(?P<result>[-.\w]+) = call i32 @ee_vu0_ir_fmac_s"
    r"(?P<kind>[0-4])_(?P<source>[01])_(?P<bc>[0-3])_(?P<mask>\d+)_(?:true|false)"
    r"\(ptr %cpu, ptr %rt, i32 (?P<pc>\d+), i32 \d+, i32 \d+, i32 \d+\)\n"
    r"  %(?P<ok>[-.\w]+) = icmp eq i32 %(?P=result), 0\n"
    r"  br i1 %(?P=ok), label %(?P<success>vu0_success_\d+), label %(?P<fail>vu0_fail_\d+)\n"
    r"(?P=fail):\n  br label %vu0_failure_shared\n(?P=success):\n"
)


def scan_module(text):
    regions = []
    functions = list(FUNCTION.finditer(text))
    for function in functions:
        name, body = function.groups()
        blocks = list(BLOCK.finditer(body))
        for index, block in enumerate(blocks):
            block_pc = int(block[1], 16)
            end = blocks[index + 1].start() if index + 1 < len(blocks) else len(body)
            chunk = body[block.end():end]
            run = []
            previous_end = None

            def finish():
                if len(run) >= 2:
                    regions.append(dict(function=name, block_pc=block_pc,
                                        first_pc=run[0], last_pc=run[-1],
                                        length=len(run), within_pilot_bound=len(run) <= 32))
                run.clear()

            for site in SITE.finditer(chunk):
                pc = int(site["pc"])
                word = int(site["word"])
                if (pc != int(site["comment"], 16) or pc != int(site["count_pc"]) or
                        pc < block_pc or pc > 0xffffffff or pc & 3 or
                        word > 0xffffffff or word >> 25 != 0x25 or int(site["mask"]) > 15):
                    finish()
                    previous_end = None
                    continue
                if run and (site.start() != previous_end or pc != run[-1] + 4):
                    finish()
                run.append(pc)
                previous_end = site.end()
            finish()
    return dict(recognized_guest_functions=len(functions), regions=regions)


def summarize(paths):
    modules = []
    histogram = collections.Counter()
    for path in sorted(set(paths)):
        data = path.read_bytes()
        result = scan_module(data.decode("utf-8"))
        for region in result["regions"]:
            histogram[region["length"]] += 1
        modules.append(dict(path=str(path), sha256=hashlib.sha256(data).hexdigest(), **result))
    return dict(modules=modules, length_histogram=dict(sorted(histogram.items())),
                recognized_regions=sum(histogram.values()),
                scope="raw emitted site census; not CFG proof, dynamic frequency or admission",
                limitations=["Strict pattern can undercount nonmatching or optimized IR.",
                             "Repeated guest PCs in distinct modules are separate emitted sites.",
                             "Lengths above 32 are reported, not admitted or split."])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=pathlib.Path, nargs="+")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    paths = []
    for path in args.paths:
        if path.is_dir():
            paths.extend(path.rglob("*.ll"))
        elif path.is_file() and path.suffix == ".ll":
            paths.append(path)
        else:
            parser.error(f"not an IR file or directory: {path}")
    if not paths:
        parser.error("no IR inputs")
    args.output.write_text(json.dumps(summarize(paths), indent=2))


if __name__ == "__main__":
    main()
