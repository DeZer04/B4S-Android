#!/usr/bin/env bash
# B4S-Android: builds tools/bench/fps_rata_sim.c on a Linux PC (or WSL) and runs it on traces from fps_rata_trace.py:
# B4S_FPS_AUTO's controller ("Otomatis", runtime/b4s/perf_android.c) against real tester logs, beside fixed locks
# (docs/research/fps-rata-2026-12-10.md §4). Takes a few seconds.
#
#   python -I tools/bench/fps_rata_trace.py <game.log> --model U > x.trace
#   bash tools/bench/fps_rata_sim.sh x.trace [more traces]      (SIM_CEILING=60 for "Otomatis (maks 60)")
#   bash tools/bench/fps_rata_sim.sh refused                    (a 120 Hz request the system does not grant; checks)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
# perf_android.c reads the API level through Android's system properties: none on a PC.
mkdir -p "$OUT/stub/sys"
printf '%s\n' '#pragma once' '#define PROP_VALUE_MAX 92' \
  'static inline int __system_property_get(const char *name, char *value) { (void)name; value[0] = 0; return 0; }' \
  > "$OUT/stub/sys/system_properties.h"
"$CC" -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -pthread -I"$OUT/stub" -I"$SRC/runtime/pcport" \
  -I"$SRC/runtime/b4s" -DPERF_C="\"$SRC/runtime/b4s/perf_android.c\"" "$SRC/tools/bench/fps_rata_sim.c" \
  "$SRC/runtime/b4s/cpu_cores.c" -o "$OUT/fps_rata_sim" -ldl -lm
if [ "${1:-}" = refused ]; then
  # B4S, 2026-12-11 (docs/research/fps-rata-2026-12-10.md §14): a skin that keeps 60 Hz where Otomatis asks for 120 (POCO X3
  # NFC, MIUI, modes 30/50/60/90/120). A synthetic trace: loading, a heavy battle (45 ms frames: 20 fps), loading, a light
  # battle (25 ms: holds 30), loading, light battle. Panel at 60 Hz: 120 Hz refused at the first battle second, 24 never
  # set, 20 -> 30 at a loading screen and kept. Panel following the surface: 20 -> 24 -> 30 as before. Exit 1 on a miss.
  T="$OUT/refused.trace"
  {
    echo "M 30,50,60,90,120"
    echo "G 0 0.85 0.70 0"
    echo "C 30"
    ws25=$(printf '25 %.0s' $(seq 1 40)); ws45=$(printf '45 %.0s' $(seq 1 40))
    s=0
    load() { for ((k = 0; k < $1; ++k)); do echo "S 30 60.00 30 1 60 - -1.0 2304 nan 0"; done; }
    fight() { for ((k = 0; k < $1; ++k)); do echo "S 30 60.00 30 1 800 - 20.0 2304 nan 0 $2"; done; }
    load 20; fight 60 "$ws45"; load 20; fight 300 "$ws25"; load 20; fight 180 "$ws25"; load 20; fight 200 "$ws25"
  } > "$T"
  fail=0
  out60=$("$OUT/fps_rata_sim" "$T" auto 60)
  outf=$("$OUT/fps_rata_sim" "$T" auto follow)
  echo "-- the panel stays at 60 Hz"; echo "$out60"
  echo "-- the panel follows the surface"; echo "$outf"
  check() { if eval "$2"; then echo "ok: $1"; else echo "FAILED: $1"; fail=1; fi; }
  check "60 Hz: 120 Hz refused, 24 left out" 'grep -q "24 fps left out for this session" <<<"$out60"'
  check "60 Hz: never a cap of 24" '! grep -q -- "-> 24 fps" <<<"$out60"'
  check "60 Hz: 20 -> 30 at a loading screen" 'grep -q "a try of 30 fps (over 24 fps: 120 Hz not granted)" <<<"$out60"'
  check "60 Hz: 30 kept" 'grep -q "30 fps held for 60 battle s .*: kept" <<<"$out60"'
  check "follow: nothing refused" '! grep -q "left out for this session" <<<"$outf"'
  check "follow: 20 -> 24, then 24 -> 30" 'grep -q "frame cap 20 -> 24 fps" <<<"$outf" && grep -q "frame cap 24 -> 30 fps" <<<"$outf"'
  exit $fail
fi
if [ "${1:-}" = ladders ]; then # the ladders for the panels testers have (FpsLock.autoLadder must print the same)
  for modes in 60 60,90 60,120 60,90,120 30,60,90,120 30,50,60,90,120 24,30,40,60,90,120 30,60,90,120,144 144       45,60,90 45,48,50,60,90,120 50,100 90; do
    for ceiling in 30 60; do "$OUT/fps_rata_sim" ladder $modes $ceiling; done
  done
  exit 0
fi
for trace in "$@"; do
  echo "== $trace"
  head -1 "$trace"
  echo "-- fixed 30 at 60 Hz (today's default)"
  "$OUT/fps_rata_sim" "$trace" fixed 30 60 | tail -1
  echo "-- fixed 30 at 120 Hz (item 2)"
  "$OUT/fps_rata_sim" "$trace" fixed 30 120 | tail -1
  echo "-- fixed 24 at 120 Hz"
  "$OUT/fps_rata_sim" "$trace" fixed 24 120 | tail -1
  echo "-- fixed 20 at 60 Hz"
  "$OUT/fps_rata_sim" "$trace" fixed 20 60 | tail -1
  echo "-- Otomatis (maks ${SIM_CEILING:-30}), the panel follows the surface"
  "$OUT/fps_rata_sim" "$trace" auto follow
  echo "-- Otomatis (maks ${SIM_CEILING:-30}), the panel stays at 60 Hz (a skin that ignores the request)"
  "$OUT/fps_rata_sim" "$trace" auto 60
done
