#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/ngs2_bench.c on a Linux PC (the rn4qsla workspace layout of
# tools/app/build_native_linux.sh), for the current runtime_ngs2_graph.c and, with BASE=<older copy>,
# for that copy too (same arguments: before/after).
#
#   WS=~/ag/b4s-ps4 [BASE=/path/ngs2_old.c] bash tools/bench/ngs2_bench.sh [voices per rack] [playing] [renders]
set -euo pipefail
WS=${WS:?workspace}
SRC=$WS/src/B4S-Android
PC=$WS/src/pcport
OUT=$WS/build/ngs2-bench
mkdir -p "$OUT"
CC=${CC:-clang}
FLAGS=(-O3 -std=gnu11 -w -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" -I"$PC" -I"$PC/third_party/LibAtrac9/C/src")
ATRAC9=("$PC"/third_party/LibAtrac9/C/src/*.c)
build() { # name, graph source
  "$CC" "${FLAGS[@]}" -DNGS2_SRC="\"$2\"" "$SRC/tools/bench/ngs2_bench.c" "${ATRAC9[@]}" -lm -lpthread -o "$OUT/$1"
}
build current "$SRC/runtime/pcport/runtime_ngs2_graph.c"
[ -n "${BASE:-}" ] && build base "$BASE"
for run in 1 2 3; do
  [ -n "${BASE:-}" ] && "$OUT/base" "$@"
  "$OUT/current" "$@"
done
