#!/usr/bin/env bash
# B4S-Android: builds tools/bench/atrac9_init_test.c on a Linux PC (the rn4qsla workspace layout of
# tools/app/build_native_linux.sh) and runs it: b4s_atrac9_init against LibAtrac9's InitDecoder, handle for handle,
# the global tables before and after rebuilds, and the time per decoder setup.
#
#   WS=~/ag/b4s-ps4 [SRC=<a tree with runtime/>] [OUT=<dir>] bash tools/bench/atrac9_init_test.sh
set -euo pipefail
WS=${WS:?workspace}
SRC=${SRC:-$WS/src/B4S-Android}
PC=${PC:-$WS/src/pcport}
OUT=${OUT:-$WS/build/atrac9-init}
mkdir -p "$OUT"
CC=${CC:-clang}
FLAGS=(-O2 -std=gnu11 -w -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" -I"$PC" -I"$PC/third_party/LibAtrac9/C/src")
"$CC" "${FLAGS[@]}" "$SRC/tools/bench/atrac9_init_test.c" "$PC"/third_party/LibAtrac9/C/src/*.c -lm -lpthread \
  -o "$OUT/atrac9_init_test"
"$OUT/atrac9_init_test"
