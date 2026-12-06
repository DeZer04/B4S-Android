#!/usr/bin/env python3
"""Who had the CPUs while the battle was slow: a report on the battle bench's SYSSTAT=1 samples.

Usage: sysstat_summary.py sysstat.txt game.log [--big 4-7] [--slow 18] [--fast 25] [--rows 60]

sysstat.txt comes from tools/phone/sysstat_phone.sh (every 2 s: /proc/stat, /proc/meminfo, /proc/vmstat,
/proc/pressure and every process's /proc/<pid>/stat, plus game.log's size at that moment). Each interval
between two samples gets the battle frame rate (the last "GPU stats" line with 1000+ draws that game.log
held by then), how busy the big and the little cores were, how much of it was the game's process and
what else ran (by process; kernel threads such as kswapd0, kcompactd0 and kworker/* by name), the
kernel's reclaim counters per second and the pressure stall information. Then the same averaged over
the slow intervals (fps below --slow) and the fast ones (--fast and up). events.txt next to sysstat.txt
(logcat -b events: lmkd kills, process starts) is counted per interval when present.
docs/research/battle-stutter.md explains what to look for.
"""
import argparse
import collections
import os
import re
import sys

HZ = 100  # USER_HZ on Android


def parse_samples(path):
    samples, cur, section = [], None, None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if line.startswith("T "):
                parts = line.split()
                cur = {"t": float(parts[1]), "logsize": int(parts[2]) if len(parts) > 2 else -1,
                       "clock": parts[3] if len(parts) > 3 else "", "cpu": {}, "mem": {}, "vm": {}, "psi": {},
                       "procs": {}}
                samples.append(cur)
                section = "head"
            elif cur is None:
                continue
            elif line == "P":
                section = "procs"
            elif line == "E":
                section = None
            elif section == "procs":
                m = re.match(r"(\d+) \((.*)\) (\S) (.*)", line)
                if not m:
                    continue
                f = m.group(4).split()
                # f[0] is field 4 (ppid): utime is field 14 -> f[10], stime f[11], processor (39) f[35]
                if len(f) < 36:
                    continue
                ticks = int(f[10]) + int(f[11])
                cur["procs"][int(m.group(1))] = (m.group(2), ticks, int(f[35]))
            elif line.startswith("cpu") and line[3:4].isdigit():
                p = line.split()
                v = [int(x) for x in p[1:9]]
                cur["cpu"][int(p[0][3:])] = (sum(v), sum(v) - v[3] - v[4])
            elif line.startswith("PSI "):
                p = line.split(None, 2)
                vals = {}
                for kind, total in re.findall(r"(some|full) [^\n]*?total=(\d+)", p[2] if len(p) > 2 else ""):
                    vals[kind] = int(total)
                cur["psi"][p[1]] = vals
            elif ":" in line and line.split(":")[0] in (
                    "MemTotal", "MemFree", "MemAvailable", "Cached", "SwapTotal", "SwapFree", "Active(anon)",
                    "Inactive(anon)", "Active(file)", "Inactive(file)", "Shmem", "Mlocked"):
                k, v = line.split(":", 1)
                cur["mem"][k] = int(v.split()[0])
            elif re.match(r"^[a-z_]+ \d+$", line):
                k, v = line.split()
                cur["vm"][k] = int(v)
    return samples


def parse_fps(log_path):
    """(byte offset of the line's end, fps) of each battle GPU stats line."""
    out = []
    if not log_path or not os.path.exists(log_path):
        return out
    with open(log_path, "rb") as f:
        pos = 0
        for raw in f:
            pos += len(raw)
            if raw.startswith(b"GPU stats:"):
                m = re.match(rb"GPU stats: ([0-9.]+) frames/s, (\d+) draws", raw)
                if m and int(m.group(2)) >= 1000:
                    out.append((pos, float(m.group(1))))
    return out


def group_name(name):
    for prefix in ("kworker", "ksoftirqd", "migration", "cpuhp", "irq/", "rcuop", "rcuog", "kthreadd"):
        if name.startswith(prefix):
            return prefix.rstrip("/") + "*"
    return name


