"""Runs tools/app/gatetest/FrameGateCoreTest.java against the app's FrameGateCore.java (B4S, 2026-12-11, FrameGate 2): the
on-screen controls' redraw gate (the RenderThread rule, the FrameMetrics rule only while the metrics match the controls'
frames, the limits, the game.log lines) on the PC. FrameGateCore has no Android classes: plain javac and java, no Gradle,
no android.jar.

    python -I tools/app/check_frame_gate.py [--java-home E:/Installers/andr/jbr]

Exit status 1 when the sources do not compile or a check fails.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CORE = REPO / 'app/src/main/java/io/github/dezer04/b4s/FrameGateCore.java'
TEST = REPO / 'tools/app/gatetest/FrameGateCoreTest.java'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--java-home', default=os.environ.get('JAVA_HOME') or
                    ('E:/Installers/andr/jbr' if Path('E:/Installers/andr/jbr').is_dir() else None))
    a = ap.parse_args()
    bin_dir = Path(a.java_home) / 'bin' if a.java_home else None
    javac = str(bin_dir / 'javac') if bin_dir else 'javac'
    java = str(bin_dir / 'java') if bin_dir else 'java'
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run([javac, '-encoding', 'UTF-8', '-d', tmp, str(CORE), str(TEST)], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            print('javac FAILED')
            sys.exit(1)
        r = subprocess.run([java, '-Xmx128m', '-cp', tmp, 'io.github.dezer04.b4s.FrameGateCoreTest'], capture_output=True,
                           text=True)
        print(r.stdout + r.stderr, end='')
    print('OK' if r.returncode == 0 else 'FAILED')
    sys.exit(r.returncode)


if __name__ == '__main__':
    main()
