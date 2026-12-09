#!/usr/bin/env bash
# B4S-Android: builds tools/bench/ngs2_restart_test.c on a Linux PC (the rn4qsla workspace layout of
# tools/app/build_native_linux.sh) and runs it: the default graph (every restart order must keep playing),
# B4S_NGS2_SETUP_RESET=off (the old behaviour: the two racing orders must starve, as on the tester's phone), then both
# again with B4S_NGS2_LOG to show the log lines of a restart (docs/research/bgm-restart-2026-12-09.md).
#
#   WS=~/ag/b4s-ps4 [SRC=<a tree with runtime/>] [OUT=<dir>] bash tools/bench/ngs2_restart_test.sh
set -euo pipefail
WS=${WS:?workspace}
SRC=${SRC:-$WS/src/B4S-Android}
PC=$WS/src/pcport
OUT=${OUT:-$WS/build/ngs2-restart}
mkdir -p "$OUT"
CC=${CC:-clang}
FLAGS=(-O2 -g -std=gnu11 -w -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" -I"$PC" -I"$PC/third_party/LibAtrac9/C/src")
"$CC" "${FLAGS[@]}" "$SRC/tools/bench/ngs2_restart_test.c" "$PC"/third_party/LibAtrac9/C/src/*.c -lm -lpthread \
  -o "$OUT/ngs2_restart_test"
echo "== default"
env -u B4S_NGS2_SETUP_RESET -u B4S_NGS2_LOG "$OUT/ngs2_restart_test"
echo "== B4S_NGS2_SETUP_RESET=off"
env -u B4S_NGS2_LOG B4S_NGS2_SETUP_RESET=off "$OUT/ngs2_restart_test" expect-starve
echo "== default, B4S_NGS2_LOG: the restart's lines"
rm -f "$OUT/ngs2.log"
env -u B4S_NGS2_SETUP_RESET B4S_NGS2_LOG="$OUT/ngs2.log" "$OUT/ngs2_restart_test" > /dev/null 2>&1
grep -m 6 -E "ngs2\.(setup|state_after_setup)" "$OUT/ngs2.log"
echo "== B4S_NGS2_SETUP_RESET=off, B4S_NGS2_LOG: the same lines"
rm -f "$OUT/ngs2.log"
B4S_NGS2_SETUP_RESET=off B4S_NGS2_LOG="$OUT/ngs2.log" "$OUT/ngs2_restart_test" expect-starve > /dev/null 2>&1
grep -m 6 -E "ngs2\.(setup|state_after_setup)" "$OUT/ngs2.log"
echo "OK: the fix keeps the restarted stream fed; without it the stream starves"
