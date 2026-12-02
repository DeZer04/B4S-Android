"""Checks the files app/src/main/assets/boot/ bundles (or a folder given) hold no game data.

  patches-*.bin     G3PATCH2 (krixsan's basara4_patches.write_patches): per write the image offset and
                    our replacement bytes. Each write is compared with the original eboot bytes at that
                    offset: a write equal to the original (a copy of game bytes) fails the check; byte
                    runs that happen to equal the original (x86 encodings we re-emit, e.g. the same
                    vmovss operand) are counted and listed.
  import_names.txt  "NID library symbol": every NID must be the PS4 NID hash of its symbol name (so the
                    file holds names and hashes of them only: SDK library/function names, no game bytes).
  content-nodlc.bin BBCONT02 with no add-ons (32 bytes, ours: tools/phone).

usage: python -I check_bundled.py <game dir with eboot.bin> <folder with the files>
"""
import base64
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'bbprobe'))
import prepare  # noqa: E402

NID_SUFFIX = bytes.fromhex('518D64A635DED8C1E6B039B1C3E55230')  # gen_import_names.py


def name_to_nid(name):
    digest = hashlib.sha1(name.encode() + NID_SUFFIX).digest()[:8][::-1]
    return base64.b64encode(digest, altchars=b'+-').decode().rstrip('=')


def eboot_image(game):
    elf, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    loads = [p for p in ph if p['type'] == 1]
    image = bytearray(max(p['vaddr'] + p['filesz'] for p in loads))
    for p in loads:
        image[p['vaddr']:p['vaddr'] + p['filesz']] = elf[p['offset']:p['offset'] + p['filesz']]
    return bytes(image)


def check_patches(path, image):
    d = path.read_bytes()
    magic, base, count = struct.unpack_from('<8sQQ', d, 0)
    if magic not in (b'G3PATCH2', b'BBPATCH2'):
        return [f'{path.name}: not G3PATCH2']
    pos, errors, equal, total, longest, notes = 24, [], 0, 0, 0, []
    for _ in range(count):
        off, n = struct.unpack_from('<QQ', d, pos)
        data = d[pos + 16:pos + 16 + n]
        pos += 16 + n
        orig = image[off:off + n]
        if len(orig) != n:
            errors.append(f'{path.name}: write at {off:#x} outside the image')
            continue
        same = sum(a == b for a, b in zip(data, orig))
        run = cur = 0
        for a, b in zip(data, orig):
            cur = cur + 1 if a == b else 0
            run = max(run, cur)
        if data == orig:
            errors.append(f'{path.name}: write at {off:#x} ({n} B) equals the game bytes')
        equal += same
        total += n
        longest = max(longest, run)
        if run >= 8:
            notes.append(f'{off:#x}+{n}: {run} B run equal to the original')
    if pos != len(d):
        errors.append(f'{path.name}: trailing bytes')
    print(f'{path.name:42} {count:3} writes {total:4} B, {equal:3} B coincide with the original '
          f'(longest run {longest}){"; " + "; ".join(notes) if notes else ""}')
    return errors


def main(game, folder):
    folder = Path(folder)
    image = eboot_image(game)
    errors = []
    for p in sorted(folder.glob('patches-*.bin')):
        errors += check_patches(p, image)
    names = folder / 'import_names.txt'
    if names.is_file():
        lines = [l for l in names.read_text(encoding='utf-8').splitlines() if l and not l.startswith('#')]
        bad = [l for l in lines if len(l.split()) != 3 or name_to_nid(l.split()[2]) != l.split()[0]]
        print(f'import_names.txt: {len(lines)} lines, {len(bad)} whose NID is not the hash of the symbol name')
        errors += [f'import_names.txt: {l}' for l in bad[:10]]
    cont = folder / 'content-nodlc.bin'
    if cont.is_file():
        d = cont.read_bytes()
        ok = len(d) == 32 and d[:8] == b'BBCONT02' and d[8:12] == b'\3\0\0\0' and not any(d[12:])
        print(f'content-nodlc.bin: {len(d)} B, {"BBCONT02 without add-ons" if ok else "UNEXPECTED"}')
        if not ok:
            errors.append('content-nodlc.bin: unexpected contents')
    for e in errors:
        print('FAIL', e)
    sys.exit(1 if errors else 0)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