def parse_events(path):
    """[(hh:mm:ss, kind, name)] from logcat -b events lines."""
    out = []
    if not os.path.exists(path):
        return out
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = re.match(r"\d\d-\d\d (\d\d:\d\d:\d\d)\.\d+\s+.*?\b(killinfo|am_kill|am_proc_start|am_proc_died|am_low_memory)\b"
                         r"\s*:?\s*\[?(.*)", line)
            if not m:
                continue
            fields = m.group(3).split(",")
            name = ""
            for x in fields:
                x = x.strip().strip("[]")
                if "." in x and not x.replace(".", "").isdigit():
                    name = x
                    break
            out.append((m.group(1), m.group(2), name))
    return out


def secs(clock):
    try:
        h, m, s = (int(x) for x in clock.split(":"))
        return h * 3600 + m * 60 + s
    except ValueError:
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("sysstat")
    ap.add_argument("game_log", nargs="?")
    ap.add_argument("--big", default="", help="big cores, e.g. 4-7 (default: the upper half)")
    ap.add_argument("--slow", type=float, default=18.0)
    ap.add_argument("--fast", type=float, default=25.0)
    ap.add_argument("--rows", type=int, default=90, help="timeline rows at most")
    a = ap.parse_args()
    samples = [s for s in parse_samples(a.sysstat) if s["cpu"] and s["procs"]]
    if len(samples) < 2:
        print("sysstat: fewer than two samples")
        return
    cpus = sorted(samples[0]["cpu"])
    if a.big:
        lo, _, hi = a.big.partition("-")
        big = set(range(int(lo), int(hi or lo) + 1))
    else:
        big = set(cpus[len(cpus) // 2:])
    fps_lines = parse_fps(a.game_log)
    events = parse_events(os.path.join(os.path.dirname(os.path.abspath(a.sysstat)), "events.txt"))
    game = None
    for pid, (name, _, _) in samples[-1]["procs"].items():
        if name.endswith("b4s:game") or name.endswith(":game"):
            game = pid
    rows = []
    for s0, s1 in zip(samples, samples[1:]):
        dt = s1["t"] - s0["t"]
        if dt <= 0:
            continue
        busy = {"big": 0.0, "little": 0.0}
        for c in cpus:
            if c in s0["cpu"] and c in s1["cpu"]:
                tot = s1["cpu"][c][0] - s0["cpu"][c][0]
                b = s1["cpu"][c][1] - s0["cpu"][c][1]
                if tot > 0:
                    busy["big" if c in big else "little"] += b / tot
        per = collections.Counter()
        game_cores = 0.0
        on_big = collections.Counter()
        for pid, (name, ticks, cpu) in s1["procs"].items():
            if pid not in s0["procs"] or s0["procs"][pid][0] != name:
                continue
            d = (ticks - s0["procs"][pid][1]) / HZ / dt
            if d <= 0:
                continue
            if pid == game:
                game_cores += d
            else:
                per[group_name(name)] += d
                if cpu in big:
                    on_big[group_name(name)] += d
        fps = None
        for pos, f in fps_lines:
            if 0 <= s1["logsize"] and pos <= s1["logsize"]:
                fps = f
        vm = {}
        for k in set(s1["vm"]) & set(s0["vm"]):
            vm[k] = (s1["vm"][k] - s0["vm"][k]) / dt
        psi = {}
        for r in ("memory", "cpu", "io"):
            v0, v1 = s0["psi"].get(r, {}), s1["psi"].get(r, {})
            for kind in ("some", "full"):
                if kind in v0 and kind in v1:
                    psi[r + " " + kind] = (v1[kind] - v0[kind]) / 1e4 / dt
        ev = collections.Counter()
        t0, t1 = secs(s0["clock"]), secs(s1["clock"])
        if t0 is not None and t1 is not None:
            for clock, kind, name in events:
                t = secs(clock)
                if t is not None and t0 < t <= t1:
                    ev[kind] += 1
        mem = s1["mem"]
        rows.append({"t": s1["t"] - samples[0]["t"], "fps": fps, "big": busy["big"], "little": busy["little"],
                     "game": game_cores, "per": per, "on_big": on_big, "vm": vm, "psi": psi, "ev": ev,
                     "free": mem.get("MemFree", -1) / 1024, "avail": mem.get("MemAvailable", -1) / 1024,
                     "swap": (mem.get("SwapTotal", 0) - mem.get("SwapFree", 0)) / 1024})

    def vmr(r, *keys):
        return sum(r["vm"].get(k, 0) for k in keys)

    print(f"{len(rows)} intervals, big cores {sorted(big)}, game pid {game}; fps from {len(fps_lines)} battle GPU stats lines")
    print("    t   fps  big  ltl  game other kswapd | top other (cores)                      | scan_k  scan_d  swpout refault | "
          "PSI mem/cpu % | free avail swap MB | kills starts")
    step = max(1, len(rows) // a.rows)
    for r in rows[::step]:
        top = ", ".join(f"{n} {c:.2f}" for n, c in r["per"].most_common(3))
        other = r["big"] + r["little"] - r["game"]
        print(f"{r['t']:5.0f} {r['fps'] if r['fps'] is not None else float('nan'):5.1f} {r['big']:4.2f} {r['little']:4.2f} "
              f"{r['game']:5.2f} {other:5.2f} {r['per'].get('kswapd0', 0):6.2f} | {top[:46]:46s} | "
              f"{vmr(r, 'pgscan_kswapd'):6.0f} {vmr(r, 'pgscan_direct'):6.0f} {vmr(r, 'pswpout'):6.0f} "
              f"{vmr(r, 'workingset_refault_anon', 'workingset_refault_file', 'workingset_refault'):6.0f} | "
              f"{r['psi'].get('memory some', float('nan')):5.1f}/{r['psi'].get('cpu some', float('nan')):5.1f} | "
              f"{r['free']:5.0f} {r['avail']:5.0f} {r['swap']:5.0f} | "
              f"{r['ev'].get('killinfo', 0) + r['ev'].get('am_kill', 0):3d} {r['ev'].get('am_proc_start', 0):3d}")

    def phase(name, sel):
        if not sel:
            print(f"\n{name}: no intervals")
            return
        n = len(sel)
        avg = lambda f: sum(f(r) for r in sel) / n  # noqa: E731
        per, on_big = collections.Counter(), collections.Counter()
        for r in sel:
            per.update(r["per"])
            on_big.update(r["on_big"])
        print(f"\n{name}: {n} intervals, fps {avg(lambda r: r['fps'] or 0):.1f}; cores busy big {avg(lambda r: r['big']):.2f}, "
              f"little {avg(lambda r: r['little']):.2f}; game {avg(lambda r: r['game']):.2f}, other "
              f"{avg(lambda r: r['big'] + r['little'] - r['game']):.2f}")
        print("  other work by process (cores on average, of it last seen on a big core): " +
              ", ".join(f"{k} {v / n:.2f} ({on_big[k] / n:.2f})" for k, v in per.most_common(12)))
        print(f"  reclaim pages/s: kswapd scanned {avg(lambda r: vmr(r, 'pgscan_kswapd')):.0f}, stole "
              f"{avg(lambda r: vmr(r, 'pgsteal_kswapd')):.0f}; allocating threads scanned {avg(lambda r: vmr(r, 'pgscan_direct')):.0f}, "
              f"stole {avg(lambda r: vmr(r, 'pgsteal_direct')):.0f}; swap out {avg(lambda r: vmr(r, 'pswpout')):.0f}, in "
              f"{avg(lambda r: vmr(r, 'pswpin')):.0f}; refaults {avg(lambda r: vmr(r, 'workingset_refault_anon', 'workingset_refault_file', 'workingset_refault')):.0f}; "
              f"allocation stalls {avg(lambda r: vmr(r, 'allocstall_normal', 'allocstall_movable')):.1f}/s; major faults "
              f"{avg(lambda r: vmr(r, 'pgmajfault')):.0f}/s")
        print("  pressure stalls (% of the time): " + ", ".join(
            f"{k} {avg(lambda r, k=k: r['psi'].get(k, 0)):.1f}" for k in ("memory some", "memory full", "cpu some", "io some", "io full")))
        print(f"  memory MB: free {avg(lambda r: r['free']):.0f}, available {avg(lambda r: r['avail']):.0f}, swap used "
              f"{avg(lambda r: r['swap']):.0f}; lmkd kills {sum(r['ev'].get('killinfo', 0) + r['ev'].get('am_kill', 0) for r in sel)}, "
              f"process starts {sum(r['ev'].get('am_proc_start', 0) for r in sel)}")

    with_fps = [r for r in rows if r["fps"] is not None]
    phase(f"slow (fps < {a.slow:g})", [r for r in with_fps if r["fps"] < a.slow])
    phase(f"fast (fps >= {a.fast:g})", [r for r in with_fps if r["fps"] >= a.fast])


if __name__ == "__main__":
    sys.exit(main())
