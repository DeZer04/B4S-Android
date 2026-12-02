"""Phase 0 address audit: reads a basara_pc.exe log and reports where the game's
memory ended up, against Android's 39-bit user address space (512 GiB).

The PC runtime prints every guest mapping:
  Runtime: mapped direct memory <addr>, size=<n>, prot=...
  Runtime: mapped flexible memory <addr>, size=<n>, prot=...
  Runtime: reserved virtual range <addr>, size=<n>

usage: python -I audit_memory.py <basara_pc log>
"""
import re
import sys

GIB = 1 << 30
LIMIT_39BIT = 512 * GIB
MAP_RE = re.compile(r'Runtime: (mapped direct memory|mapped flexible memory|reserved virtual range) '
                    r'(?:0x)?([0-9A-Fa-f]+), size=(\d+)')


def main(path):
    text = open(path, encoding='utf-8', errors='replace').read()
    maps = [(kind, int(addr, 16), int(size)) for kind, addr, size in MAP_RE.findall(text)]
    if not maps:
        sys.exit('no mapping lines found in the log')
    print(f'{len(maps)} mappings in {path}')
    for kind in sorted({k for k, _, _ in maps}):
        rows = [(a, s) for k, a, s in maps if k == kind]
        lo, hi = min(a for a, _ in rows), max(a + s for a, s in rows)
        print(f'  {kind:24s} {len(rows):5d} maps, {sum(s for _, s in rows) / GIB:7.2f} GiB total, '
              f'lowest {lo:#x} ({lo / GIB:.1f} GiB), highest end {hi:#x} ({hi / GIB:.1f} GiB)')
    top = max(a + s for _, a, s in maps)
    over = [(k, a, s) for k, a, s in maps if a + s > LIMIT_39BIT]
    print(f'highest guest address: {top:#x} = {top / GIB:.1f} GiB')
    print(f'over 512 GiB (39-bit limit): {len(over)} mappings')
    for k, a, s in over[:20]:
        print(f'  {k} {a:#x} size {s:#x}')
    print('VERDICT:', 'FITS in a 39-bit address space' if not over else 'DOES NOT FIT as-is')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
