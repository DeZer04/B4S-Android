"""Checks patches-*.bin files the way the runtime takes them (B4S, 2026-12-06, graphics presets:
docs/research/graphics-presets.md):

  - the loader (runtime/b4s/loader.c apply_patches): G3PATCH2/BBPATCH2, the patches' base, then per write an
    image offset and 1..4096 bytes inside a segment of the boot image, overlapping no relocation except a
    whole pointer slot that points into the image; no trailing bytes.
  - with --module, the recompiled game code (librecomp.so; docs/research/recomp-bridge.md "Patched
    variants"): each module function a write lands in needs a native candidate whose FNV-1a matches the
    patched bytes, the original or a variant the lifter made from the patch files it was given. An offset
    with variants and none matching runs under FEX (right, only slower). A function without variants whose
    bytes the patch changes is the danger: the bridge leaves its entry alone, but other native code still
    calls the unpatched lift, so the patch would not apply there. A new combination of existing switches is
    safe when every function it touches gets the same bytes as in a file the module was lifted with.
    A function whose patched bytes branch into patch code outside it (a code cave, as the font canary's jump
    from 0xc32cf2 to 0x1063e20) runs under FEX whatever its hash: the bridge's rule, mirrored here
    (docs/research/crash-evm014.md). Such a function still needs a variant when the module calls its lift directly
    (B4S, 2026-12-07, agent CHEAT, docs/research/cheats.md): those B/BL skip the bridge, so the check fails then.
    For a function without variants the failure line also counts the module's direct B/BL to its lift: the bridge
    runs such a function under FEX (with the patch) from its entry and from b4s_recomp_call, so with none every
    call takes the patch (docs/research/menu-resolution.md); the check still fails until the module has a variant.

    python -I tools/bbprobe/check_patches.py <boot-linked.bin> <patches.bin...> [--module librecomp.so]

Exit status 1 when a file fails the loader's checks or touches a module function without a candidate.
"""
import argparse
import bisect
import struct
import sys
from pathlib import Path

MAX_WRITE = 4096  # loader.c: unsigned char data[4096]


def fnv1a(data):
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def boot_image(path):
    """(segments [(address, size, flags)], relocations [(target, kind)], image bytes) of a BBPROBE5 file,
    read as loader.c reads it."""
    d = Path(path).read_bytes()
    if d[:8] != b'BBPROBE5':
        raise SystemExit(f'{path}: not a BBPROBE5 boot image')
    size, _, ns, nr, ni, _ = struct.unpack_from('<6Q', d, 8)
    pos = 8 + 48 + 40  # then procparam and the main TLS (5 words)
    nm, = struct.unpack_from('<Q', d, pos)
    pos += 8 + 56 * nm
    nb, = struct.unpack_from('<Q', d, pos)
    pos += 8 + 24 * nb
    segments = [struct.unpack_from('<3Q', d, pos + 24 * k) for k in range(ns)]
    pos += 24 * ns + 128 * ni
    relocs = [struct.unpack_from('<QQ', d, pos + 32 * k) for k in range(nr)]
    pos += 32 * nr
    if len(d) - pos != size:
        raise SystemExit(f'{path}: image size {len(d) - pos}, header says {size}')
    return segments, sorted(relocs), d[pos:]


def mapped(segments, address, n):
    return any(address >= a and n <= s and address - a <= s - n for a, s, _ in segments)


def read_patches(path):
    """(base, [(image offset, bytes)], problems) of a patch file, with loader.c's checks on its layout."""
    d = Path(path).read_bytes()
    if len(d) < 24 or d[:8] not in (b'G3PATCH2', b'BBPATCH2'):
        return 0, [], ['invalid patch file (magic)']
    base, count = struct.unpack_from('<QQ', d, 8)
    pos, writes, problems = 24, [], []
    for _ in range(count):
        if pos + 16 > len(d):
            return base, writes, problems + ['truncated']
        off, n = struct.unpack_from('<QQ', d, pos)
        if not 0 < n <= MAX_WRITE or pos + 16 + n > len(d):
            return base, writes, problems + [f'bad patch entry at {off:#x} ({n} B)']
        writes.append((off, d[pos + 16:pos + 16 + n]))
        pos += 16 + n
    if pos != len(d):
        problems.append(f'{len(d) - pos} trailing bytes')
    return base, writes, problems


def loader_check(segments, relocs, base, writes):
    problems = []
    targets = [t for t, _ in relocs]
    for off, data in writes:
        if not mapped(segments, off, len(data)):
            problems.append(f'write at {off:#x} ({len(data)} B) outside the segments')
            continue
        i = bisect.bisect_left(targets, off - 7)
        while i < len(relocs) and relocs[i][0] < off + len(data):
            target, kind = relocs[i]
            i += 1
            if kind or target < off or target + 8 > off + len(data):
                problems.append(f'write at {off:#x} overlaps a relocation at {target:#x}')
                continue
            value, = struct.unpack_from('<Q', data, target - off)
            if value < base or not mapped(segments, value - base, 1):
                problems.append(f'write at {off:#x} puts a pointer outside the image at {target:#x}')
    return problems


