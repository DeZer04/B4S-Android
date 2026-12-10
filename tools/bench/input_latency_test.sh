#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/input_latency_test.c on a Linux PC (or WSL): the "Input latency:" line's
# bookkeeping and B4S_INPUT_JIT's wait (runtime/b4s/input_latency.c), then the JIT model (input_jit_sim.sh) and the pad
# latch test (pad_latch_test.sh, runtime_pad.c with the read hooks). Exit status 1 if a check fails.
#
#   bash tools/bench/input_latency_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
"$CC" -std=gnu11 -O1 -Wall -Wextra -pthread -I"$SRC/runtime/b4s" "$SRC/tools/bench/input_latency_test.c" \
  "$SRC/runtime/b4s/input_latency.c" -lm -o "$OUT/input_latency_test"
status=0
"$OUT/input_latency_test" || status=1
OUT=$OUT bash "$SRC/tools/bench/input_jit_sim.sh" | tail -1 || status=1
exit $status
