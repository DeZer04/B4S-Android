#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/fg_readout_test.c on a Linux PC (or WSL): frame generation's "30/60 FPS" and
# "FG x2" in the corner FPS counter and the performance bar (runtime/b4s/b4s_fg_readout.h, b4s/perf_android.c
# hud_tick) against a model of the framegen hook's counting. Takes ~2 s; exit status 1 if a reading or a text is
# wrong.
#
#   bash tools/bench/fg_readout_test.sh            (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
# perf_android.c reads the API level through Android's system properties: none on a PC.
mkdir -p "$OUT/stub/sys"
printf '%s\n' '#pragma once' '#define PROP_VALUE_MAX 92' \
  'static inline int __system_property_get(const char *name, char *value) { (void)name; value[0] = 0; return 0; }' \
  > "$OUT/stub/sys/system_properties.h"
"$CC" -O1 -Wall -Wextra -Wno-unused-parameter -pthread -I"$OUT/stub" -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" \
  -DPERF_C="\"$SRC/runtime/b4s/perf_android.c\"" "$SRC/tools/bench/fg_readout_test.c" "$SRC/runtime/b4s/cpu_cores.c" \
  -o "$OUT/fg_readout_test" -ldl -lm
"$OUT/fg_readout_test"
