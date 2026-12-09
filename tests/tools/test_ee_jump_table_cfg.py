"""End-to-end bounded JR discovery pilot, using only a synthetic ELF."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def fixture(table_target=0x10a0, bad_slot=False):
    data = bytearray(0x304)
    data[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, 0x1000, 52, 0, 0,
                     52, 32, 2, 0, 0, 0)
    struct.pack_into('<8I', data, 52, 1, 0x100, 0x1000, 0x1000, 0x100, 0x100, 5, 4)
    struct.pack_into('<8I', data, 84, 1, 0x300, 0x2000, 0x2000, 4, 4, 6, 4)
    words = [0x2c410001, 0x1020000e, 0x24420001 if bad_slot else 0,
             0x3c030000, 0x00021080, 0x24632000, 0x00621021,
             0x8c420000, 0x00400008, 0]
    struct.pack_into('<10I', data, 0x100, *words)
    struct.pack_into('<2I', data, 0x140, 0x03e00008, 0)
    struct.pack_into('<3I', data, 0x1a0, 0x24020001, 0x03e00008, 0)
    struct.pack_into('<I', data, 0x300, table_target)
    return data



def indexed_offset_fixture(targets=(0x10a0, 0x10b0, 0x10c0), bad_bound=False):
    data = bytearray(0x30c)
    data[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, 0x1000, 52, 0, 0,
                     52, 32, 2, 0, 0, 0)
    struct.pack_into('<8I', data, 52, 1, 0x100, 0x1000, 0x1000, 0x100, 0x100, 5, 4)
    struct.pack_into('<8I', data, 84, 1, 0x300, 0x2000, 0x2000, 12, 12, 6, 4)
    branch = 0x14400020 if bad_bound else 0x10400020
    words = [0x2c620003, branch, 0x00031080, 0x3c040000,
             0x00822021, 0x8c852000, 0x00a00008, 0]
    struct.pack_into('<8I', data, 0x100, *words)
    struct.pack_into('<2I', data, 0x188, 0x03e00008, 0)
    for target in targets:
        struct.pack_into('<3I', data, 0x100 + target - 0x1000,
                         0x24020001, 0x03e00008, 0)
    struct.pack_into('<3I', data, 0x300, *targets)
    return data




def post_delay_fixture(targets=(0x10a0, 0x10b0, 0x10c0), bad_slot=False,
                       delay_slot=None, branch_likely=False, base_register=4):
    data = bytearray(0x30c)
    data[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, 0x1000, 52, 0, 0,
                     52, 32, 2, 0, 0, 0)
    struct.pack_into('<8I', data, 52, 1, 0x100, 0x1000, 0x1000, 0x200, 0x200, 5, 4)
    struct.pack_into('<8I', data, 84, 1, 0x300, 0x2000, 0x2000, 12, 12, 6, 4)
    slot = 0x24030001 if bad_slot else 0
    if delay_slot is not None:
        slot = delay_slot
    branch_opcode = 20 if branch_likely else 4
    branch = (branch_opcode << 26) | (2 << 21) | 0x20
    scaled_index = (3 << 16) | (5 << 11) | (2 << 6)
    lui = (15 << 26) | (base_register << 16)
    addu = (base_register << 21) | (5 << 16) | (base_register << 11) | 0x21
    load = (35 << 26) | (base_register << 21) | (6 << 16) | 0x2000
    words = [0x2c620003, branch, slot, scaled_index,
             lui, addu, load, (6 << 21) | 8, 0]
    struct.pack_into('<9I', data, 0x100, *words)
    struct.pack_into('<2I', data, 0x188, 0x03e00008, 0)
    for target in targets:
        struct.pack_into('<3I', data, 0x100 + target - 0x1000,
                         0x24020001, 0x03e00008, 0)
    struct.pack_into('<3I', data, 0x300, *targets)
    return data

def run(recomp, elf, out, pilot=False):
    args = [str(recomp), str(elf), str(out)]
    if pilot:
        args.append('--jump-table-pilot')
    subprocess.run(args, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    meta = json.loads((out / 'ee_functions.json').read_bytes())
    return meta, {int(f['vaddr'], 0): {int(pc, 0) for pc in f['block_pcs']}
                  for f in meta['functions']}


def main():
    recomp = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        elf = root / 'switch.elf'
        elf.write_bytes(fixture())
        baseline_meta, baseline = run(recomp, elf, root / 'baseline')
        candidate_meta, candidate = run(recomp, elf, root / 'candidate', True)
        assert 0x10a0 not in baseline[0x1000]
        assert 0x10a0 in candidate[0x1000]
        assert baseline.keys() == candidate.keys()
        assert baseline[0x1000] <= candidate[0x1000]
        for metadata in (baseline_meta, candidate_meta):
            for function in metadata['functions']:
                owned = function['owned_instruction_pcs']
                owned_set = {int(pc, 0) for pc in owned}
                assert len(owned) == len(owned_set)
                assert {int(pc, 0) for pc in function['block_pcs']} <= owned_set
        owners = {}
        for function in candidate_meta['functions']:
            entry = int(function['vaddr'], 0)
            for pc in function['owned_instruction_pcs']:
                owners.setdefault(int(pc, 0), set()).add(entry)
        assert owners
        assert not (root / 'candidate' / 'ee_discovery_cache.bin').exists()

        elf.write_bytes(post_delay_fixture())
        post_base_meta, post_base = run(recomp, elf, root / 'post-delay-base')
        post_pilot_meta, post_pilot = run(
            recomp, elf, root / 'post-delay-pilot', True)
        for target in (0x10a0, 0x10b0, 0x10c0):
            assert target not in post_base[0x1000]
            assert target in post_pilot[0x1000]
        assert post_base.keys() == post_pilot.keys()
        assert post_base[0x1000] <= post_pilot[0x1000]
        for metadata in (post_base_meta, post_pilot_meta):
            for function in metadata['functions']:
                owned = function['owned_instruction_pcs']
                owned_set = {int(pc, 0) for pc in owned}
                assert len(owned) == len(owned_set)
                assert {int(pc, 0) for pc in function['block_pcs']} <= owned_set

        positive_variants = [
            ('store-slot', {'delay_slot': (43 << 26) | (29 << 21) | (8 << 16)}),
            ('branch-likely', {'branch_likely': True}),
            ('predicate-base', {'base_register': 2}),
        ]
        for name, options in positive_variants:
            elf.write_bytes(post_delay_fixture(**options))
            variant_base_meta, variant_base = run(
                recomp, elf, root / f'post-delay-{name}-base')
            variant_pilot_meta, variant_pilot = run(
                recomp, elf, root / f'post-delay-{name}-pilot', True)
            for target in (0x10a0, 0x10b0, 0x10c0):
                assert target not in variant_base[0x1000]
                assert target in variant_pilot[0x1000]
            assert variant_base.keys() == variant_pilot.keys()
            assert variant_base[0x1000] <= variant_pilot[0x1000]

        elf.write_bytes(post_delay_fixture(bad_slot=True))
        bad_post_base_meta, bad_post_base = run(
            recomp, elf, root / 'bad-post-base')
        bad_post_pilot_meta, bad_post_pilot = run(
            recomp, elf, root / 'bad-post-pilot', True)
        assert bad_post_base[0x1000] == bad_post_pilot[0x1000]
        assert [
            (int(function['vaddr'], 0),
             tuple(int(pc, 0) for pc in function['owned_instruction_pcs']))
            for function in bad_post_base_meta['functions']
        ] == [
            (int(function['vaddr'], 0),
             tuple(int(pc, 0) for pc in function['owned_instruction_pcs']))
            for function in bad_post_pilot_meta['functions']
        ]
        ir = (root / 'candidate' / 'sub_0x1000_0x1000.ll').read_text()
        assert 'ret i32 3' in ir  # JR must still exit through host dispatch.
        for i, data in enumerate((fixture(0x10a1), fixture(bad_slot=True))):
            elf.write_bytes(data)
            b = run(recomp, elf, root / f'bad-base-{i}')
            c = run(recomp, elf, root / f'bad-pilot-{i}', True)
            assert b[1] == c[1]
            assert [
                (int(function['vaddr'], 0), tuple(int(pc, 0) for pc in function['owned_instruction_pcs']))
                for function in b[0]['functions']
            ] == [
                (int(function['vaddr'], 0), tuple(int(pc, 0) for pc in function['owned_instruction_pcs']))
                for function in c[0]['functions']
            ]
        args = [str(recomp), str(elf), str(root / 'candidate'), '--jump-table-pilot']
        assert subprocess.run(args, capture_output=True).returncode != 0
        args[2] = str(root / 'cached-pilot')
        args.append('--discovery-cache=' + str(root / 'baseline' / 'ee_discovery_cache.bin'))
        assert subprocess.run(args, capture_output=True).returncode != 0
    print('bounded jump-table CFG: passed')


if __name__ == '__main__':
    main()
