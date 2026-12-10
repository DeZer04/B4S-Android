"""B4S-Android: a tester's or a bench run's game.log as per-second input for tools/bench/fps_rata_sim.c, the host test of
B4S_FPS_AUTO's controller ("Otomatis", runtime/b4s/perf_android.c; docs/research/fps-rata-2026-12-10.md).

Each "[perf] big cores: ... N fps ..." line is one second. Per second it writes the log's cap in force (the start's, then
every "frame cap A -> B"), the display refresh (the last "display refresh"/"Pacing: display" line, else the panel mode the
device line names, else 60), the frames, the game's mode (60 or 29.97), the draws a frame (the last "GPU stats" line, else
the "Frame stats" window's), a thermal governor step that second ('d' down, 'u' up, '-' none), the busiest frame thread's
CPU time a frame (the last "ADPF ... busy per frame" line; -1 unknown), the big cores' clock limit (MHz), the last
thermal headroom forecast (nan: none) and thermal status, and for a 60 fps second one work time per frame. A "G" line
says whether the log's thermal governor was on, its hot/cool marks and whether the GPU is an Adreno 6xx (B4S, 2026-12-10:
the simulation runs the real governor, gov_tick, on those readings).

Work times: the log only shows frames quantised by the cap and the refresh. A second that held the log's cap (fps >= cap -
0.5) gives every frame U(0.7, 1.0) x the cap's period (held: its real work is hidden under the cap). Under the cap, the
frames are a mix of k and k+1 refresh periods whose mean is the second's (k >= the cap's periods), and each frame's work
lies in its bucket ((k-1)T, kT]:
  --model U   uniform in the bucket (frames of 3 periods at 60 Hz anywhere from 33.4 to 50 ms)
  --model J   just over the lower edge, (k-1)T + U(0.3, 2.5) ms ("frames that cost just over 33.3 ms")
The real phone sits between the two; Otomatis measures it at the panel's finer refresh instead of assuming. A second
held at a cap the thermal governor set under the lock hides the work as well: --held cap (default) fills that cap,
--held lock assumes the frames would have held the lock (the Poco X3 NFC holds 30 whenever the cap is 30).

    python -I tools/bench/fps_rata_trace.py <game.log | tester.zip> [--member game.log] [--model U|J] [--cap 30]
        [--modes 60,90,120] [--seed 1] > trace.txt
"""
import argparse
import random
import re
import sys
import zipfile
from pathlib import Path

F = r'([0-9.]+)'
PERF = re.compile(r'big cores: limit (-?\d+) MHz, now -?\d+ MHz; ' + F + r' fps(?:.*?of ' + F + r' frames at ([0-9.]+) fps)?')
HEADROOM = re.compile(r'thermal headroom ([0-9.]+|nan|-?inf) \(10 s forecast.*?status (-?\d+)')
GOV = re.compile(r'governor (on|off) \(hot ([0-9.]+), cool ([0-9.]+)')
CAP = re.compile(r'frame cap (\d+) -> (\d+) fps')
GPU_STATS = re.compile(r'^GPU stats: [\d.]+ frames/s, (\d+) draws')
FRAME_STATS_DRAWS = re.compile(r'^Frame stats: .*?(\d+) draws/frame')
REFRESH = re.compile(r'(?:display refresh|^Pacing: display) ([0-9.]+) Hz')
ADPF = re.compile(r'busy per frame \([^)]*\): (.*?) ms')
DEVICE = re.compile(r'B4S: device: ([^,]+),')
PANEL = re.compile(r'panel ([0-9/]+) Hz')
MODE_HZ = re.compile(r'-> the (\d+) Hz mode')
LOCK = re.compile(r'frame rate: (\d+) fps lock')


