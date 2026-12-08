"""One battle run's numbers with the phone's background separated out (docs/research/opt-plan-final-2026-12-08.md,
step 1; the method of opt-plan-A-stutter.md Q1). On the Poco X6, 95 % of the seconds under 18 fps fell in intervals
where the kernel reclaimed memory or Android killed or started other apps; "clean" leaves those intervals out, so an
A/B of a switch is not drowned in what the phone did meanwhile.

From the run folder battle_bench.sh writes:
  - sysstat-summary.txt (SYSSTAT=1): the 2-3 s intervals with fps, kswapd scan, refault, kills and starts.
    Clean = scan_k <= 5,000 and refault <= 5,000 pages/s and no lmkd kill or process start.
  - game.log from the measurement's first line (--from-line, battle_bench.sh's $first): "Stall:" lines (frames over
    40 ms, BB_FRAME_STATS=1) as hitches >= 50 / >= 100 ms per battle minute, "Frame pacing:" (frames over 1.5x the
    median), "Frame stats:" (shader/pipeline compiles), GPU stats lines (battle seconds: >= 500 draws).

    python -I tools/phone/bench_clean.py build/phone-logs/<label> [--from-line N]
"""
import argparse
import re
import statistics as st
from pathlib import Path

ROW = re.compile(r'\s+(\d+)\s+([\d.]+)\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+([\d.]+) \|(.*?)\|\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+) '
                 r'\|.*\|\s+(\d+)\s+(\d+)\s*$')


def p10(values):
    s = sorted(values)
    return s[len(s) // 10] if s else float('nan')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('run')
    ap.add_argument('--from-line', type=int, default=1, help="game.log's first line of the measurement")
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

    log = run / 'game.log'
    if log.is_file():
        lines = log.read_text(errors='replace').splitlines()[max(a.from_line - 1, 0):]
        battle_s = 0
        h50 = h100 = over15 = compiles = 0
        compile_ms = 0.0
        for line in lines:
            m = re.match(r'GPU stats: [\d.]+ frames/s, (\d+) draws', line)
            if m:
                battle_s += int(m[1]) >= 500
                continue
            m = re.match(r'Stall: ([\d.]+) ms frame', line)
            if m:
                ms = float(m[1])
                h50 += ms >= 50
                h100 += ms >= 100
                continue
            m = re.match(r'Frame pacing: .*?(\d+) frames over 1\.5x median', line)
            if m:
                over15 += int(m[1])
                continue
            m = re.match(r'Frame stats: .*?(\d+) shader/pipeline compiles, ([\d.]+) ms', line)
            if m:
                compiles += int(m[1])
                compile_ms += float(m[2])
        minutes = battle_s / 60
        if minutes > 0:
            out.append(f'hitches >= 100 ms {h100 / minutes:.1f}/min, >= 50 ms {h50 / minutes:.1f}/min; frames over 1.5x median '
                       f'{over15 / minutes:.1f}/min; {compiles} compiles ({compile_ms:.0f} ms); {battle_s} battle s')
        else:
            out.append('no battle seconds in the measurement (GPU stats with >= 500 draws; B4S_GPU_STATS=1)')
    print(f'{label}: ' + '; '.join(out))


main()
