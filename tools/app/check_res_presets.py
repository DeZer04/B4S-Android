"""Runs tools/app/restest/ResPresetTest.java against the app's own classes, both editions (B4S, 2026-12-10, agent RES2K;
docs/research/res-2k-2026-12-10.md): the launcher's pure logic for the 1080p and 2K presets (tables, sizes, wide tiers, the
flagship GPU rule, B4S Lite's list) without Gradle (the PC has too little memory for it). Every app source is compiled
with javac against android.jar, with stub BuildConfig (LITE false / true) and R classes; the test only calls methods
that need no Context.

    python -I tools/app/check_res_presets.py [--java-home E:/Installers/andr/jbr] [--android-jar .../android-35/android.jar]

Exit status 1 when the sources do not compile or a check fails in either edition.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'app/src/main/java'
TEST = REPO / 'tools/app/restest/ResPresetTest.java'
PKG = 'io/github/dezer04/b4s'


def stubs(out, lite):
    """BuildConfig with the fields the sources read, and R with every R.<group>.<name> they use."""
    (out / PKG).mkdir(parents=True, exist_ok=True)
    (out / PKG / 'BuildConfig.java').write_text(
        'package io.github.dezer04.b4s;\npublic final class BuildConfig {\n'
        f'  public static final boolean LITE = {str(lite).lower()};\n'
        '  public static final String APK_PREFIX = "b4s-";\n'
        '  public static final String APPLICATION_ID = "io.github.dezer04.b4s";\n'
        '  public static final String BUILD_TYPE = "debug";\n'
        '  public static final boolean CPU_V80 = false;\n'
        f'  public static final String DATA_DIR = "{"B4S-Lite" if lite else "B4S"}";\n'
        f'  public static final boolean HUD_MINIMAL_DEFAULT = {str(lite).lower()};\n'
        '  public static final boolean PGO = false;\n'
        '  public static final int VERSION_CODE = 1;\n'
        '  public static final String VERSION_NAME = "test";\n}\n', encoding='utf-8')
    groups = {}
    for f in SRC.rglob('*.java'):
        for m in re.finditer(r'(?<![\w.])R\.([a-z]+)\.(\w+)', f.read_text(encoding='utf-8')):
            groups.setdefault(m.group(1), set()).add(m.group(2))
    body = ''.join(f'  public static final class {g} {{\n' + ''.join(
        f'    public static final int {n} = {k + 1};\n' for k, n in enumerate(sorted(names))) + '  }\n'
                   for g, names in sorted(groups.items()))
    (out / PKG / 'R.java').write_text('package io.github.dezer04.b4s;\npublic final class R {\n' + body + '}\n', encoding='utf-8')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--java-home', default=os.environ.get('JAVA_HOME') or
                    ('E:/Installers/andr/jbr' if Path('E:/Installers/andr/jbr').is_dir() else None))
    jars = [Path(s) / 'platforms/android-35/android.jar' for s in (os.environ.get('ANDROID_HOME'), 'F:/android-sdk') if s]
    ap.add_argument('--android-jar', default=str(next((j for j in jars if j.is_file()), jars[-1])))
    a = ap.parse_args()
    bin_dir = Path(a.java_home) / 'bin' if a.java_home else None
    javac = str(bin_dir / 'javac') if bin_dir else 'javac'
    java = str(bin_dir / 'java') if bin_dir else 'java'
    ok = True
    for lite in (False, True):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            stubs(tmp / 'stub', lite)
            files = [str(p) for p in SRC.rglob('*.java')] + [str(p) for p in (tmp / 'stub').rglob('*.java')] + [str(TEST)]
            (tmp / 'files.txt').write_text('\n'.join(f'"{f}"' for f in files).replace('\\', '/'), encoding='utf-8')
            r = subprocess.run([javac, '-J-Xmx768m', '-encoding', 'UTF-8', '-nowarn', '-classpath', a.android_jar,
                                '-d', str(tmp / 'classes'), '@' + str(tmp / 'files.txt')], capture_output=True, text=True)
            if r.returncode:
                print(r.stdout + r.stderr)
                print(f'{"lite" if lite else "normal"}: javac FAILED')
                ok = False
                continue
            r = subprocess.run([java, '-Xmx256m', '-cp', os.pathsep.join([str(tmp / 'classes'), a.android_jar]),
                                'io.github.dezer04.b4s.ResPresetTest'], capture_output=True, text=True)
            print(r.stdout + r.stderr, end='')
            ok &= r.returncode == 0
    print('OK' if ok else 'FAILED')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
