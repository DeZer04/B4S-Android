#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/pm4_fast_test.cpp on a Linux PC (the rn4qsla workspace
# layout, as srt_vm_test.sh): the GPU command thread's spin lock and region cache
# (runtime/gpu/shim/bbport_pm4_fast.h) against reference behaviour.
#
#   WS=~/ag/b4s-ps4 bash tools/bench/pm4_fast_test.sh
set -euo pipefail
WS=${WS:?workspace}
SRC=$WS/src/B4S-Android
OUT=$WS/build/pm4-fast-test
mkdir -p "$OUT"
CXX=${CXX:-clang++}
"$CXX" -O2 -std=c++20 -Wall -Wextra -pthread -I"$SRC/runtime/gpu/shim" \
  "$SRC/tools/bench/pm4_fast_test.cpp" -o "$OUT/pm4_fast_test"
"$OUT/pm4_fast_test"
