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
# LTO=thin and PGO=generate|use (B4S, 2026-12-10; docs/research/pgo-thinlto-2026-12-10.md): -DB4S_THINLTO=ON and
# -DB4S_PGO, each combination in its own tree and output folder ($WS/build/app-android<cpu><variant>,
# $WS/out<cpu><variant>; variant -thinlto, -pgogen, -pgouse, -thinlto-pgouse); FEXCore is shared. The default (no
# LTO, no PGO) is the normal build, unchanged.
#   PGO=generate: the instrumented libmain.so; $WS/out<cpu>-pgogen/pgo-roots.txt names the source trees, which
#     tools/phone/pgo_collect.sh merge turns into tokens (@B4S@, @SDL@, @PCPORT@, @BUILD@) in the merged profile.
#   PGO=use PGO_PROFILE=<merged .profdata>: the tokens become this build's trees (the profile's key of a file-local
#     function is its source file's full path), a fresh tree every time and no ccache (neither sees a new profile);
#     the log's use-pass warnings are counted: functions whose code changed since the profile, functions it lacks.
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
LTO=${LTO:-off}
PGO=${PGO:-off}
VAR=
case "$LTO" in
off) ;;
thin) VAR=$VAR-thinlto; APP_CPU+=(-DB4S_THINLTO=ON) ;;
*) echo "LTO is off (default) or thin"; exit 1 ;;
esac
case "$PGO" in
off) ;;
generate) VAR=$VAR-pgogen; APP_CPU+=(-DB4S_PGO=generate) ;;
use) VAR=$VAR-pgouse; [ -f "${PGO_PROFILE:-}" ] || { echo "PGO=use needs PGO_PROFILE=<merged .profdata>"; exit 1; } ;;
*) echo "PGO is off (default), generate or use"; exit 1 ;;
esac
FEX_OUT=$WS/build/fex-android$SFX
APP_OUT=$WS/build/app-android$SFX$VAR
OUT=$WS/out$SFX$VAR/jniLibs/arm64-v8a
TOOLCHAIN=$NDK/build/cmake/android.toolchain.cmake
PROFDATA=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-profdata
LAUNCHER=()
command -v ccache >/dev/null && LAUNCHER=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
# The profile's keys hold the source files' paths as the compiler saw them (CMake's, symlinks not resolved). No
# ccache in the PGO builds: with base_dir set (rn4qsla) it hands the compiler relative paths, which would put the
# build folder's place in the keys; and in a use build it would not see a new profile under the same file name.
norm() { realpath -s -m "$1"; }
[ "$PGO" = off ] || LAUNCHER=()
if [ "$PGO" = use ]; then
  rm -rf "$APP_OUT"
  mkdir -p "$WS/build"
  LOCAL_PROFILE=$WS/build/libmain$SFX$VAR.profdata
  "$PROFDATA" merge --text "$PGO_PROFILE" -o "$LOCAL_PROFILE.txt"
  sed -i -e "s#@B4S@/#$(norm "$B")/#g" -e "s#@SDL@/#$(norm "$SDL")/#g" -e "s#@PCPORT@/#$(norm "$PCPORT")/#g" \
    -e "s#@BUILD@/#$(norm "$APP_OUT")/#g" "$LOCAL_PROFILE.txt"
  "$PROFDATA" merge -o "$LOCAL_PROFILE" "$LOCAL_PROFILE.txt"
  rm -f "$LOCAL_PROFILE.txt"
  echo "profile: $PGO_PROFILE -> $LOCAL_PROFILE (this tree's paths)"
  "$PROFDATA" show "$LOCAL_PROFILE" | grep -E "^Total functions|^Maximum function count"
  APP_CPU+=(-DB4S_PGO=use "-DB4S_PGO_PROFILE=$LOCAL_PROFILE")
fi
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
    "${LAUNCHER[@]}" > "$WS/build/app-configure$SFX$VAR.log" 2>&1 || { tail -40 "$WS/build/app-configure$SFX$VAR.log"; exit 1; }
fi
ninja -C "$APP_OUT" -j "$JOBS" b4s_main main_hook file_redirect_hook gsl_alloc_hook hook_impl \
  > "$WS/build/app-build$SFX$VAR.log" 2>&1 || { grep -E "error|FAILED" "$WS/build/app-build$SFX$VAR.log" | head -40; exit 1; }
LOG=$WS/build/app-build$SFX$VAR.log
tail -1 "$LOG"
PGO_WARN='hash mismatch|no profile data available for function'
echo "warnings: $(grep 'warning:' "$LOG" | grep -Evc "$PGO_WARN" || true) (log $LOG)"
if [ "$PGO" = use ]; then
  # Each function once (an inline or template function is compiled in many files).
  total=$("$PROFDATA" show "$LOCAL_PROFILE" | awk '/^Total functions/ {print $NF}')
  { grep -oE 'hash mismatch\) [^ ]+' "$LOG" || true; } | awk '{print $NF}' | sort -u > "$LOG.changed.txt"
  { grep -oE 'no profile data available for function [^ ]+' "$LOG" || true; } | awk '{print $NF}' | sort -u > "$LOG.missing.txt"
  # The 1000 hottest functions of the profile (largest block counts), without the "<source path>;" of file-local ones:
  # how many of them this build compiles without their counts is the staleness that matters.
  "$PROFDATA" show --topn=1000 "$LOCAL_PROFILE" | sed -n 's/^ *\(.*\), max count = .*/\1/p' | sed 's/^.*;//' | sort -u \
    > "$LOG.hot.txt"
  hot_lost=$(sort -u "$LOG.changed.txt" "$LOG.missing.txt" | comm -12 - "$LOG.hot.txt" | wc -l)
  echo "profile match: $total functions in the profile; built without it: $(wc -l < "$LOG.changed.txt") changed since" \
    "the profile (hash mismatch), $(wc -l < "$LOG.missing.txt") not in it; of its $(wc -l < "$LOG.hot.txt") hottest," \
    "$hot_lost built without it (lists: $LOG.{changed,missing,hot}.txt)"
fi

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
if [ "$PGO" = generate ]; then
  # For pgo_collect.sh merge: the trees whose paths are in this build's profile keys.
  printf 'B4S=%s\nSDL=%s\nPCPORT=%s\nBUILD=%s\n' "$(norm "$B")" "$(norm "$SDL")" "$(norm "$PCPORT")" \
    "$(norm "$APP_OUT")" > "$OUT/../../pgo-roots.txt"
  cat "$OUT/../../pgo-roots.txt"
fi
ls -la "$OUT"
sha256sum "$OUT"/*.so
echo "built in $(( $(date +%s) - start )) s"
