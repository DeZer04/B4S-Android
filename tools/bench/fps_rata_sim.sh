#!/usr/bin/env bash
# B4S-Android: builds tools/bench/fps_rata_sim.c on a Linux PC (or WSL) and runs it on traces from fps_rata_trace.py:
# B4S_FPS_AUTO's controller ("Otomatis", runtime/b4s/perf_android.c) against real tester logs, beside fixed locks
# (docs/research/fps-rata-2026-12-10.md §4). Takes a few seconds.
#
#   python -I tools/bench/fps_rata_trace.py <game.log> --model U > x.trace
#   bash tools/bench/fps_rata_sim.sh x.trace [more traces]      (SIM_CEILING=60 for "Otomatis (maks 60)")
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
