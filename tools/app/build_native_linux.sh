#!/usr/bin/env bash
# B4S-Android: the app's native libraries (libmain.so and libadrenotools' hook libraries) built on a
# Linux host with the Linux NDK, for when the Windows PC is short on RAM. The Windows script
# (build_apk.ps1) then only packages: copy out/jniLibs/arm64-v8a/*.so into build/app-native/jniLibs/arm64-v8a
# and run `build_apk.ps1 -Mode apk`.
#
#   WS=~/ag/b4s-ps4 JOBS=8 NDK=~/android-ndk-r28c bash tools/app/build_native_linux.sh
#
# Expected under $WS/src (a copy of the Windows tree's sources, no build outputs; tools/remote/README.md):
#   B4S-Android/{runtime,patches,third_party/FEX,third_party/deps}
#   pcport/third_party/LibAtrac9            (from krixsan's Basara-4-Sumeragi-Native-PC)
#   u3wii/third_party/deps/SDL, u3wii/third_party/src/libadrenotools   (from U3Wii-Android)
# Or straight from a clone after tools/deps/fetch_deps.sh (WS then only holds build/ and out/):
#   WS=~/b4s-ws B4S=$PWD EXT=$PWD/third_party/ext bash tools/app/build_native_linux.sh
# (B4S: the repository; EXT: fetch_deps.sh's third_party/ext; PCPORT, SDL, ADRENOTOOLS: each tree on its own.)
# FEXCore is built first, with tools/fex/build_fexcore.sh's options (its patches are already in the copied
# FEX tree, or applied by fetch_deps.sh), including -std=gnu++20 ahead of the forced include: CMake's compiler
# check compiles with CMAKE_CXX_FLAGS in the default C++17, where atomic_ref_compat.h's memory_order:: names do
# not exist (FEX's own targets are C++20 either way).
# Outputs: $WS/build/{fex-android,app-android} and the stripped .so files in $WS/out.
# CPU=v80 (B4S, 2026-12-10): the ARMv8.0 build for cores without LSE (docs/research/armv80-2026-12-10.md): FEXCore
# at TUNE_ARCH=generic (-march=armv8-a+crc), the runtime with -DB4S_APP=ON -DB4S_ARMV80=ON, in their own trees
# ($WS/build/{fex-android,app-android}-armv80) with the libraries in $WS/out-armv80. The module is built apart
# (tools/recomp/build_module.sh MARCH=armv8-a).
set -euo pipefail
WS=${WS:?workspace}
JOBS=${JOBS:-8}
NDK=${NDK:-$HOME/android-ndk-r28c}
SRC=$WS/src
B=${B4S:-$SRC/B4S-Android}
if [ -n "${EXT:-}" ]; then
  PCPORT=${PCPORT:-$EXT/Basara-4-Sumeragi-Native-PC}
  SDL=${SDL:-$EXT/SDL}
  ADRENOTOOLS=${ADRENOTOOLS:-$EXT/libadrenotools}
fi
PCPORT=${PCPORT:-$SRC/pcport}
SDL=${SDL:-$SRC/u3wii/third_party/deps/SDL}
ADRENOTOOLS=${ADRENOTOOLS:-$SRC/u3wii/third_party/src/libadrenotools}
FEX=$B/third_party/FEX
CPU=${CPU:-v82}
case "$CPU" in
v82) SFX=; FEX_ARCH=armv8.2-a; APP_CPU=() ;;
v80) SFX=-armv80; FEX_ARCH=generic; APP_CPU=(-DB4S_ARMV80=ON) ;;
*) echo "CPU is v82 (default) or v80"; exit 1 ;;
esac
FEX_OUT=$WS/build/fex-android$SFX
APP_OUT=$WS/build/app-android$SFX
OUT=$WS/out$SFX/jniLibs/arm64-v8a
TOOLCHAIN=$NDK/build/cmake/android.toolchain.cmake
LAUNCHER=()
command -v ccache >/dev/null && LAUNCHER=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
start=$(date +%s)
mkdir -p "$WS/build" # the logs below go there before cmake creates anything

