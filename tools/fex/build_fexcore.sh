#!/usr/bin/env bash
# Builds FEXCore (third_party/FEX, FEX-2611.1) as a static library for Android arm64.
# See patches/fex/README.md. Run from Git Bash on the build PC.
set -euo pipefail
export MSYS_NO_PATHCONV=1

B=F:/basara_work/B4S-Android
NDK=${NDK:-E:/Installers/andr_1/ndk/28.2.13676358}
CMAKE=${CMAKE:-F:/basara_work/U3Wii-Android/third_party/cmake/bin/cmake.exe}
NINJA=${NINJA:-F:/basara_work/U3Wii-Android/third_party/ninja/ninja.exe}
FEX=$B/third_party/FEX
OUT=$B/build/fex-android

# Apply our local patches once each (a patch that no longer applies cleanly is already in).
for p in "$B"/patches/fex/*.patch; do
  if git -C "$FEX" apply --check "$p" 2>/dev/null; then
    git -C "$FEX" apply "$p"
  fi
done

# B4S, 2026-12-01: FEXCore's own C++ for ARMv8.2 like the runtime (LSE atomics inline; was generic).
# A tree configured with the old flags needs a clean configure (delete build/fex-android).
"$CMAKE" -G Ninja -S "$FEX" -B "$OUT" \
  -DCMAKE_MAKE_PROGRAM="$NINJA" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 \
  -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_CXX_FLAGS=-include $B/patches/fex/compat/android_compat.h" \
  -DTUNE_CPU=none -DTUNE_ARCH=armv8.2-a \
  -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF \
  -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_LTO=OFF -DENABLE_CCACHE=OFF \
  -DENABLE_OFFLINE_TELEMETRY=OFF

"$NINJA" -C "$OUT" libFEXCore.a libFEXCore_Base.a libJemallocLibs.a librpmalloc.a libfmt.a libxxhash.a libsoftfloat_3e.a libcephes_128bit.a
ls -la "$OUT/FEXCore/Source/libFEXCore.a"
