"""Test game folders for tools/app/boottest/boottest.sh, made from the PC's copy of the game. Output goes
outside the repo (game data): <cases dir>/<name>/.

  v100       the base game's eboot.bin (v1.00) with the v1.02 modules, no param.sfo: builds, not verified;
             Python and Java must still agree byte for byte (a second eboot for the comparison)
  elf        v1.02 as a plain ELF eboot (the SELF's segments at their offsets with its ELF header):
             the plain-ELF path; must give the v1.02 file
  nomodule   eboot.bin without sce_module                      -> MISSING_FILE
  wrongver   param.sfo with APP_VER 01.00                      -> WRONG_VERSION
  wronggame  param.sfo with TITLE_ID CUSA00000                 -> WRONG_GAME
  encrypted  eboot.bin with an encrypted segment flag          -> ENCRYPTED

usage: python -I make_cases.py <v1.02 game dir> <v1.00 eboot.bin> <cases dir>
"""
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'bbprobe'))
import prepare  # noqa: E402


def sfo_set(data, key, value):
    """param.sfo with the string value of key replaced (same length or shorter)."""
    d = bytearray(data)
    _, _, keys, values, count = struct.unpack_from('<4sIIII', d, 0)
    for i in range(count):
        ko, fmt, length, size, off = struct.unpack_from('<HHIII', d, 20 + i * 16)
        name = d[keys + ko:d.index(0, keys + ko)].decode()
        if name == key:
            raw = value.encode() + b'\0'
            assert len(raw) <= size
            d[values + off:values + off + size] = raw.ljust(size, b'\0')
            struct.pack_into('<I', d, 20 + i * 16 + 4, len(raw))
            return bytes(d)
    raise KeyError(key)


def game(cases, name, src, eboot=None, modules=True, sfo=None):
    root = cases / name
    if root.exists():
        shutil.rmtree(root)
    (root / 'sce_sys').mkdir(parents=True)
    if isinstance(eboot, bytes):
        (root / 'eboot.bin').write_bytes(eboot)
    else:
        shutil.copyfile(eboot or src / 'eboot.bin', root / 'eboot.bin')
    if modules:
        (root / 'sce_module').mkdir()
        for m in ('libc.prx', 'libSceFios2.prx'):
            shutil.copyfile(src / 'sce_module' / m, root / 'sce_module' / m)
    if sfo is not None:
        (root / 'sce_sys' / 'param.sfo').write_bytes(sfo)
    print(f'{name}: {root}')


def main(src, v100, cases):
    src, cases = Path(src), Path(cases)
    sfo = (src / 'sce_sys' / 'param.sfo').read_bytes()
    game(cases, 'v100', src, eboot=Path(v100))
    raw = (src / 'eboot.bin').read_bytes()
    elf, header, ph, _, _ = prepare.parse_self(raw)
    count, = struct.unpack_from('<H', raw, 0x18)
    elf_off = 0x20 + count * 0x20
    phoff, = struct.unpack_from('<Q', raw, elf_off + 0x20)
    head = raw[elf_off:elf_off + phoff + header['phnum'] * 0x38]
    elf = bytearray(elf)
    assert not any(elf[:len(head)]), 'ELF header overlaps a segment'
    elf[:len(head)] = head
    game(cases, 'elf', src, eboot=bytes(elf), sfo=sfo)
    game(cases, 'nomodule', src, modules=False, sfo=sfo)
    game(cases, 'wrongver', src, sfo=sfo_set(sfo, 'APP_VER', '01.00'))
    game(cases, 'wronggame', src, sfo=sfo_set(sfo, 'TITLE_ID', 'CUSA00000'))
    enc = bytearray(raw)
    for i in range(count):
        flags, = struct.unpack_from('<Q', enc, 0x20 + i * 0x20)
        if flags & 0x800:
            struct.pack_into('<Q', enc, 0x20 + i * 0x20, flags | 2)
            break
    game(cases, 'encrypted', src, eboot=bytes(enc), sfo=sfo)


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
