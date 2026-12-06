#!/usr/bin/env bash
# Builds FEXCore (third_party/FEX, FEX-2611.1) as a static library for Android arm64.
# See patches/fex/README.md. Run from Git Bash on the build PC.
set -euo pipefail
export MSYS_NO_PATHCONV=1

# The repository this script is in (F:/... in Git Bash); NDK, CMAKE, NINJA default to the owner's paths, then PATH.
B=$(cd "$(dirname "$0")/../.." && { pwd -W 2> /dev/null || pwd; })
NDK=${NDK:-E:/Installers/andr_1/ndk/28.2.13676358}
CMAKE=${CMAKE:-F:/basara_work/U3Wii-Android/third_party/cmake/bin/cmake.exe}
NINJA=${NINJA:-F:/basara_work/U3Wii-Android/third_party/ninja/ninja.exe}
[ -e "$CMAKE" ] || CMAKE=cmake
if [ ! -e "$NINJA" ]; then
  NINJA=$(command -v ninja) || { echo "ninja not found (NINJA=<path>)"; exit 1; }
  if command -v cygpath > /dev/null; then NINJA=$(cygpath -m "$NINJA"); fi # cmake.exe needs C:/... (no path conversion)
fi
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
# B4S, 2026-12-06: -std=gnu++20 ahead of the forced include, as build_native_linux.sh has it: a fresh configure
# (CMake 4.3 too) runs its C++ compiler check with these flags in C++17, where atomic_ref_compat.h's
# memory_order:: names do not exist, and stops. FEX's own targets are C++20 either way.
"$CMAKE" -G Ninja -S "$FEX" -B "$OUT" \
  -DCMAKE_MAKE_PROGRAM="$NINJA" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 \
  -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_CXX_FLAGS=-std=gnu++20 -include $B/patches/fex/compat/android_compat.h" \
  -DTUNE_CPU=none -DTUNE_ARCH=armv8.2-a \
  -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF \
  -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_LTO=OFF -DENABLE_CCACHE=OFF \
  -DENABLE_OFFLINE_TELEMETRY=OFF

"$NINJA" -C "$OUT" libFEXCore.a libFEXCore_Base.a libJemallocLibs.a librpmalloc.a libfmt.a libxxhash.a libsoftfloat_3e.a libcephes_128bit.a
ls -la "$OUT/FEXCore/Source/libFEXCore.a"
