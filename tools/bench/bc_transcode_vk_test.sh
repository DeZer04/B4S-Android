#!/usr/bin/env bash
# B4S, 2026-12-08 (docs/research/mali-bc-transcode-2026-12-08.md): the BC -> EAC/ETC2 transcode shaders on
# lavapipe. Compiles each shader as the build does (glslc of the NDK, Vulkan 1.3) and validates it, compiles the
# CHECK_OUTPUT variants the test runs, builds tools/bench/bc_transcode_vk_test.cpp, and runs every set of
# tools/bench/bc_transcode_data.py's output through it and through tools/bench/etc2_check.py.
#   bash tools/bench/bc_transcode_vk_test.sh <repo dir> <data dir> <work dir>
# FILTER (a regex) runs only the sets it matches; CHECK_DEFINES adds -D options to the checked shaders (search
# experiments such as -DTRY_TH_ERROR=0.0).
# Needs: the NDK's glslc (GLSLC), spirv-val, clang/clang++, the Vulkan headers and loader, Mesa's lavapipe,
# python3, curl (Mesa's ETC2 decoder source, once).
set -euo pipefail
R=$1
DATA=$2
W=$3
GLSLC=${GLSLC:-$HOME/android-ndk-r28c/shader-tools/linux-x86_64/glslc}
SPIRV_VAL=${SPIRV_VAL:-spirv-val}
SH=$R/runtime/gpu/shadps4/video_core/host_shaders
mkdir -p "$W"

spv() { # <out name> <source> [defines...]
  local out=$1 src=$2
  shift 2
  "$GLSLC" --target-env=vulkan1.3 "$@" -o "$W/$out.spv" "$src"
  "$SPIRV_VAL" --target-env vulkan1.3 "$W/$out.spv"
}
# As android.cmake builds them.
spv bc45_to_eac "$SH/bc45_to_eac.comp"
for b in BC1 BC2 BC3 BC7; do
  spv "bc_to_etc2_${b,,}" "$SH/bc_to_etc2.comp" "-DSRC_$b=1"
done
echo "shaders: built and validated ($(stat -c %s "$W"/bc45_to_eac.spv "$W"/bc_to_etc2_*.spv | paste -sd' ') bytes)"
# The test's variants.
# shellcheck disable=SC2086
spv check_bc45 "$SH/bc45_to_eac.comp" -DCHECK_OUTPUT=1 ${CHECK_DEFINES:-}
for b in BC1 BC2 BC3 BC7; do
  # shellcheck disable=SC2086
  spv "check_${b,,}" "$SH/bc_to_etc2.comp" "-DSRC_$b=1" -DCHECK_OUTPUT=1 ${CHECK_DEFINES:-}
  spv "source_${b,,}" "$SH/bc_to_etc2.comp" "-DSRC_$b=1" -DCHECK_OUTPUT=1 -DCHECK_SOURCE=1
done
spv fetch "$R/tools/bench/bc_transcode_fetch.comp"
# Mesa's ETC2/EAC block decoders (lavapipe cannot sample ETC2): texcompress_etc.c at a fixed commit, the part
# from struct etc2_block to etc2_rgba8_fetch_texel, compiled into the test (bc_transcode_mesa_etc.c).
MESA_COMMIT=8ff175f08cd08cf1552afaf0b7ed9857bbabc82f
M=$W/mesa
if [ ! -s "$M/texcompress_etc.c" ] || [ ! -s "$M/util/format/texcompress_etc_tmp.h" ]; then
  mkdir -p "$M/util/format"
  curl -sfL -o "$M/texcompress_etc.c" \
    "https://gitlab.freedesktop.org/mesa/mesa/-/raw/$MESA_COMMIT/src/mesa/main/texcompress_etc.c"
  curl -sfL -o "$M/util/format/texcompress_etc_tmp.h" \
    "https://gitlab.freedesktop.org/mesa/mesa/-/raw/$MESA_COMMIT/src/util/format/texcompress_etc_tmp.h"
fi
python3 -I -c 'import sys; s = open(sys.argv[1]).read(); open(sys.argv[2], "w").write(s[s.index("struct etc2_block {"):s.index("static void\netc2_unpack_rgb8(")])' \
  "$M/texcompress_etc.c" "$M/mesa_etc_extract.h"
clang -O2 -w -I"$M" -c -o "$W/mesa_etc.o" "$R/tools/bench/bc_transcode_mesa_etc.c"
clang++ -std=c++20 -O2 -Wall -o "$W/vktest" "$R/tools/bench/bc_transcode_vk_test.cpp" "$W/mesa_etc.o" -lvulkan

export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json
while read -r name fmt width height; do
  if [ -n "${FILTER:-}" ] && ! [[ $name =~ $FILTER ]]; then
    continue
  fi
  case $fmt in
    bc4|bc4s|bc5|bc5s) shader=check_bc45 ;;
    *) shader=check_$fmt ;;
  esac
  start=$(date +%s%N)
  "$W/vktest" "$fmt" "$W/$shader.spv" "$W/fetch.spv" "$DATA/$name.bin" "$width" "$height" "$W/$name" | grep -v '^device:'
  echo "  (lavapipe run $(( ($(date +%s%N) - start) / 1000000 )) ms)"
  python3 -I "$R/tools/bench/etc2_check.py" "$fmt" "$W/$name" "$width" "$height"
  case $fmt in
    bc1|bc2|bc3|bc7)
      "$W/vktest" "$fmt" "$W/source_$fmt.spv" "$W/fetch.spv" "$DATA/$name.bin" "$width" "$height" \
        "$W/$name-source" source | grep -v '^device:' ;;
  esac
done < "$DATA/sets.txt"
