#!/usr/bin/env bash
# B4S FRAMEGEN (docs/research/frame-generation.md): libbloodframe.so for the APK, from the Bloodframe tree that
# `bash tools/deps/fetch_deps.sh framegen` puts in third_party/ext/bloodframe (ducvd89/bloodframe @ c290275, MIT).
#
#   bash tools/framegen/build_bloodframe.sh [--ndk DIR] [--src DIR] [--out DIR] [--jobs N]
#
# The library is Bloodframe's own CMake target (android/CMakeLists.txt: the framegen backend, the Lossless.dll
# reader, dxbc, pe-parse and volk in one .so that exports only bb_lsfg_*), configured here with the static C++
# runtime (ANDROID_STL=c++_static) instead of build-android.sh's c++_shared, so the APK needs no libc++_shared.so;
# its --exclude-libs keeps libc++'s symbols inside. No shader and no Lossless.dll is part of the build: the
# player's own Lossless.dll is read at run time.
#
# Results in --out (default build/bloodframe): libbloodframe.so (stripped), libbloodframe.so.sha256 and
# licenses/ (Bloodframe/lsfg-vk MIT, dxbc zlib, pe-parse MIT, volk MIT), which must ship with the library
# (NOTICE.md lists them). tools/app/build_apk.ps1 -Mode stage copies the library into the APK's jniLibs.
#
# Linux (the build host rn4qsla, tools/remote/README.md) or Git Bash on Windows. --ndk defaults to
# $ANDROID_NDK_HOME, then ~/android-ndk-r28c; cmake and ninja from PATH (CMAKE=, NINJA= to name them).
set -euo pipefail
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
src=$REPO/third_party/ext/bloodframe
out=$REPO/build/bloodframe
ndk=${ANDROID_NDK_HOME:-$HOME/android-ndk-r28c}
jobs=$(nproc 2> /dev/null || echo 2)
while (($#)); do
  case $1 in
    --ndk) ndk=$2; shift 2 ;;
    --src) src=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    --jobs|-j) jobs=$2; shift 2 ;;
    -h|--help) sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown argument: $1 (see --help)" >&2; exit 2 ;;
  esac
done
cmake=${CMAKE:-cmake}
ninja=${NINJA:-ninja}
[ -f "$src/android/bb_lsfg.h" ] || { echo "no Bloodframe tree in $src: bash tools/deps/fetch_deps.sh framegen" >&2; exit 1; }
[ -f "$src/thirdparty/dxbc/CMakeLists.txt" ] || { echo "$src lacks its submodules: bash tools/deps/fetch_deps.sh framegen" >&2; exit 1; }
[ -f "$ndk/build/cmake/android.toolchain.cmake" ] || { echo "no NDK at $ndk (--ndk)" >&2; exit 1; }
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) host=windows-x86_64; win=1 ;;
  *) host=linux-x86_64; win=0 ;;
esac
llvm=$ndk/toolchains/llvm/prebuilt/$host/bin
# cmake.exe wants Windows paths (C:/...); Git Bash's are /c/...
p() { if [ $win = 1 ]; then cygpath -m "$1"; else printf '%s' "$1"; fi; }
bd=$out/build
mkdir -p "$out/licenses"
if [ ! -f "$bd/build.ninja" ]; then
  rm -rf "$bd"
  "$cmake" -S "$(p "$src")" -B "$(p "$bd")" -G Ninja -DCMAKE_MAKE_PROGRAM="$(p "$(command -v "$ninja")")" \
    -DBLOODFRAME=ON -DCMAKE_TOOLCHAIN_FILE="$(p "$ndk/build/cmake/android.toolchain.cmake")" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DANDROID_STL=c++_static \
    -DCMAKE_BUILD_TYPE=Release > "$out/configure.log" 2>&1 || { tail -30 "$out/configure.log" >&2; rm -rf "$bd"; exit 1; }
fi
"$cmake" --build "$(p "$bd")" --target bloodframe -j "$jobs" > "$out/build.log" 2>&1 ||
  { grep -E "error|FAILED" "$out/build.log" | tail -40 >&2; exit 1; }
built=$(find "$bd" -name libbloodframe.so -print -quit)
[ -n "$built" ] || { echo "libbloodframe.so was not built (see $out/build.log)" >&2; exit 1; }
strip=$llvm/llvm-strip
[ -x "$strip" ] || strip=$llvm/llvm-strip.exe
"$strip" --strip-unneeded -o "$out/libbloodframe.so" "$built"

# What the APK must ship next to it (Bloodframe's build-android.sh copies the same files).
cp "$src/LICENSE.md" "$out/licenses/bloodframe-lsfg-vk.LICENSE.md"
cp "$src/thirdparty/dxbc/LICENSE.md" "$out/licenses/bloodframe-dxbc.LICENSE.md"
cp "$src/thirdparty/pe-parse/LICENSE" "$out/licenses/bloodframe-pe-parse.LICENSE"
cp "$src/thirdparty/volk/LICENSE.md" "$out/licenses/bloodframe-volk.LICENSE.md"
rev=$(git -C "$src" rev-parse --short=12 HEAD 2> /dev/null || echo unknown)
printf 'Bloodframe %s (https://github.com/ducvd89/bloodframe): lsfg-vk 1.0 by PancakeTAS (MIT) via GameNative'"'"'s lsfg-vk-android by Ragnarok93 (MIT); dxbc from GameNative/dxbc 78ab59a (zlib)\n' "$rev" \
  > "$out/licenses/bloodframe-source.txt"

# The checks: only the C API leaves the library, and it needs nothing outside the system's own libraries.
nm=$llvm/llvm-nm
[ -x "$nm" ] || nm=$llvm/llvm-nm.exe
readelf=$llvm/llvm-readelf
[ -x "$readelf" ] || readelf=$llvm/llvm-readelf.exe
exported=$("$nm" -D --defined-only "$out/libbloodframe.so" | awk '{print $3}' | grep -v '^_' | sort | tr '\n' ' ')
needed=$("$readelf" -d "$out/libbloodframe.so" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')
case " $needed " in *libc++_shared*) echo "libbloodframe.so needs libc++_shared.so: the static runtime was not used" >&2; exit 1 ;; esac
for f in $exported; do
  case $f in bb_lsfg_*) ;; *) echo "unexpected export $f" >&2; exit 1 ;; esac
done
(cd "$out" && sha256sum libbloodframe.so | tee libbloodframe.so.sha256)
echo "Bloodframe $rev: $out/libbloodframe.so ($(($(wc -c < "$out/libbloodframe.so") / 1024)) KB), exports: $exported; needs: $needed"
