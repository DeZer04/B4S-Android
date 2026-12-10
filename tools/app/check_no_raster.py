"""No game art in the APK (B4S, 2026-12-10, dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §10.1, §10.6):
every file under app/src/*/res and app/src/*/assets is checked, by its name and its first bytes, for raster images and
for the game's own containers. The launcher's art comes only from the player's own data at run time (ArtStore, into
the app's private files); what the APK carries is vectors (res/drawable/*.xml), fonts (res/font, OFL), text and the
boot/patch files.

    python -I tools/app/check_no_raster.py

Refused: PNG, JPEG, GIF, WebP, BMP, HEIF/AVIF, KTX, DDS, ASTC, PVR, and the game's ARC / TEX containers, wherever they
are and whatever they are named; also any file with a raster extension. ALLOWLIST takes exceptions (the launcher icon,
should it ever become a raster), each by its path from the repository's root. Exit status 1 when anything is found.
"""
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ROOTS = [p for flavor in sorted((REPO / 'app/src').iterdir()) if flavor.is_dir() for p in (flavor / 'res', flavor / 'assets')
         if p.is_dir()]
# Exceptions, by path from the repository's root (forward slashes): the launcher icon only, if it is ever a raster.
ALLOWLIST = {
    # 'app/src/main/res/mipmap-xxxhdpi/ic_launcher.png',
}
RASTER_EXT = {'.png', '.jpg', '.jpeg', '.gif', '.webp', '.bmp', '.heic', '.heif', '.avif', '.ktx', '.ktx2', '.dds',
              '.astc', '.pvr', '.tga', '.tif', '.tiff', '.ico', '.gnf', '.arc', '.tex'}
MAGIC = [
    (b'\x89PNG', 'PNG'), (b'\xff\xd8\xff', 'JPEG'), (b'GIF8', 'GIF'), (b'BM', 'BMP?'), (b'\xabKTX', 'KTX'),
    (b'DDS ', 'DDS'), (b'\x13\xab\xa1\x5c', 'ASTC'), (b'PVR\x03', 'PVR'), (b'ARC\x00', 'game ARC archive'),
    (b'TEX\x00', 'game TEX texture'), (b'GNF ', 'GNF texture'),
]


def kind(head):
    """What the first bytes say, or None."""
    if head[:4] == b'RIFF' and head[8:12] == b'WEBP':
        return 'WebP'
    if head[4:8] == b'ftyp' and head[8:12] in (b'heic', b'heix', b'avif', b'mif1', b'msf1'):
        return 'HEIF/AVIF'
    for magic, name in MAGIC:
        if head.startswith(magic):
            # "BM" alone is too short to be sure: a bitmap also has its file size at 2 and a header size at 14.
            if name == 'BMP?' and not (len(head) >= 18 and head[14] in (12, 40, 52, 56, 108, 124)):
                continue
            return name.rstrip('?')
    return None


def main():
    found = []
    count = 0
    for root in ROOTS:
        for f in sorted(root.rglob('*')):
            if not f.is_file():
                continue
            count += 1
            rel = f.relative_to(REPO).as_posix()
            if rel in ALLOWLIST:
                continue
            with open(f, 'rb') as fh:
                head = fh.read(32)
            what = kind(head)
            if f.suffix.lower() in RASTER_EXT:
                found.append(f'{rel}: raster or game-data extension {f.suffix}' + (f' ({what})' if what else ''))
            elif what:
                found.append(f'{rel}: {what} data')
    for line in found:
        print('ERROR:', line)
    print(f'{count} files under {", ".join(r.relative_to(REPO).as_posix() for r in ROOTS)}: '
          + ('OK, no raster images or game containers' if not found else f'FAILED ({len(found)})'))
    sys.exit(1 if found else 0)


if __name__ == '__main__':
    main()
