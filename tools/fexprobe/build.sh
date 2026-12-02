#!/usr/bin/env bash
# Builds fexprobe for Android arm64 against the FEXCore build from tools/fex/build_fexcore.sh.
set -euo pipefail
export MSYS_NO_PATHCONV=1

B=F:/basara_work/B4S-Android
NDK=${NDK:-E:/Installers/andr_1/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin
SYSROOT=$NDK/toolchains/llvm/prebuilt/windows-x86_64/sysroot
FEX=$B/third_party/FEX
FB=$B/build/fex-android
SRC=$B/tools/fexprobe
OUT=$B/build/fexprobe
mkdir -p "$OUT"

# Guest: x86-64 assembly -> raw .text blob + symbol offsets -> C header.
"$BIN/clang.exe" --target=x86_64-linux-android30 -c "$SRC/guest.S" -o "$OUT/guest.o"
if "$BIN/llvm-readelf.exe" -r "$OUT/guest.o" | grep -q "R_X86_64"; then
  echo "guest.S must not need relocations" >&2
  exit 1
fi
"$BIN/llvm-objcopy.exe" -O binary --only-section=.text "$OUT/guest.o" "$OUT/guest.bin"
"$BIN/llvm-nm.exe" --defined-only "$OUT/guest.o" > "$OUT/guest.syms"
python -I "$SRC/gen_blob.py" "$OUT/guest.bin" "$OUT/guest.syms" "$OUT/guest_blob.h"

# Host: same defines and flags FEXCore was built with (see build.ninja).
"$BIN/clang++.exe" --target=aarch64-linux-android30 --sysroot="$SYSROOT" \
  -std=gnu++20 -O2 -fno-exceptions -fPIE -pie -march=armv8-a+crc \
  -include "$B/patches/fex/compat/android_compat.h" \
  -DARCHITECTURE_arm64=1 -DJIT_ARM64 -DFEX_DISABLE_TELEMETRY=1 \
  "-DFEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all))" -DFEXCORE_HAS_PRESERVE_ALL_ATTR=1 \
  -I"$OUT" -I"$FEX/FEXCore/include" -I"$FB/include" -I"$FEX/External/fmt/include" \
  -I"$FEX/FEXHeaderUtils" -I"$FEX/External/unordered_dense/include" \
  "$SRC/fexprobe.cpp" \
  "$FB/FEXCore/Source/libFEXCore.a" "$FB/FEXCore/Source/libFEXCore_Base.a" \
  "$FB/FEXCore/Source/libJemallocLibs.a" "$FB/External/rpmalloc/librpmalloc.a" \
  "$FB/External/fmt/libfmt.a" "$FB/External/xxhash/cmake_unofficial/libxxhash.a" \
  "$FB/External/cephes/libcephes_128bit.a" "$FB/External/SoftFloat-3e/libsoftfloat_3e.a" \
  -static-libstdc++ -ldl -llog -o "$OUT/fexprobe"
ls -la "$OUT/fexprobe"
