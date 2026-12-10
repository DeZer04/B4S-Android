#!/usr/bin/env python3
# B4S-Android (MIT): the A/B table of libmain builds (base / ThinLTO / ThinLTO+PGO; docs/research/pgo-thinlto-2026-12-10.md
# §7) from battle_bench.sh run folders. B4S, 2026-12-10, agent PGO.
#   python -I tools/pgo/ab_summary.py base="build/phone-logs/pgoab-base-*" lto="build/phone-logs/pgoab-lto-*" ...
# Each ARM=GLOB names one build's runs (the first arm is the reference). From each run's game.log, battle lines only
# (>= 600 draws a frame; the first 3 of them left out as the battle settles):
#   - "Frame stats: ... GPU thread X us/draw" (BB_FRAME_STATS=1): the GPU command thread's wall time per draw;
#   - "CPU per frame ...": the GPU command thread's and all renderer threads' CPU time per draw (us/draw);
#   - "GPU stats: X frames/s, N draws": fps median and 10th percentile;
#   - the perf line's big-core limit (MHz): us/draw x MHz = cycles/draw, which compares runs at different clock caps
#     (a warm Poco X6 caps cpu4-7 at 1.3-1.9 GHz instead of 2.4).
# Per arm: the mean of the runs' medians, and the change against the first arm. Pass (the plan's M2-4): GPU thread
# us/draw (and cycles/draw) -5 % or better, fps median not lower.
import glob
import re
import statistics as st
import sys

FRAME = re.compile(r'^Frame stats: .*?GPU thread ([0-9.]+) us/draw, ([0-9.]+) draws/frame')
CPU = re.compile(r'^CPU per frame \(B4S_CPU_STATS, [0-9.]+ s, [0-9.]+ fps, ([0-9.]+) draws/frame.*?GPU command thread \d+x '
                 r'[0-9.]+ \+ [0-9.]+ \(([0-9.]+) us/draw\).*renderer threads ([0-9.]+) us/draw')
GPU = re.compile(r'^GPU stats: ([0-9.]+) frames/s, ([0-9.]+) draws')
PERF = re.compile(r'big cores: limit (-?\d+) MHz')
BATTLE = 600
SETTLE = 3


def p10(v):
    v = sorted(v)
    return v[int(0.1 * (len(v) - 1))] if v else float('nan')


def med(v):
    return st.median(v) if v else float('nan')


def run(folder):
    frame, cmd, rend, fps, cap = [], [], [], [], []
    for line in open(f'{folder}/game.log', encoding='utf-8', errors='replace'):
        if m := FRAME.match(line):
            if float(m[2]) >= BATTLE:
                frame.append(float(m[1]))
        elif m := CPU.match(line):
            if float(m[1]) >= BATTLE:
                cmd.append(float(m[2]))
                rend.append(float(m[3]))
        elif m := GPU.match(line):
            if float(m[2]) >= BATTLE:
                fps.append(float(m[1]))
        elif m := PERF.search(line):
            if int(m[1]) > 0:
                cap.append(int(m[1]))
    frame, cmd, rend, fps = frame[SETTLE:], cmd[SETTLE:], rend[SETTLE:], fps[SETTLE:]
    mhz = med(cap[-len(fps):] if fps else cap)
    return {'us/draw': med(frame), 'cycles/draw': med(frame) * mhz, 'cmd us/draw': med(cmd),
            'renderer us/draw': med(rend), 'fps med': med(fps), 'fps p10': p10(fps), 'cap MHz': mhz, 'n': len(fps)}


def main():
    arms = []
    for spec in sys.argv[1:]:
        name, _, pattern = spec.partition('=')
        folders = sorted(glob.glob(pattern))
        if not folders:
            sys.exit(f'{name}: no run folder matches {pattern}')
        arms.append((name, [(f, run(f)) for f in folders]))
    if not arms:
        sys.exit(__doc__ or 'usage: ab_summary.py ARM=GLOB ...')
    keys = ['us/draw', 'cycles/draw', 'cmd us/draw', 'renderer us/draw', 'fps med', 'fps p10', 'cap MHz']
    print(f"{'run':44s} " + ' '.join(f'{k:>16s}' for k in keys) + '      n')
    means = {}
    for name, runs in arms:
        for f, r in runs:
            print(f"{f[-44:]:44s} " + ' '.join(f'{r[k]:16.2f}' for k in keys) + f" {r['n']:6d}")
        means[name] = {k: st.mean(r[k] for _, r in runs) for k in keys}
        print(f"{'= ' + name + f' ({len(runs)} runs)':44s} " + ' '.join(f'{means[name][k]:16.2f}' for k in keys))
    ref = arms[0][0]
    for name, _ in arms[1:]:
        d = {k: 100 * (means[name][k] / means[ref][k] - 1) for k in keys}
        ok = d['us/draw'] <= -5 and d['fps med'] >= 0
        print(f'{name} vs {ref}: ' + ', '.join(f'{k} {d[k]:+.1f} %' for k in keys)
              + f" -> {'PASS' if ok else 'not passed'} (us/draw <= -5 %, fps median not lower)")


if __name__ == '__main__':
    main()
