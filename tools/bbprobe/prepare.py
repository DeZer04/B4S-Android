"""Open replacement for the PC port's private scripts/prepare.py.

Turns the game's eboot.bin (fake-signed SELF or plain ELF) into out/boot.bin in the
BBPROBE2 format that scripts/link_modules.py reads:

  header   '<8s6Q'  magic, image size, entry, segment count, relocation count,
                    import count, capabilities (bit 0: libc is linked natively)
  segments '<3Q'    address, memory size, PF flags & 7          (image-relative)
  names    128 B    import symbol names as spelled in the eboot ("NID#lib#mod")
  relocs   '<QQqq'  target, kind (0 image-relative, 1 function import,
                    2 data import), value (address or import index), addend
  image             flat memory image of the PT_LOAD/RELRO segments, base 0

Also provides parse_self, span and unpack with the signatures link_modules.py expects.
Written from the loader (src/probe.c) and linker (scripts/link_modules.py) sources.
"""
import struct

SELF_MAGIC = 0x1D3D154F
PT_LOAD, PT_DYNAMIC, PT_SCE_DYNLIBDATA, PT_SCE_RELRO = 1, 2, 0x61000000, 0x61000010


def span(data, offset, length):
    if offset < 0 or length < 0 or offset + length > len(data):
        raise ValueError(f'range {offset:#x}+{length:#x} outside {len(data):#x} bytes')
    return data[offset:offset + length]


def unpack(fmt, data, pos):
    span(data, pos, struct.calcsize(fmt))
    return struct.unpack_from(fmt, data, pos)


def parse_self(data):
    """Returns (elf, header, ph, entries, missing): elf holds each program header's
    bytes at its p_offset; missing lists headers with file data the SELF lacks."""
    if data[:4] == b'\x7fELF':
        elf_off, entries = 0, []
    elif unpack('<I', data, 0)[0] == SELF_MAGIC:
        count, = unpack('<H', data, 0x18)
        entries = [unpack('<4Q', data, 0x20 + i * 0x20) for i in range(count)]
        elf_off = 0x20 + count * 0x20
    else:
        raise ValueError('not a SELF or ELF file')
    if span(data, elf_off, 4) != b'\x7fELF':
        raise ValueError('no ELF header inside the SELF')
    entry, phoff = unpack('<QQ', data, elf_off + 0x18)
    phentsize, phnum = unpack('<HH', data, elf_off + 0x36)
    header = dict(entry=entry, phnum=phnum, type=unpack('<H', data, elf_off + 0x10)[0])
    ph = []
    for i in range(phnum):
        t, f, off, vaddr, _, filesz, memsz, align = unpack('<IIQQQQQQ', data, elf_off + phoff + i * phentsize)
        ph.append(dict(index=i, type=t, flags=f, offset=off, vaddr=vaddr, filesz=filesz, memsz=memsz, align=align))
    if not entries:
        return data, header, ph, entries, []
    elf = bytearray(max((p['offset'] + p['filesz'] for p in ph), default=0))
    covered = set()
    for flags, file_offset, file_size, _ in entries:
        if not flags & 0x800:  # metadata, not a program segment
            continue
        if flags & 0xA:
            raise ValueError('encrypted or compressed SELF segment: needs a decrypted (fake-signed) eboot')
        p = ph[(flags >> 20) & 0xFFF]
        elf[p['offset']:p['offset'] + file_size] = span(data, file_offset, file_size)
        covered.add(p['index'])
    missing = [p['index'] for p in ph if p['filesz'] and p['index'] not in covered
               and not any(q['index'] in covered and q['offset'] <= p['offset'] and
                           p['offset'] + p['filesz'] <= q['offset'] + q['filesz'] for q in ph)]
    return bytes(elf), header, ph, entries, missing


