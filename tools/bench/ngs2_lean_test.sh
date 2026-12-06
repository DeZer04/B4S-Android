#!/usr/bin/env bash
# B4S-Android: builds tools/bench/ngs2_lean_test.c on a Linux PC (the rn4qsla workspace layout of
# tools/app/build_native_linux.sh) and runs it without and with B4S_AUDIO_LEAN=1: the two hashes must be equal (the
# lean render is bit-exact), then the time per render of each.
#
#   WS=~/ag/b4s-ps4 [SRC=<a tree with runtime/>] [OUT=<dir>] bash tools/bench/ngs2_lean_test.sh [renders] [timing renders]
set -euo pipefail
WS=${WS:?workspace}
SRC=${SRC:-$WS/src/B4S-Android}
PC=$WS/src/pcport
OUT=${OUT:-$WS/build/ngs2-lean}
mkdir -p "$OUT"
CC=${CC:-clang}
FLAGS=(-O3 -std=gnu11 -w -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" -I"$PC" -I"$PC/third_party/LibAtrac9/C/src")
"$CC" "${FLAGS[@]}" "$SRC/tools/bench/ngs2_lean_test.c" "$PC"/third_party/LibAtrac9/C/src/*.c -lm -lpthread \
  -o "$OUT/ngs2_lean_test"
base=$(env -u B4S_AUDIO_LEAN "$OUT/ngs2_lean_test" "$@")
lean=$(B4S_AUDIO_LEAN=1 "$OUT/ngs2_lean_test" "$@" 2> /dev/null)
echo "$base"
echo "$lean"
h0=$(echo "$base" | sed -n 's/.*hash \([0-9a-f]*\).*/\1/p')
h1=$(echo "$lean" | sed -n 's/.*hash \([0-9a-f]*\).*/\1/p')
if [ -n "$h0" ] && [ "$h0" = "$h1" ]; then echo "SAME: the lean render is bit-exact ($h0)"; else echo "DIFFERENT: $h0 vs $h1"; exit 1; fi
