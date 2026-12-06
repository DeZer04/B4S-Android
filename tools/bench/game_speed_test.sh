#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/game_speed_test.c on a Linux PC (or WSL): the perf log's game
# speed (runtime/b4s/perf_android.c) against a model of the game's frame timer, in four scenarios
# (docs/research/slow-motion.md). Takes ~20 s; exit status 1 if a reading is wrong.
#
#   bash tools/bench/game_speed_test.sh            (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
"$CC" -O1 -Wall -Wextra -Wno-unused-parameter -pthread -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" \
  -DPERF_C="\"$SRC/runtime/b4s/perf_android.c\"" "$SRC/tools/bench/game_speed_test.c" "$SRC/runtime/b4s/cpu_cores.c" \
  -o "$OUT/game_speed_test" -ldl -lm
export B4S_SPEED_SAMPLED=1 B4S_ADPF=0
status=0
for scenario in fast30 slow30 cap60 tooslow; do
  "$OUT/game_speed_test" "$scenario" || status=1
done
exit $status
