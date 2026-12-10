"""Runs tools/app/arttest/ArtCodecTest.java (B4S, 2026-12-10, agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md
section 10): the launcher's art decoder (app/src/main/java/io/github/dezer04/b4s/art/ArtCodec.java: ARC and TEX checks, the
PS4 tile order, BC3/BC4 in both endpoint orders, YCbCr, the halving, the scrim measure) on synthetic blocks, with the plain
JDK (no Gradle, no android.jar): ArtCodec and ArtSource are compiled with the pkg reader they use.

    python -I tools/app/check_art.py [--java-home E:/Installers/andr/jbr] [--dump <game folder or base .pkg>] [--update <.pkg>]
                                     [--report]

--dump (or B4S_TEST_DUMP) also runs the extractor's checks and decodes on a local copy of the player's own game: a dump's
uroot folder or the base game's .pkg (--update / B4S_TEST_UPDATE: an update .pkg over it). Only numbers are printed; no pixel
is written anywhere, and nothing of it may enter the repository. Without it that part is skipped (CI never has a dump).
--report (B4S_TEST_REPORT=1): the dump is another region or version, or has a fan update: fallbacks are listed, not failed
(a dedup Lite copy, with b4s-dedup/, is always report-only).
Exit status 1 when the sources do not compile or a check fails.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'app/src/main/java/io/github/dezer04/b4s'
TEST = REPO / 'tools/app/arttest/ArtCodecTest.java'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--java-home', default=os.environ.get('JAVA_HOME') or
                    ('E:/Installers/andr/jbr' if Path('E:/Installers/andr/jbr').is_dir() else None))
    ap.add_argument('--dump', default=os.environ.get('B4S_TEST_DUMP'))
    ap.add_argument('--update', default=os.environ.get('B4S_TEST_UPDATE'))
    ap.add_argument('--report', action='store_true', default=os.environ.get('B4S_TEST_REPORT') == '1',
                    help='another region, version or a fan update: report the fallbacks, do not fail on them')
    a = ap.parse_args()
    bin_dir = Path(a.java_home) / 'bin' if a.java_home else None
    javac = str(bin_dir / 'javac') if bin_dir else 'javac'
    java = str(bin_dir / 'java') if bin_dir else 'java'
    files = [SRC / 'art/ArtCodec.java', SRC / 'art/ArtSource.java', TEST]
    files += sorted((SRC / 'pkg').glob('*.java'))
    files += [p for p in sorted((SRC / 'boot').glob('*.java')) if p.name != 'BootFiles.java']  # GamePreparer needs BootLinker
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'files.txt').write_text('\n'.join(f'"{f}"' for f in files).replace('\\', '/'), encoding='utf-8')
        r = subprocess.run([javac, '-J-Xmx512m', '--release', '17', '-encoding', 'UTF-8', '-nowarn', '-d', str(tmp / 'classes'),
                            '@' + str(tmp / 'files.txt')], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            print('javac FAILED')
            sys.exit(1)
        env = dict(os.environ)
        env.pop('B4S_TEST_DUMP', None)
        env.pop('B4S_TEST_UPDATE', None)
        if a.dump:
            env['B4S_TEST_DUMP'] = a.dump
        if a.update:
            env['B4S_TEST_UPDATE'] = a.update
        env['B4S_TEST_REPORT'] = '1' if a.report else '0'
        r = subprocess.run([java, '-Xmx512m', '-cp', str(tmp / 'classes'), 'io.github.dezer04.b4s.art.ArtCodecTest'], env=env,
                           capture_output=True, text=True, encoding='utf-8', errors='replace')
        print(r.stdout + r.stderr, end='')
        print('OK' if r.returncode == 0 else 'FAILED')
        sys.exit(r.returncode)


if __name__ == '__main__':
    main()
