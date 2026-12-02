#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/srt_vm_test.cpp on a Linux PC (the rn4qsla workspace layout of
# tools/app/build_native_linux.sh): the SRT walker's compact form against its interpreter, same results
# and the time per walker.
#
#   WS=~/ag/b4s-ps4 bash tools/bench/srt_vm_test.sh [walkers] [repetitions] [computed offsets 1|0]
set -euo pipefail
WS=${WS:?workspace}
SRC=$WS/src/B4S-Android
OUT=$WS/build/srt-vm-test
mkdir -p "$OUT"
CXX=${CXX:-clang++}
"$CXX" -O3 -std=c++20 -Wall -Wextra -DB4S_SRT_HOST_TEST -I"$SRC/runtime/gpu/compat" \
  "$SRC/tools/bench/srt_vm_test.cpp" "$SRC/runtime/gpu/compat/srt_vm.cpp" -o "$OUT/srt_vm_test"
"$OUT/srt_vm_test" "$@"
