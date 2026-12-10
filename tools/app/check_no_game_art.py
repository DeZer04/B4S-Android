"""The legal line for the launcher's game art (B4S, 2026-12-10, agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md
section 10.1): nothing from the game goes into the APK, into git or into anything published. The launcher decodes the art on
the phone from the player's own files into app-private storage (files/art); the repository carries only code and synthetic
test data. This check fails when a raster image, a movie or a game container is found

  1. in the app's resources or assets (app/src/*/res, app/src/*/assets: what the APK carries), or in the art tests
     (tools/app/arttest: synthetic data only, built in the test), whether tracked or not;
  2. anywhere among the files git tracks (screenshots and decoded art are the game's too).

A file is caught by its extension or by its first bytes (PNG, JPEG, GIF, WebP, BMP, DDS, KTX, ASTC, HEIF/AVIF/MP4, MT
Framework ARC and TEX, PS4 PKG and GNF), so a renamed file is caught as well. Vector drawables, fonts and the boot assets
(patches, content profiles) are not images. Our own pictures that must ship (a raster launcher icon, say) go in ALLOW, each
with the reason.

    python -I tools/app/check_no_game_art.py

Exit status 1 when something is found.
"""
import fnmatch
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

# Repo-relative glob patterns of raster files allowed, with the reason. Empty: the launcher has only vector drawables.
ALLOW = {
    # 'app/src/main/res/mipmap-*/ic_launcher*.png': 'our own launcher icon (no game art)',
}

EXTENSIONS = {'.png', '.jpg', '.jpeg', '.gif', '.webp', '.bmp', '.dds', '.tga', '.ktx', '.ktx2', '.astc', '.heic', '.heif',
              '.avif', '.mp4', '.m4v', '.mov', '.webm', '.gnf', '.arc', '.tex', '.pkg', '.at9', '.sfd', '.usm'}


def kind(head):
    """What the first bytes say, or None."""
    if head.startswith(b'\x89PNG'):
        return 'PNG'
    if head.startswith(b'\xff\xd8\xff'):
        return 'JPEG'
    if head.startswith((b'GIF87a', b'GIF89a')):
        return 'GIF'
    if head[:4] == b'RIFF' and head[8:12] == b'WEBP':
        return 'WebP'
    if head[:2] == b'BM' and len(head) >= 18 and int.from_bytes(head[14:18], 'little') in (12, 40, 52, 56, 64, 108, 124):
        return 'BMP'
    if head.startswith(b'DDS '):
        return 'DDS'
    if head.startswith(b'\xabKTX'):
        return 'KTX'
    if head.startswith(b'\x13\xab\xa1\x5c'):
        return 'ASTC'
    if head[4:8] == b'ftyp':
        return 'MP4/HEIF (' + head[8:12].decode('latin1', 'replace') + ')'
    if head.startswith(b'ARC\0'):
        return 'MT Framework ARC'
    if head.startswith(b'TEX\0'):
        return 'MT Framework TEX'
    if head.startswith(b'\x7fCNT'):
        return 'PS4 PKG'
    if head.startswith(b'GNF '):
        return 'PS4 GNF texture'
    return None


def allowed(rel):
    return any(fnmatch.fnmatch(rel, pattern) for pattern in ALLOW)


def look(path, rel, found):
    if allowed(rel):
        return
    try:
        with open(path, 'rb') as f:
            head = f.read(32)
    except OSError:
        return
    what = kind(head)
    if what is None and path.suffix.lower() in EXTENSIONS:
        what = path.suffix.lower()[1:] + ' file'
    if what:
        found.append(f'{rel}: {what}')


def main():
    found = []
    # 1. What the APK carries and the art tests, tracked or not.
    places = [d for src in (REPO / 'app/src').glob('*') for d in (src / 'res', src / 'assets') if d.is_dir()]
    places.append(REPO / 'tools/app/arttest')
    scanned = 0
    for d in places:
        for p in d.rglob('*'):
            if p.is_file():
                scanned += 1
                look(p, p.relative_to(REPO).as_posix(), found)
    # 2. Every file git tracks.
    r = subprocess.run(['git', '-C', str(REPO), 'ls-files', '-z'], capture_output=True)
    tracked = [t for t in r.stdout.decode('utf-8', 'replace').split('\0') if t] if r.returncode == 0 else []
    if r.returncode != 0:
        print('note: git ls-files failed; only the APK folders were checked')
    for rel in tracked:
        p = REPO / rel
        if p.is_file():
            look(p, rel, found)
    found = sorted(set(found))
    print(f'{scanned} files in res/assets/arttest and {len(tracked)} tracked files checked; {len(ALLOW)} allowed pattern(s)')
    for line in found:
        print('FOUND ' + line)
    if found:
        print('FAILED: no game art (no raster image, movie or game container) in the APK folders or in git; our own '
              'pictures go in ALLOW with the reason')
        sys.exit(1)
    print('OK')


if __name__ == '__main__':
    main()