def prepare(game, out):
    """Writes out/boot.bin (BBPROBE2) for game/eboot.bin."""
    elf, header, ph, _, missing = parse_self((game / 'eboot.bin').read_bytes())
    # SCE comment/version segments (0x6fffff00/01) are not part of a SELF; only
    # the segments the loader reads must be there.
    needed = {PT_LOAD, PT_DYNAMIC, PT_SCE_DYNLIBDATA, PT_SCE_RELRO, 0x61000001}
    if any(ph[i]['type'] in needed for i in missing):
        raise ValueError(f'eboot segments without data: {missing}')
    loads = [p for p in ph if p['type'] in (PT_LOAD, PT_SCE_RELRO) and p['memsz']]
    size = max(p['vaddr'] + p['memsz'] for p in loads)
    image = bytearray(size)
    segments = []
    for p in loads:
        if p['filesz'] > p['memsz'] or p['vaddr'] % 0x4000:
            raise ValueError(f"unsupported segment {p['index']}")
        image[p['vaddr']:p['vaddr'] + p['filesz']] = span(elf, p['offset'], p['filesz'])
        segments.append((p['vaddr'], p['memsz'], p['flags'] & 7))

    dp = next(p for p in ph if p['type'] == PT_DYNAMIC)
    tags = {}
    for pos in range(dp['offset'], dp['offset'] + dp['filesz'], 16):
        tag, value = unpack('<QQ', elf, pos)
        if not tag:
            break
        tags.setdefault(tag, value)
    lp = next(p for p in ph if p['type'] == PT_SCE_DYNLIBDATA)
    blob = span(elf, lp['offset'], lp['filesz'])
    strings = span(blob, tags[0x61000035], tags[0x61000037])
    symtab = span(blob, tags[0x61000039], tags[0x6100003F])
    symbols = []
    for pos in range(0, len(symtab), 24):
        n, info, _, section, value, _ = unpack('<IBBHQQ', symtab, pos)
        symbols.append(dict(name=strings[n:strings.index(0, n)].decode('ascii'), type=info & 15,
                            binding=info >> 4, section=section, value=value))

    def mapped(address):
        return any(s[0] <= address and address + 8 <= s[0] + s[1] for s in segments)

    names, index, relocs = [], {}, []
    for ot, st in ((0x61000029, 0x6100002D), (0x6100002F, 0x61000031)):
        table = span(blob, tags[ot], tags[st])
        for pos in range(0, len(table), 24):
            target, info, addend = unpack('<QQq', table, pos)
            kind, symbol = info & 0xFFFFFFFF, symbols[info >> 32]
            if not mapped(target):
                raise ValueError(f'relocation outside image {target:#x}')
            if kind == 8:  # R_X86_64_RELATIVE
                relocs.append((target, 0, addend, 0))
            elif kind in (1, 6, 7):  # R_X86_64_64, GLOB_DAT, JUMP_SLOT
                if symbol['section'] == 0xFFF1:  # absolute symbol
                    struct.pack_into('<Q', image, target, symbol['value'] + addend)
                elif symbol['section']:  # defined in the eboot
                    relocs.append((target, 0, symbol['value'] + addend, 0))
                elif symbol['name'].count('#') != 2 and symbol['binding'] == 2:
                    struct.pack_into('<Q', image, target, 0)  # weak undefined (module_start/stop)
                else:
                    if symbol['name'].count('#') != 2:
                        raise ValueError(f"unlinkable import {symbol['name']!r}")
                    rk = 2 if symbol['type'] == 1 else 1
                    if (rk == 1 and addend) or not 0 <= addend < 4096:
                        raise ValueError(f"unsupported import addend {addend} for {symbol['name']}")
                    if symbol['name'] not in index:
                        index[symbol['name']] = len(names)
                        names.append(symbol['name'])
                    relocs.append((target, rk, index[symbol['name']], addend))
            else:
                raise ValueError(f'unsupported relocation type {kind}')

    entry = header['entry']
    if entry >= size:
        raise ValueError('entry point outside image')
    capabilities = 1  # libc.prx is linked natively by link_modules.py
    with (out / 'boot.bin').open('wb') as f:
        f.write(struct.pack('<8s6Q', b'BBPROBE2', size, entry, len(segments), len(relocs), len(names), capabilities))
        for s in segments:
            f.write(struct.pack('<3Q', *s))
        for name in names:
            if len(name.encode()) >= 128:
                raise ValueError('import name too long')
            f.write(name.encode().ljust(128, b'\0'))
        for r in relocs:
            f.write(struct.pack('<QQqq', *r))
        f.write(image)
    print(f'boot.bin: image {size:#x}, entry {entry:#x}, {len(segments)} segments, '
          f'{len(relocs)} relocations, {len(names)} imports')
