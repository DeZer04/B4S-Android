"""The legal line for the launcher's game art (B4S, 2026-12-10, agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md
section 10.1): nothing from the game goes into the APK, into git or into anything published. The launcher decodes the art on
the phone from the player's own files into app-private storage (files/art); the repository carries only code and synthetic
test data. This check fails when a raster image, a movie or a game container is found

  1. in the app's resources or assets (app/src/*/res, app/src/*/assets: what the APK carries), or in the art tests
     (tools/app/arttest: synthetic data only, built in the test), whether tracked or not;
  2. anywhere among the files git tracks (screenshots and decoded art are the game's too).

A file is caught by its extension or by its first bytes (PNG, JPEG, GIF, WebP, BMP, DDS, KTX, ASTC, HEIF/AVIF/MP4, MT
Framework ARC and TEX, PS4 PKG and GNF), so a renamed file is caught as well. Vector drawables, fonts and the boot assets
(patches, content profiles) are not images. Our own pictures that must ship go in ALLOW, each by its exact path and sha256
with the reason (B4S, 2026-12-11: the app's logo); any other file, or an allowed path with other bytes, still fails.

    python -I tools/app/check_no_game_art.py

Exit status 1 when something is found.
"""
import hashlib
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

# B4S, 2026-12-11 (agent LOGO): the raster files allowed, each by its exact repo-relative path and sha256. All of them are the
# project's own logo, the kabuto with the mitsudomoe crest, made by the owner for this project (2026-12-11): not game art,
# nothing from Capcom. tools/app/make_icons.py writes them from the owner's 1254 px sources (kept outside the repository)
# and prints these hashes: the launcher icon's foreground and themed (monochrome) layers at mdpi..xxxhdpi and the in-app
# emblem (Ui.emblem), for the normal app (main) and B4S Lite (lite).
ALLOW = {
    'app/src/main/res/mipmap-mdpi/ic_launcher_foreground.webp':
        '84a70ed4166825e2cd65b0c8b30ceebfdcd5f70155e92151093bef83e9aeea71',
    'app/src/main/res/mipmap-mdpi/ic_launcher_monochrome.webp':
        'ba373f4a0178a953cd7a9ebd44b543ca447cbd46f6c8508a46b8fcd124d74b0d',
    'app/src/main/res/mipmap-hdpi/ic_launcher_foreground.webp':
        '364c850c5a1c55736434a94f00cdebf3eb16f9da5a6ae65e2e5f43dccc57689d',
    'app/src/main/res/mipmap-hdpi/ic_launcher_monochrome.webp':
        '5634d6a30d8758a69321e25c4512e5eae96eb5cb2c0a15be75a81b93cd2ff909',
    'app/src/main/res/mipmap-xhdpi/ic_launcher_foreground.webp':
        '68fd37faf1088eedce95f795e7c0148794d4dd60d318834b68ed55e6034d60cb',
    'app/src/main/res/mipmap-xhdpi/ic_launcher_monochrome.webp':
        'ebbabb82051899f03df688a50000ae4850f89fa221acb7fe7b1ef8485e6ff7e8',
    'app/src/main/res/mipmap-xxhdpi/ic_launcher_foreground.webp':
        'f9bb41d85309610b2398f305904710bd5f6ba1b5b39a2efb62d3c53699fcf7e5',
    'app/src/main/res/mipmap-xxhdpi/ic_launcher_monochrome.webp':
        '483cefcad97d9b8b59764d7fb6cd52a2f71d1dbf87a23045d402784434954157',
    'app/src/main/res/mipmap-xxxhdpi/ic_launcher_foreground.webp':
        '8ec36c9c32a61cbbe482227b7352f6a33ab15e00499cbe735375bc2a73192ed6',
    'app/src/main/res/mipmap-xxxhdpi/ic_launcher_monochrome.webp':
        'a613f139dba09727ebb70b6163b6520c113f1ef77399626afbd4cffb5cda496d',
    'app/src/main/res/drawable-xxhdpi/b4s_emblem.webp':
        'df10eb68925ab3a3dfb2fca4647942eedaf1f9053eaa9063d25fbb6989231812',
    'app/src/main/res/drawable-xxxhdpi/b4s_emblem.webp':
        '422a006c9478f2a32bec92f0947d21e40387609948569abb8bfb8b211cc3523d',
    'app/src/lite/res/mipmap-mdpi/ic_launcher_foreground.webp':
        '115008484ff528bd358c98f3ac94413849eeeec1c14c4eb86e840726399c4bdc',
    'app/src/lite/res/mipmap-mdpi/ic_launcher_monochrome.webp':
        'dc4fb5cc852bb019d0482e59799e4b6d91a6943dd0e911358241091fa792c202',
    'app/src/lite/res/mipmap-hdpi/ic_launcher_foreground.webp':
        '0a7610df337b73bca3686a1c7cba03c6b1199853ac7f9036f3cb9a82949bef02',
    'app/src/lite/res/mipmap-hdpi/ic_launcher_monochrome.webp':
        'ceaeeb0cf89e89444c836c26ea58555cbe874b264afb351162876ca30f9f9048',
    'app/src/lite/res/mipmap-xhdpi/ic_launcher_foreground.webp':
        'a0542d68e0618456d54db0c3d405399242d658b094683320f0f68dcd628d53f7',
    'app/src/lite/res/mipmap-xhdpi/ic_launcher_monochrome.webp':
        'a35915769739cc2a75f6803ab4895fcc8794aee3b611ce95987b8fc5eed9db36',
    'app/src/lite/res/mipmap-xxhdpi/ic_launcher_foreground.webp':
        'dff077be8898b6354a4814cd0f62f5b680e22af0166f991e217b202fef593208',
    'app/src/lite/res/mipmap-xxhdpi/ic_launcher_monochrome.webp':
        '6abad92c96124bfe0d69453e443352054a7409564c21b6302d1009c85556ba35',
    'app/src/lite/res/mipmap-xxxhdpi/ic_launcher_foreground.webp':
        'f62b3551fda2fe6ad25ff709796b226751b6bd43487b3ecb11fd3767d35369f9',
    'app/src/lite/res/mipmap-xxxhdpi/ic_launcher_monochrome.webp':
        '665b1d732ee55f68b8ee19b81bb2e636c69eaf3fb829282dc0d8f0e1f48af94a',
    'app/src/lite/res/drawable-xxhdpi/b4s_emblem.webp':
        'fa7ce9f6c871dd3c640ce0ad48c07d5cf0c15d7a511f2b7910027e01e776828a',
    'app/src/lite/res/drawable-xxxhdpi/b4s_emblem.webp':
        'bd3b92bd92917ecc542dbb92620ab70a4f63e99ce5d4cc12e64600ef0acb1a72',
    # B4S, 2026-12-11 (agent PAGES): the download page's crest and favicon (site/, GitHub Pages), a byte-for-byte copy
    # of the normal app's xxxhdpi emblem above.
    'site/b4s_emblem.webp':
        '422a006c9478f2a32bec92f0947d21e40387609948569abb8bfb8b211cc3523d',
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


def look(path, rel, found):
    try:
        with open(path, 'rb') as f:
            head = f.read(32)
    except OSError:
        return
    what = kind(head)
    if what is None and path.suffix.lower() in EXTENSIONS:
        what = path.suffix.lower()[1:] + ' file'
    if what and rel in ALLOW:
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        if digest == ALLOW[rel]:
            return
        what += f' (an allowed path, but sha256 {digest[:16]}... is not the allowed {ALLOW[rel][:16]}...)'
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
    print(f'{scanned} files in res/assets/arttest and {len(tracked)} tracked files checked; {len(ALLOW)} allowed file(s)')
    for line in found:
        print('FOUND ' + line)
    if found:
        print('FAILED: no game art (no raster image, movie or game container) in the APK folders or in git; our own '
              'pictures go in ALLOW by path and sha256, with the reason')
        sys.exit(1)
    print('OK')


if __name__ == '__main__':
    main()
