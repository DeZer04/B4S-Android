#!/usr/bin/env python3
"""B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): how many display refreshes each frame the panel showed
lasted, from `dumpsys SurfaceFlinger --latency <layer>` samples (tools/phone/battle_bench.sh SFLAT=1 takes one
every 3 s; each holds the layer's last ~127 frames). Independent of the game's own "Pacing:" line: this is what
SurfaceFlinger put on the panel.

A sample is a "=== <layer>" line, the refresh period in ns, then one line per frame: desired present time,
actual present time, frame ready time (ns; 0 for an empty slot, INT64_MAX while pending).

    python -I tools/phone/sf_latency.py build/phone-logs/<label>/sflat.txt
"""
import sys

PENDING = (1 << 63) - 1


def main(path):
    shown = {}  # actual present time -> the refresh period of its sample
    period = 0
    expect_period = False
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.strip()
        if line.startswith('==='):
            expect_period = True
            continue
        parts = line.split()
        if expect_period and len(parts) == 1 and parts[0].isdigit():
            period = int(parts[0])
            expect_period = False
            continue
        if len(parts) == 3 and all(p.isdigit() for p in parts) and period:
            actual = int(parts[1])
            if 0 < actual < PENDING:
                shown[actual] = period
    times = sorted(shown)
    if len(times) < 2:
        print('display (SurfaceFlinger --latency): no frames (the dump printed none: this phone may not offer it)')
        return
    buckets = [0] * 7
    gaps = 0
    for a, b in zip(times, times[1:]):
        p = shown[b]
        if b - a > 1_000_000_000:
            gaps += 1
            continue
        buckets[min(6, (b - a + p // 2) // p)] += 1
    counted = sum(buckets)
    hz = 1e9 / shown[times[-1]]
    text = '/'.join(str(x) for x in [buckets[0] + buckets[1]] + buckets[2:])
    print(f'display (SurfaceFlinger --latency): {len(times)} frames over {(times[-1] - times[0]) / 1e9:.1f} s, '
          f'panel {hz:.2f} Hz; refresh periods per frame (<=1/2/3/4/5/6+): {text}'
          + (f'; {gaps} gaps over 1 s left out' if gaps else ''))
    if counted:
        top = max(range(7), key=lambda i: buckets[i])
        print(f'  {100.0 * buckets[top] / counted:.1f} % of the frames lasted {top} refreshes')


if __name__ == '__main__':
    main(sys.argv[1])
