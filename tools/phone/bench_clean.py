"""One battle run's numbers with the phone's background separated out (docs/research/opt-plan-final-2026-12-08.md,
step 1; the method of opt-plan-A-stutter.md Q1). On the Poco X6, 95 % of the seconds under 18 fps fell in intervals
where the kernel reclaimed memory or Android killed or started other apps; "clean" leaves those intervals out, so an
A/B of a switch is not drowned in what the phone did meanwhile.

From the run folder battle_bench.sh writes:
  - sysstat-summary.txt (SYSSTAT=1): the 2-3 s intervals with fps, kswapd scan, refault, kills and starts.
    Clean = scan_k <= 5,000 and refault <= 5,000 pages/s and no lmkd kill or process start.
  - game.log from the measurement's first line (--from-line, battle_bench.sh's $first): "Stall:" lines (frames over
    40 ms, BB_FRAME_STATS=1) as hitches >= 50 / >= 100 ms per battle minute, "Frame pacing:" (frames over 1.5x the
    median), "Frame stats:" (shader/pipeline compiles).

B4S, 2026-12-10 (optimize-plan-2026-12-09.md Q1): the stutter kinds apart, with the plan's definitions (§2.1):
  - Battle second: a perf line ("big cores: ... N fps ... at 60 fps", one a second) whose last "GPU stats" line
    (B4S_GPU_STATS=1) has >= 600 draws a frame, in the game's 60 fps mode (the 29.97 fps preparation screens are not
    battle; a log without the game clock counts on the draws alone), the first 5 s of every stretch left out. Until
    this date a battle second was a GPU stats line with >= 500 draws.
  - A frame >= 50 ms is isolated when the perf second logged before its "Stall:" line held the cap (fps >= cap - 1.5),
    consecutive when fps was already under it. The cap: the "VideoOut: ... frame limit N FPS" line, else the device
    line, then every "frame cap A -> B fps" (thermal governor, in-game menu, B4S_FPS_AUTO).
  - Its cause, from the lines under "Stall:": compile (translations + pipelines + waits for background jobs >= 10 ms),
    upload (image uploads >= 4 MB, or image create + refresh + staging >= 8 ms), CPU (the GPU thread on the CPU for
    >= 70 % of the frame), wait (the rest: the GPU thread waited for the game, the GPU or the present).
  - Even windows: "Frame pacing:" 5 s windows in battle with a stddev under 2 ms.
  - Compile hitches (>= 50 ms, compile cause) per battle minute and in the first 60 battle seconds.
Also takes a game.log on its own, or a tester's zip (its game.log, or --member game-prev.log): no clean split then.

    python -I tools/phone/bench_clean.py build/phone-logs/<label> [--from-line N]
    python -I tools/phone/bench_clean.py "F:/log sumeragi/tester/<GPU - HP>/<log>.zip" [--member game-prev.log]
"""
import argparse
import re
import statistics as st
import zipfile
from pathlib import Path

ROW = re.compile(r'\s+(\d+)\s+([\d.]+)\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+([\d.]+) \|(.*?)\|\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+) '
                 r'\|.*\|\s+(\d+)\s+(\d+)\s*$')
F = r'([0-9.]+)'
PERF = re.compile(r'big cores: limit -?\d+ MHz, now -?\d+ MHz; ' + F + r' fps(?:.*?of ' + F + r' frames at (\d+) fps)?')
GPU_STATS = re.compile(r'^GPU stats: [\d.]+ frames/s, (\d+) draws')
STALL = re.compile(r'^Stall: ' + F + r' ms frame; GPU thread on CPU ' + F + r' ms; \d+ images registered, ' + F +
                   ' MB image uploads')
STALL_COMPILE = re.compile(r'^\s+compiles on the GPU thread: translations ' + F + r' ms, pipelines ' + F +
                           r' ms, waits for background jobs ' + F + ' ms')
STALL_MS = re.compile(r'^\s+ms in: resident ' + F + r', protect ' + F + r', image create ' + F + r', image refresh ' + F +
                      r', staging ' + F)
PACING = re.compile(r'^Frame pacing: median ' + F + r' ms, stddev ' + F + r' ms, p99 ' + F + r' ms, (\d+) frames over 1\.5x median')
FRAME_STATS = re.compile(r'^Frame stats: .*?(\d+) shader/pipeline compiles, ' + F + ' ms')
CAP_CHANGE = re.compile(r'frame cap (\d+) -> (\d+) fps')
CAUSES = ('compile', 'upload', 'CPU', 'wait')


