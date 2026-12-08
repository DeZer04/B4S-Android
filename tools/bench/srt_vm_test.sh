#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/srt_vm_test.cpp on a Linux PC (the rn4qsla workspace layout of
# tools/app/build_native_linux.sh): the SRT walker's compact forms against its interpreter, same results
# and the time per walker. ARM64=1 also builds it for arm64 with the NDK (a static binary with
# srt_vm_loads.S and srt_vm.cpp's fault handler) and runs it under qemu-aarch64: the pure form's
# assembly with real faults (a page mapped PROT_NONE).
#
#   WS=~/ag/b4s-ps4 [ARM64=1] bash tools/bench/srt_vm_test.sh [walkers] [repetitions] [computed offsets 1|0]
set -euo pipefail
WS=${WS:?workspace}
SRC=$WS/src/B4S-Android
OUT=$WS/build/srt-vm-test
mkdir -p "$OUT"
CXX=${CXX:-clang++}
"$CXX" -O3 -std=c++20 -Wall -Wextra -DB4S_SRT_HOST_TEST -I"$SRC/runtime/gpu/compat" \
  "$SRC/tools/bench/srt_vm_test.cpp" "$SRC/runtime/gpu/compat/srt_vm.cpp" -o "$OUT/srt_vm_test"
"$OUT/srt_vm_test" "$@"
if [ "${ARM64:-0}" = 1 ]; then
  NDK=${NDK:-$HOME/android-ndk-r28c}
  "$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++" --target=aarch64-linux-android30 -march=armv8.2-a \
    -static -static-libstdc++ -O3 -std=c++20 -Wall -Wextra -DB4S_SRT_HOST_TEST -I"$SRC/runtime/gpu/compat" \
    "$SRC/tools/bench/srt_vm_test.cpp" "$SRC/runtime/gpu/compat/srt_vm.cpp" \
    "$SRC/runtime/gpu/compat/srt_vm_loads.S" -o "$OUT/srt_vm_test_arm64"
  qemu-aarch64 "$OUT/srt_vm_test_arm64" "$@"
fi
