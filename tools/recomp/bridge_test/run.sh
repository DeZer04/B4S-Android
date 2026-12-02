#!/usr/bin/env bash
# tools/recomp/bridge_test/run.sh: builds and runs the unit test of runtime/b4s/recomp_bridge.cpp
# (test_bridge.cpp) on a Linux x86-64 machine with clang, lld, the NDK and qemu-aarch64 (rn4qsla's WSL):
#   1. x86-64: test_module.c built by tools/recomp/build_module.sh TARGET=host and loaded by the bridge
#      itself (B4S_RECOMP, dlopen, b4s_recomp_module_bind);
#   2. arm64: a static Android binary with the module linked in, under qemu-aarch64 (recomp_bridge.S's host
#      call with real AAPCS64 functions, FPCR).
# Each runs with every entry patched, with B4S_RECOMP_FUNCS=<file>, and with B4S_RECOMP_ESCAPE=fatal; arm64
# also as an ABI 2 module (escapes fatal).
# OUT (default /tmp/b4s-bridge-test) holds the builds; NDK (default ~/android-ndk-r28c).
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
RT=$ROOT/runtime
OUT=${OUT:-/tmp/b4s-bridge-test}
NDK=${NDK:-$HOME/android-ndk-r28c}
NDKBIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
INC=(-I"$HERE" -I"$RT/b4s" -I"$RT/recomp/include")
WARN=(-Wall -Wextra -Werror -Wno-unused-parameter)
rm -rf "$OUT"
mkdir -p "$OUT/mod" "$OUT/host" "$OUT/arm64"
cp "$HERE/test_module.c" "$OUT/mod/"
printf '0x1000\n# a comment\n1500 the second one\n0x9999\n' > "$OUT/funcs.txt"

echo "== x86-64: the module through build_module.sh and the bridge's dlopen"
TARGET=host JOBS=2 bash "$ROOT/tools/recomp/build_module.sh" "$OUT/mod" "$OUT/host/recomp_test.so"
clang++ -std=c++20 -O1 -g "${WARN[@]}" -DB4S_RECOMP_BRIDGE_TEST "${INC[@]}" \
  "$RT/b4s/recomp_bridge.cpp" "$HERE/test_bridge.cpp" -o "$OUT/host/test_bridge" -ldl -lpthread
"$OUT/host/test_bridge" "$OUT/host/recomp_test.so"
B4S_RECOMP_FUNCS=$OUT/funcs.txt TEST_FUNCS=1 "$OUT/host/test_bridge" "$OUT/host/recomp_test.so"
B4S_RECOMP_ESCAPE=fatal TEST_ESCAPE_FATAL=1 "$OUT/host/test_bridge" "$OUT/host/recomp_test.so"

echo "== arm64: static Android binary under qemu-aarch64, the module linked in"
CC=("$NDKBIN/clang" --target=aarch64-linux-android30 -march=armv8.2-a)
"${CC[@]}" -O2 -std=gnu11 -Wall -Werror -DB4S_RECOMP_TSO=1 -ffp-contract=off -fwrapv -fno-strict-aliasing \
  -I"$RT/recomp/include" -c "$HERE/test_module.c" -o "$OUT/arm64/test_module.o"
"${CC[@]}" -c "$RT/b4s/recomp_bridge.S" -o "$OUT/arm64/recomp_bridge_S.o"
"$NDKBIN/clang++" --target=aarch64-linux-android30 -march=armv8.2-a -std=c++20 -O1 "${WARN[@]}" \
  -DB4S_RECOMP_BRIDGE_TEST -DBRIDGE_TEST_STATIC "${INC[@]}" -static -static-libstdc++ \
  "$RT/b4s/recomp_bridge.cpp" "$HERE/test_bridge.cpp" "$OUT/arm64/test_module.o" "$OUT/arm64/recomp_bridge_S.o" \
  -o "$OUT/arm64/test_bridge" -ldl
qemu-aarch64 "$OUT/arm64/test_bridge"
B4S_RECOMP_FUNCS=$OUT/funcs.txt TEST_FUNCS=1 qemu-aarch64 "$OUT/arm64/test_bridge"
B4S_RECOMP_ESCAPE=fatal TEST_ESCAPE_FATAL=1 qemu-aarch64 "$OUT/arm64/test_bridge"
TEST_ABI=2 TEST_ESCAPE_FATAL=1 qemu-aarch64 "$OUT/arm64/test_bridge"
echo "bridge test: all passed"
