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
# B4S, 2026-12-11: B4S_INPUT_JIT's default (docs/research/input-latency-2026-12-11.md): on with low latency mode
default_case() { # <expected 0/1> <what> [VAR=value ...]
  local want=$1 what=$2; shift 2
  local got
  got=$(env -u B4S_INPUT_JIT -u B4S_LOW_LATENCY -u B4S_LOW_LATENCY_OFF -u B4S_FRAMEGEN "$@" "$OUT/input_latency_test" default 2>&1 >/dev/null | sed -n 's/^jit=//p')
  if [ "$got" = "$want" ]; then echo "ok: $what (jit=$got)"; else echo "FAILED: $what (jit=$got, want $want)"; status=1; fi
}
default_case 1 "nothing set: on"
default_case 1 "the launcher's B4S_LOW_LATENCY=1: on" B4S_LOW_LATENCY=1
default_case 1 "low latency mode without its swapchain part (old Malis): on" B4S_LOW_LATENCY=1 B4S_LOW_LATENCY_OFF=swapchain
default_case 0 "low latency mode off: off" B4S_LOW_LATENCY=0
default_case 0 "B4S_LOW_LATENCY_OFF=jit: off" B4S_LOW_LATENCY=1 B4S_LOW_LATENCY_OFF=hold,jit
default_case 0 "B4S_INPUT_JIT=0: off" B4S_LOW_LATENCY=1 B4S_INPUT_JIT=0
default_case 1 "B4S_INPUT_JIT=1 with low latency mode off: on" B4S_LOW_LATENCY=0 B4S_INPUT_JIT=1
default_case 0 "frame generation: off" B4S_LOW_LATENCY=1 B4S_FRAMEGEN=1
default_case 0 "frame generation with B4S_INPUT_JIT=1: off" B4S_INPUT_JIT=1 B4S_FRAMEGEN=1
OUT=$OUT bash "$SRC/tools/bench/input_jit_sim.sh" | tail -1 || status=1
exit $status