def module_tables(path):
    """{offset: (size, fnv1a)} of the originals and {offset: [(size, fnv1a)]} of the variants (b4s_recomp_src,
    b4s_recomp_table, b4s_recomp_variants of the module's symbol tables)."""
    d = Path(path).read_bytes()
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x3a)
    sections = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + k * shentsize) for k in range(shnum)]
    phoff, = struct.unpack_from('<Q', d, 0x20)
    phentsize, phnum = struct.unpack_from('<HH', d, 0x36)
    loads = []
    for k in range(phnum):
        kind, _, off, vaddr, _, filesz, _, _ = struct.unpack_from('<IIQQQQQQ', d, phoff + k * phentsize)
        if kind == 1:
            loads.append((vaddr, off, filesz))
    symbols = {}
    for _, kind, _, _, off, size, link, _, _, _ in sections:
        if kind not in (2, 11):  # SHT_SYMTAB, SHT_DYNSYM
            continue
        strings = sections[link][4]
        for k in range(size // 24):
            name, _, _, _, value, length = struct.unpack_from('<IBBHQQ', d, off + 24 * k)
            n = d[strings + name:d.index(b'\0', strings + name)]
            if n.startswith(b'b4s_recomp_'):
                symbols[n.decode()] = (value, length)

    def file_offset(name):
        vaddr = symbols[name][0]
        for v, o, f in loads:
            if v <= vaddr < v + f:
                return o + vaddr - v
        raise SystemExit(f'{path}: {name} not in a loaded segment')
    for name in ('b4s_recomp_table', 'b4s_recomp_src', 'b4s_recomp_variants'):
        if name not in symbols:
            raise SystemExit(f'{path}: no {name} (a module without b4s_recomp_src has no variants)')
    table, src, var = (file_offset(n) for n in ('b4s_recomp_table', 'b4s_recomp_src', 'b4s_recomp_variants'))
    originals = {}
    for k in range(symbols['b4s_recomp_src'][1] // 8):  # one {size, fnv1a} per table entry
        off, = struct.unpack_from('<Q', d, table + 16 * k)
        originals[off] = struct.unpack_from('<II', d, src + 8 * k)
    variants, k = {}, 0
    while True:
        off, size, h = struct.unpack_from('<QII', d, var + 32 * k)
        if not off:
            break
        variants.setdefault(off, []).append((size, h))
        k += 1
    return originals, variants


def direct_branches(path, offsets):
    """{offset: [module addresses]} of the arm64 B/BL instructions in the module's .text that branch straight to the
    lift of each image offset (b4s_recomp_table's function, resolved through .rela.dyn). B4S, 2026-12-07 (agent
    MENURES): a patched function without variants is unmapped by the bridge (recomp_bridge.cpp Unmap: its entry and
    b4s_recomp_call run it under FEX, with the patch), so only these direct branches would still reach the unpatched
    lift; none means every call runs the patched bytes, under FEX. Informational: the check still fails."""
    d = Path(path).read_bytes()
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x3a)
    sections = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + k * shentsize) for k in range(shnum)]
    names = sections[shstrndx][4]

    def name(s):
        return d[names + s[0]:d.index(b'\0', names + s[0])]
    table = None
    for s in sections:
        if s[1] in (2, 11):
            strings = sections[s[6]][4]
            for k in range(s[5] // 24):
                n, _, _, _, value, length = struct.unpack_from('<IBBHQQ', d, s[4] + 24 * k)
                if d[strings + n:d.index(b'\0', strings + n)] == b'b4s_recomp_table':
                    table = (value, length)
    text = next(s for s in sections if name(s) == b'.text')
    slots = {}  # table slot address of the function pointer -> image offset
    for s in sections:
        if s[1] == 1 and s[3] <= table[0] < s[3] + s[5]:  # SHT_PROGBITS holding the table
            for k in range(table[1] // 16):
                off, = struct.unpack_from('<Q', d, s[4] + table[0] - s[3] + 16 * k)
                if off in offsets:
                    slots[table[0] + 16 * k + 8] = off
    lifts = {}
    for s in sections:
        if s[1] == 4:  # SHT_RELA: R_AARCH64_RELATIVE's addend is the lift's address
            for k in range(s[5] // 24):
                where, _, addend = struct.unpack_from('<QQq', d, s[4] + 24 * k)
                if where in slots:
                    lifts[addend] = slots[where]
    found = {off: [] for off in offsets}
    words = memoryview(d)[text[4]:text[4] + text[5] - text[5] % 4].cast('I')
    for k, w in enumerate(words):
        if w & 0x7C000000 == 0x14000000:  # B, BL
            imm = w & 0x03FFFFFF
            target = text[3] + 4 * k + 4 * (imm - (1 << 26) if imm & 0x02000000 else imm)
            if target in lifts:
                found[lifts[target]].append(text[3] + 4 * k)
    return found


def cave_jumps(originals, variants, patched, writes):
    """{function: (site, target)}: module functions whose patched bytes branch into patch code outside them (bytes
    a write puts outside that function, not at a function entry), as runtime/b4s/recomp_bridge.cpp
    LeaveCaveJumpersToFex finds them: jmp/call rel32, jcc rel32 and jmp/jcc rel8 that overlap a write. The
    bridge runs them under FEX (their lift would strand a native activation per run)."""
    starts = sorted(set(originals) | set(variants))
    size = {f: originals[f][0] if f in originals else max(s for s, _ in variants[f]) for f in starts}

    def containing(a):
        i = bisect.bisect_right(starts, a) - 1
        return starts[i] if i >= 0 and a < starts[i] + size[starts[i]] else None

    def in_write(a):
        return any(o <= a < o + len(b) for o, b in writes)
    found = {}
    for o, b in writes:
        for p in range(max(o - 5, 0), o + len(b)):
            op = patched[p]
            if op in (0xE8, 0xE9):
                length, rel = 5, struct.unpack_from('<i', patched, p + 1)[0]
            elif op == 0x0F and patched[p + 1] & 0xF0 == 0x80:
                length, rel = 6, struct.unpack_from('<i', patched, p + 2)[0]
            elif op == 0xEB or op & 0xF0 == 0x70:
                length, rel = 2, struct.unpack_from('<b', patched, p + 1)[0]
            else:
                continue
            if p + length <= o:
                continue
            f, target = containing(p), p + length + rel
            if f is None or f in found or containing(target) == f or target in size or not in_write(target):
                continue
            found[f] = (p, target)
    return found


def module_check(originals, variants, image, writes):
    """(native, fex, bypass, caves): the module functions the writes change, by what will run them; caves: those
    of them left to FEX because they jump into a code cave ({function: (site, target)})."""
    starts = sorted(set(originals) | set(variants))
    patched = bytearray(image)
    for off, data in writes:
        patched[off:off + len(data)] = data
    caves = cave_jumps(originals, variants, patched, writes)
    native, fex, bypass = [], [], []
    for f in sorted({starts[i] for i in (bisect.bisect_right(starts, o + len(b) - 1) - 1 for o, b in writes) if i >= 0}):
        candidates = ([originals[f]] if f in originals else []) + variants.get(f, [])
        span = max(s for s, _ in candidates)
        if not any(o < f + span and o + len(b) > f for o, b in writes):
            continue  # the write lies after this function's hashed bytes (another function, not in the module)
        if f in caves:
            fex.append(f)
        elif any(fnv1a(patched[f:f + s]) == h for s, h in candidates):
            native.append(f)
        elif f in variants:
            fex.append(f)
        else:
            bypass.append(f)
    return native, fex, bypass, caves


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('boot')
    ap.add_argument('patches', nargs='+')
    ap.add_argument('--module', help='librecomp.so: also check its native candidates for the patched functions')
    a = ap.parse_args()
    segments, relocs, image = boot_image(a.boot)
    tables = module_tables(a.module) if a.module else None
    failed = False
    for p in a.patches:
        base, writes, problems = read_patches(p)
        problems += loader_check(segments, relocs, base, writes)
        line = f'{Path(p).name}: {len(writes)} writes, {sum(len(b) for _, b in writes)} B, base {base:#x}'
        if tables:
            native, fex, bypass, caves = module_check(*tables, image, writes)
            line += f'; module: {len(native)} functions native'
            if fex:
                line += f', {len(fex)} under FEX ({", ".join(hex(f) for f in fex)})'
            for f, (site, target) in sorted(caves.items()):
                line += f'; {f:#x} jumps into patch code outside it ({site:#x} -> {target:#x}): FEX'
            # B4S, 2026-12-07 (agent CHEAT): the bridge sends such a function to FEX from its entry and from
            # b4s_recomp_call only. Without variants the lifter leaves the module's direct B/BL to its unpatched
            # lift (AddLife: 47 of them in all6c-sr), so those callers would skip the patch: a failure, as for bypass.
            unrouted = [f for f in caves if f not in tables[1]]
            if unrouted:
                direct = direct_branches(a.module, set(unrouted))
                for f in sorted(unrouted):
                    if direct[f]:
                        problems.append(f'{f:#x} jumps into patch code but has no variant: {len(direct[f])} direct B/BL '
                                        f'to its unpatched lift in the module (at {", ".join(hex(x) for x in direct[f][:4])})')
            if bypass:
                direct = direct_branches(a.module, set(bypass))
                problems.append(f'module functions without a variant: {", ".join(hex(f) for f in bypass)} ('
                                + '; '.join(f'{f:#x}: {len(direct[f])} direct B/BL to its lift in the module'
                                            + (f' at {", ".join(hex(x) for x in direct[f][:4])}' if direct[f]
                                               else ', so every call runs the patch under FEX') for f in bypass)
                                + ')')
        print(line + ('' if problems else ': OK'))
        for problem in problems:
            print(f'  FAIL {problem}')
        failed |= bool(problems)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