echo "== FEXCore ($FEX_OUT)"
# B4S, 2026-12-01: FEXCore's own C++ for ARMv8.2 like the runtime (runtime/CMakeLists.txt): LSE atomics
# inline in its locks and allocators instead of the outlined __aarch64_* helpers. A tree configured
# with other tune flags is configured again (FEX_TUNE is recorded next to build.ninja).
FEX_TUNE="-DTUNE_CPU=none -DTUNE_ARCH=$FEX_ARCH"
if [ -f "$FEX_OUT/build.ninja" ] && [ "$(cat "$FEX_OUT/b4s-tune.txt" 2>/dev/null)" != "$FEX_TUNE" ]; then
  echo "FEXCore tune flags changed: configuring again"
  rm -f "$FEX_OUT/build.ninja"
fi
if [ ! -f "$FEX_OUT/build.ninja" ]; then
  rm -rf "$FEX_OUT" # a configure that failed leaves its compiler checks cached
  cmake -G Ninja -S "$FEX" -B "$FEX_OUT" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 \
    -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_CXX_FLAGS=-std=gnu++20 -include $B/patches/fex/compat/android_compat.h" \
    $FEX_TUNE \
    -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF \
    -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_LTO=OFF -DENABLE_CCACHE=OFF \
    -DENABLE_OFFLINE_TELEMETRY=OFF \
    -DOVERRIDE_VERSION=FEX-2611.1 -DOVERRIDE_HASH=4f9c1f1e36443d22d7655477e34f51b95b685bf1 \
    "${LAUNCHER[@]}" > "$WS/build/fex-configure$SFX.log" 2>&1 || { tail -30 "$WS/build/fex-configure$SFX.log"; exit 1; }
  echo "$FEX_TUNE" > "$FEX_OUT/b4s-tune.txt"
fi
ninja -C "$FEX_OUT" -j "$JOBS" libFEXCore.a libFEXCore_Base.a libJemallocLibs.a librpmalloc.a libfmt.a libxxhash.a \
  libsoftfloat_3e.a libcephes_128bit.a > "$WS/build/fex-build$SFX.log" 2>&1 || { tail -40 "$WS/build/fex-build$SFX.log"; exit 1; }
tail -1 "$WS/build/fex-build$SFX.log"

echo "== runtime and renderer ($APP_OUT)"
if [ ! -f "$APP_OUT/build.ninja" ]; then
  rm -rf "$APP_OUT"
  cmake -G Ninja -S "$B/runtime" -B "$APP_OUT" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DANDROID_STL=c++_static \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DB4S_APP=ON "${APP_CPU[@]}" \
    -DPCPORT_REPO="$PCPORT" \
    -DSDL3_INCLUDE="$SDL/include" \
    -DSDL3_SOURCE="$SDL" \
    -DADRENOTOOLS_SOURCE="$ADRENOTOOLS" \
    -DFEX_BUILD="$FEX_OUT" \
    "${LAUNCHER[@]}" > "$WS/build/app-configure$SFX.log" 2>&1 || { tail -40 "$WS/build/app-configure$SFX.log"; exit 1; }
fi
ninja -C "$APP_OUT" -j "$JOBS" b4s_main main_hook file_redirect_hook gsl_alloc_hook hook_impl \
  > "$WS/build/app-build$SFX.log" 2>&1 || { grep -E "error|FAILED" "$WS/build/app-build$SFX.log" | head -40; exit 1; }
tail -1 "$WS/build/app-build$SFX.log"
echo "warnings: $(grep -c 'warning:' "$WS/build/app-build$SFX.log" || true) (log $WS/build/app-build$SFX.log)"

echo "== stripped libraries ($OUT)"
STRIP=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip
rm -rf "$OUT"
mkdir -p "$OUT"
"$STRIP" --strip-unneeded -o "$OUT/libmain.so" "$APP_OUT/libmain.so"
for h in libhook_impl.so libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so; do
  src=$(find "$APP_OUT/adrenotools" -name "$h" | head -1)
  [ -n "$src" ] || { echo "missing hook $h"; exit 1; }
  "$STRIP" --strip-unneeded -o "$OUT/$h" "$src"
done
ls -la "$OUT"
sha256sum "$OUT"/*.so
echo "built in $(( $(date +%s) - start )) s"