def read(path, member):
    p = Path(path)
    if p.suffix == '.zip':
        with zipfile.ZipFile(p) as z:
            return z.read(member).decode('utf-8', 'replace')
    return p.read_text(encoding='utf-8', errors='replace')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('log')
    ap.add_argument('--member', default='game.log')
    ap.add_argument('--model', choices=('U', 'J'), default='U')
    ap.add_argument('--cap', type=int, help="the log's start cap (default: the device line's lock, else 30)")
    ap.add_argument('--modes', help='panel modes, e.g. 60,90,120 (default: the device line)')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--held', choices=('cap', 'lock'), default='cap',
                    help='a second held at a cap under the start lock (the thermal governor): its frames fill that cap '
                         '(cap, pessimistic), or would have held the lock (lock, optimistic)')
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    text = read(a.log, a.member)
    m = LOCK.search(text)
    cap = a.cap or (int(m[1]) if m else 30)
    m = PANEL.search(text)
    modes = a.modes or (m[1].replace('/', ',') if m else '60')
    m = MODE_HZ.search(text)
    hz = float(m[1]) if m else 60.0
    dev = DEVICE.search(text)
    print(f'# {a.log} ({dev[1] if dev else "?"}), start cap {cap}, panel {modes}, work model {a.model}')
    print(f'M {modes}')
    g = GOV.search(text)
    a6xx = 1 if re.search(r'^a6xx watch|\[a6xx', text, re.M) else 0
    on = (g and g[1] == 'on') or ' governor: ' in text  # a log whose start was cut keeps its governor's steps
    print(f'G {1 if on else 0} {g[2] if g else "0.85"} {g[3] if g else "0.70"} {a6xx}')
    print(f'C {cap}')
    lock0 = cap
    draws, cpu, gov, headroom, status = 0, -1.0, '-', 'nan', -1
    for line in text.splitlines():
        m = CAP.search(line)
        if m and not line.startswith('a6xx'):
            cap = int(m[2])
            if 'governor' in line:
                gov = 'd' if int(m[2]) < int(m[1]) else 'u'
            continue
        m = HEADROOM.search(line)
        if m:
            headroom, status = m[1], int(m[2])
            continue
        m = REFRESH.search(line)
        if m and 20.0 <= float(m[1]) <= 500.0:
            hz = float(m[1])
        m = GPU_STATS.match(line)
        if m:
            draws = int(m[1])
            continue
        m = FRAME_STATS_DRAWS.match(line)
        if m:
            draws = int(m[1])
            continue
        m = ADPF.search(line)
        if m:
            times = [float(x) for x in re.findall(r' ([0-9.]+)(?:,|$)', m[1] + ',')]
            cpu = max(times) if times else -1.0
            continue
        if 'big cores: limit' not in line:
            continue
        m = PERF.search(line)
        if not m:
            continue
        limit = int(m[1])
        n = int(float(m[2]) + 0.5)
        mode60 = 1 if (m[4] is None or float(m[4]) > 50.0) else 0
        d = draws if draws else (800 if n and mode60 else 500 if n else 0)
        works = []
        if n and mode60:
            T = 1000.0 / hz
            period = 1000.0 / cap if cap else T
            if n >= cap - 0.5 and a.held == 'lock' and cap < lock0:
                works = [rnd.uniform(0.7, 1.0) * 1000.0 / lock0 for _ in range(lock0)]
            elif n >= cap - 0.5:
                works = [rnd.uniform(0.7, 1.0) * period for _ in range(n)]
            else:
                least = period / T  # the cap's periods (fractional when the cap is uneven here)
                q = hz / n         # mean refresh periods a frame this second
                k = max(int(q), int(least + 0.999))
                f = max(0.0, min(1.0, q - k))
                slow = int(f * n + 0.5)
                for i in range(n):
                    kk = k + 1 if i < slow else k
                    lo = max((kk - 1) * T, 0.0)
                    if a.model == 'U':
                        w = rnd.uniform(lo + 0.05, kk * T)
                    else:
                        w = min(lo + rnd.uniform(0.3, 2.5), kk * T)
                    works.append(max(w, 1.0))
                rnd.shuffle(works)
        print(f'S {cap} {hz:.2f} {n} {mode60} {d} {gov} {cpu:.1f} {limit} {headroom} {status}' + ''.join(f' {w:.2f}' for w in works))
        gov = '-'


if __name__ == '__main__':
    sys.exit(main())