def p10(values):
    s = sorted(values)
    return s[len(s) // 10] if s else float('nan')


def cause(s):
    """The plan's order (optimize-plan-2026-12-09.md §2.1): compile, upload, CPU, wait."""
    if s['tr'] + s['pl'] + s['wt'] >= 10:
        return 'compile'
    if s['img_mb'] >= 4 or s['create'] + s['refresh'] + s['staging'] >= 8:
        return 'upload'
    if s['gpu_cpu'] >= 0.7 * s['ms']:
        return 'CPU'
    return 'wait'


def start_cap(text, run):
    """The cap the run started with: env.txt's B4S_FRAME_CAP (a bench run), the renderer's own line, the device line."""
    env = run / 'env.txt' if run.is_dir() else None
    if env and env.is_file():
        m = re.search(r'^B4S_FRAME_CAP=(\d+)', env.read_text(errors='replace'), re.M)
        if m:
            return int(m[1])
    m = re.search(r'^VideoOut: vblank \d+ Hz, frame limit (\d+) FPS', text, re.M)
    if m and int(m[1]):
        return int(m[1])
    m = re.search(r'frame rate: (\d+) fps (?:cap|lock)', text)
    return int(m[1]) if m else 30


def per_min(n, minutes):
    return n / minutes if minutes else 0.0


def battle_report(lines, cap):
    """The game.log part: battle seconds, hitches by kind and cause, pacing and compiles (lines from the measurement)."""
    perf = []      # per perf line: (fps, game clock mode or None, draws a frame, cap in force)
    stalls = []    # per "Stall:" line: its numbers and the number of perf lines before it
    pacing = []    # per "Frame pacing:" line: (stddev, p99, frames over 1.5x median, perf lines before it)
    windows = []   # per "Frame stats:" line: (compiles, ms, perf lines before it)
    draws = 0
    cur = None
    for line in lines:
        m = CAP_CHANGE.search(line)
        if m:
            cap = int(m[2])
        if 'big cores: limit' in line:
            m = PERF.search(line)
            if m:
                perf.append((float(m[1]), int(m[3]) if m[3] else None, draws, cap))
            continue
        m = GPU_STATS.match(line)
        if m:
            draws = int(m[1])
            continue
        m = STALL.match(line)
        if m:
            cur = {'ms': float(m[1]), 'gpu_cpu': float(m[2]), 'img_mb': float(m[3]), 'tr': 0.0, 'pl': 0.0, 'wt': 0.0,
                   'create': 0.0, 'refresh': 0.0, 'staging': 0.0, 'sec': len(perf)}
            stalls.append(cur)
            continue
        if cur is not None and line.startswith('       '):
            m = STALL_COMPILE.match(line)
            if m:
                cur.update(tr=float(m[1]), pl=float(m[2]), wt=float(m[3]))
            m = STALL_MS.match(line)
            if m:
                cur.update(create=float(m[3]), refresh=float(m[4]), staging=float(m[5]))
            continue
        cur = None
        m = PACING.match(line)
        if m:
            pacing.append((float(m[2]), float(m[3]), int(m[4]), len(perf)))
            continue
        m = FRAME_STATS.match(line)
        if m:
            windows.append((int(m[1]), float(m[2]), len(perf)))

    # Battle seconds (1-based perf line numbers, as a stall's "sec"), the first 5 of every stretch left out.
    battle, run = [], 0
    for i, (fps, clock, d, _) in enumerate(perf, 1):
        if d >= 600 and clock in (60, None) and fps > 0:
            run += 1
            if run > 5:
                battle.append(i)
        else:
            run = 0
    if not battle:
        return ('no battle seconds in the measurement (perf lines with >= 600 draws a frame on the last GPU stats '
                'line; B4S_GPU_STATS=1 or Statistik performa)'), []
    in_battle = set(battle)
    minutes = len(battle) / 60
    fps = [perf[i - 1][0] for i in battle]
    caps = sorted({perf[i - 1][3] for i in battle})
    under = sum(1 for i in battle if perf[i - 1][3] and perf[i - 1][0] < perf[i - 1][3] - 1.5)
    out = [f'battle {len(battle)} s (cap {"/".join(map(str, caps))}): fps median {st.median(fps):.1f}, p10 {p10(fps):.1f}; '
           f'{100 * under / len(battle):.0f} % of seconds under the cap (fps < cap - 1.5)']

    S = [s for s in stalls if s['sec'] in in_battle]
    big = [s for s in S if s['ms'] >= 50]
    isolated = [s for s in big if perf[s['sec'] - 1][0] >= perf[s['sec'] - 1][3] - 1.5]
    h100 = [s for s in S if s['ms'] >= 100]
    out.append(f'frames >= 50 ms {per_min(len(big), minutes):.1f}/min = {per_min(len(isolated), minutes):.1f} isolated '
               f'(the second before held the cap) + {per_min(len(big) - len(isolated), minutes):.1f} consecutive '
               f'(fps already under it); >= 100 ms {per_min(len(h100), minutes):.1f}/min')
    for label, group in (('>= 50 ms', big), ('>= 100 ms', h100)):
        n = {c: 0 for c in CAUSES}
        for s in group:
            n[cause(s)] += 1
        out.append(f'causes of frames {label} (/min): ' + ', '.join(f'{c} {per_min(n[c], minutes):.2f}' for c in CAUSES))

    P = [p for p in pacing if p[3] in in_battle]
    if P:
        sd = [p[0] for p in P]
        out.append(f'Frame pacing ({len(P)} windows of 5 s): stddev median {st.median(sd):.1f} ms '
                   f'(p90 {sorted(sd)[min(len(sd) - 1, int(len(sd) * 0.9))]:.1f}), even windows (stddev < 2 ms) '
                   f'{100 * sum(1 for x in sd if x < 2) / len(P):.0f} %, frames over 1.5x median '
                   f'{sum(p[2] for p in P) / (len(P) * 5 / 60):.1f}/min, p99 median {st.median(p[1] for p in P):.0f} ms')
    else:
        out.append('no Frame pacing lines in battle (BB_FRAME_STATS=1)')

    compile_hitches = [s for s in big if cause(s) == 'compile']
    first = set(battle[:60])
    early = sum(1 for s in compile_hitches if s['sec'] in first)
    out.append(f'compile hitches (>= 50 ms, compile cause) {per_min(len(compile_hitches), minutes):.2f}/min, '
               f'{early} of {len(compile_hitches)} in the first {min(60, len(battle))} battle s')
    # The line battle_bench.sh printed before (its fields as they were, on these battle seconds).
    W = [w for w in windows if w[2] in in_battle]
    over = sum(p[2] for p in P) / (len(P) * 5 / 60) if P else 0.0
    headline = (f'hitches >= 100 ms {per_min(len(h100), minutes):.1f}/min, >= 50 ms {per_min(len(big), minutes):.1f}/min; '
                f'frames over 1.5x median {over:.1f}/min; {sum(w[0] for w in W)} compiles ({sum(w[1] for w in W):.0f} ms); '
                f'{len(battle)} battle s')
    return headline, out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('run', help='a run folder, a game.log or a tester zip')
    ap.add_argument('--from-line', type=int, default=1, help="game.log's first line of the measurement")
    ap.add_argument('--member', default='game.log', help="the log inside a zip (game.log or game-prev.log)")
    a = ap.parse_args()
    run = Path(a.run)
    label = run.name
    out = []

    summary = run / 'sysstat-summary.txt'
    if summary.is_file():
        every, clean, kills, starts = [], [], 0, 0
        for line in summary.read_text(errors='replace').splitlines():
            m = ROW.match(line)
            if not m:
                continue
            fps, scan, refault, k, s = float(m[2]), int(m[5]), int(m[8]), int(m[9]), int(m[10])
            every.append(fps)
            kills += k
            starts += s
            if scan <= 5000 and refault <= 5000 and k == 0 and s == 0:
                clean.append(fps)
        if every:
            out.append(f'fps all {st.mean(every):.1f} (p10 {p10(every):.1f}, min {min(every):.1f}, {len(every)} intervals)')
            if clean:
                out.append(f'clean {st.mean(clean):.1f} (p10 {p10(clean):.1f}, min {min(clean):.1f}, {len(clean)} intervals; '
                           f'{len(every) - len(clean)} left out for reclaim/kills/starts: {kills} kills, {starts} starts)')
            else:
                out.append(f'clean: none ({kills} kills, {starts} starts)')
    else:
        out.append('no sysstat-summary.txt (SYSSTAT=1): no clean split')

    if run.suffix == '.zip':
        with zipfile.ZipFile(run) as z:
            name = next((n for n in z.namelist() if n == a.member or n.endswith('/' + a.member)), None)
            text = z.read(name).decode('utf-8', 'replace') if name else None
        label += ':' + a.member
    else:
        log = run / 'game.log' if run.is_dir() else run
        text = log.read_text(errors='replace') if log.is_file() else None
    details = []
    if text is not None:
        headline, details = battle_report(text.splitlines()[max(a.from_line - 1, 0):], start_cap(text, run))
        out.append(headline)
    else:
        out.append(f'no {a.member if run.suffix == ".zip" else "game.log"}')
    print(f'{label}: ' + '; '.join(out))
    for line in details:
        print('  ' + line)


main()
