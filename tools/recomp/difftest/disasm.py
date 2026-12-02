"""Disassemble functions of the linked boot image (BBPROBE5) by image offset, for reading difftest failures.

usage: python3 disasm.py boot-linked.bin candidates.jsonl <hex offset>...     (capstone on PYTHONPATH)

The function's end comes from candidates.jsonl (its .eh_frame range). Prints to stdout; the output is
game code, keep it on the test host.
"""
import json
import struct
import sys

import capstone


def image_reader(path):
    """Returns read(offset, size) over the boot image's memory image (relocations not applied)."""
    data = open(path, 'rb').read()
    if data[:8] != b'BBPROBE5':
        raise SystemExit(f'{path}: not BBPROBE5')
    size, _, ns, nr, ni, _ = struct.unpack_from('<6Q', data, 8)
    pos = 8 + 6 * 8 + 5 * 8
    nm, = struct.unpack_from('<Q', data, pos)
    pos += 8 + nm * 7 * 8
    nb, = struct.unpack_from('<Q', data, pos)
    pos += 8 + nb * 3 * 8 + ns * 3 * 8 + ni * 128 + nr * 4 * 8
    if len(data) - pos != size:
        raise SystemExit('unexpected boot image layout')
    return lambda off, n: data[pos + off:pos + off + n]


def main():
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    read = image_reader(sys.argv[1])
    sizes = {}
    for line in open(sys.argv[2]):
        f = json.loads(line)
        sizes[int(f['off'], 16)] = f['size']
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    for arg in sys.argv[3:]:
        off = int(arg, 16)
        size = sizes.get(off, 256)
        print(f'; function {off:x} ({size} bytes{"" if off in sizes else ", no FDE: 256 bytes shown"})')
        for insn in md.disasm(read(off, size), off):
            print(f'  {insn.address:8x}  {insn.bytes.hex():<24} {insn.mnemonic} {insn.op_str}')
        print()


if __name__ == '__main__':
    main()
