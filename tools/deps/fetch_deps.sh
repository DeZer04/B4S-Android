#!/usr/bin/env bash
# B4S-Android: what the build needs that is not in git (.gitignore), at the versions the owner builds with,
# fetched from upstream. Run once after cloning (Git Bash on Windows, or Linux/WSL). A part that is already
# there at the right version is left alone; a part found at another version stops the script (move it away
# to fetch it again).
#
#   bash tools/deps/fetch_deps.sh [fex] [deps] [ext] [driver] [k11] [recomp] [framegen] [deflate]
#                                                                 (no argument: fex deps ext driver deflate)
#
#   fex     third_party/FEX: FEX-Emu tag FEX-2611.1 (4f9c1f1), with the 8 submodules FEXCore uses (shallow),
#           and patches/fex/*.patch applied (patches/fex/README.md; tools/fex/build_fexcore.sh applies them too)
#   deps    third_party/deps: Vulkan-Headers v1.4.367, VulkanMemoryAllocator v3.5.0, robin-map v1.4.1 (shallow
#           git checkouts), the Boost 1.88.0 headers (boost/ and LICENSE_1_0.txt of the release tarball) and
#           Snapdragon GSR 1's GLSL shader with its LICENSE (BSD-3-Clause, SnapdragonStudios/snapdragon-gsr
#           @ d926f07, two files from the commit, not the 213 MB repository; B4S_UPSCALE=gsr, vk_presenter.cpp)
#   ext     third_party/ext: the trees runtime/CMakeLists.txt takes from sibling folders on the owner's PC
#           (PCPORT_REPO, SDL3_SOURCE, ADRENOTOOLS_SOURCE); tools/app/build_apk.ps1 uses this folder when it
#           exists, tools/app/build_native_linux.sh with EXT=<this folder>:
#             Basara-4-Sumeragi-Native-PC   krixsan's PC port @ 9fa72fd (LibAtrac9; launcher/basara4_patches.py
#                                           and scripts/link_modules.py for tools/bbprobe)
#             SDL                           the SDL 3.4.4 release tarball
#             libadrenotools                bylaws/libadrenotools @ 8fae8ce, with lib/linkernsbypass
#   driver  third_party/drivers/vauzi-710-v4.6: the Turnip build the APK bundles (Vauzi-17/710 release 4.6, Mesa)
#   k11     third_party/drivers/k11mch1-turnip-v26-r8: the adb tests' fallback Turnip (tools/phone/run_gpu.sh k11)
#   recomp  build/librecomp/librecomp.so: the recompiled game code the APK bundles, from this repository's
#           release recomp-all6c (needs gh, logged in with access to the repository); build_apk.ps1 stages it
#   framegen third_party/ext/bloodframe: Bloodframe (ducvd89/bloodframe @ c290275, MIT; lsfg-vk 1.0 by
#           PancakeTAS via GameNative's Android fork) with the three submodules its library links: dxbc
#           (zlib; PancakeTAS/dxbc is gone, so from its copy GameNative/dxbc at the same commit), pe-parse
#           (MIT) and volk (MIT). Checked against the SHA-256 of the checked-out files. Source code only:
#           the frame generation shaders come from the player's own Lossless.dll at run time and are never
#           fetched or bundled (docs/research/frame-generation.md). Built by tools/framegen/build_bloodframe.sh.
#
# Downloads are checked against the SHA-256 of the owner's copies and kept in build/downloads.
# Needs git, curl, tar, unzip and sha256sum (all in Git for Windows). ROOT=<dir> puts everything under another
# tree (default: this repository).
set -euo pipefail
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
ROOT=${ROOT:-$REPO}
CACHE=$ROOT/build/downloads
mkdir -p "$CACHE"

stop() { echo "STOP: $*" >&2; exit 1; }

# download <file name> <url> <sha256>: into build/downloads, checked.
download() {
  local out=$CACHE/$1
  if [ ! -f "$out" ]; then
    echo "download $2"
    curl -fL --retry 3 --progress-bar -o "$out.part" "$2"
    mv "$out.part" "$out"
  fi
  echo "$3  $out" | sha256sum -c --quiet - || { rm -f "$out"; stop "$1: SHA-256 differs from $3 (removed; run again)"; }
}

# git_at <dir> <url> <tag or -> <commit> [submodule paths...]: a shallow checkout of <commit>, by its tag when it
# has one (so `git describe` names it), with the named submodules (their pinned commits, shallow).
git_at() {
  local dir=$1 url=$2 tag=$3 want=$4
  shift 4
  if [ -e "$dir" ]; then
    local have
    have=$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)
    [ "$have" = "$want" ] || stop "$dir is at ${have:-no git checkout}, expected $want (move it away to fetch it again)"
    echo "$dir: already at ${want:0:7}"
  else
    echo "fetch $url @ ${want:0:7}$([ "$tag" = - ] || echo " ($tag)")"
    rm -rf "$dir.part"
    mkdir -p "$dir.part"
    git -C "$dir.part" init -q
    git -C "$dir.part" config core.autocrlf false
    git -C "$dir.part" config core.longpaths true # Windows: the PC port has paths over 260 characters
    git -C "$dir.part" remote add origin "$url"
    if [ "$tag" != - ]; then
      git -C "$dir.part" fetch -q --depth 1 origin "refs/tags/$tag:refs/tags/$tag"
      git -C "$dir.part" -c advice.detachedHead=false checkout -q "$tag"
    else
      git -C "$dir.part" fetch -q --depth 1 origin "$want"
      git -C "$dir.part" -c advice.detachedHead=false checkout -q FETCH_HEAD
    fi
    [ "$(git -C "$dir.part" rev-parse HEAD)" = "$want" ] || stop "$url: fetched $(git -C "$dir.part" rev-parse HEAD), expected $want"
    mv "$dir.part" "$dir"
  fi
  if [ $# -gt 0 ]; then
    git -C "$dir" -c core.autocrlf=false -c core.longpaths=true submodule update -q --init --depth 1 -- "$@"
  fi
}

fex() {
  local dir=$ROOT/third_party/FEX
  git_at "$dir" https://github.com/FEX-Emu/FEX.git FEX-2611.1 4f9c1f1e36443d22d7655477e34f51b95b685bf1 \
    External/drm-headers External/fmt External/range-v3 External/rpmalloc External/unordered_dense \
    External/vixl External/xxhash Source/Common/cpp-optparse
  local p
  for p in "$REPO"/patches/fex/*.patch; do
    if git -C "$dir" apply --check "$p" 2>/dev/null; then
      git -C "$dir" apply "$p"
      echo "FEX: applied $(basename "$p")"
    elif git -C "$dir" apply --check -R "$p" 2>/dev/null; then
      echo "FEX: $(basename "$p") already applied"
    else
      stop "FEX: $(basename "$p") neither applies nor is applied (local changes in $dir?)"
    fi
  done
}

deps() {
  local d=$ROOT/third_party/deps
  git_at "$d/Vulkan-Headers" https://github.com/KhronosGroup/Vulkan-Headers.git v1.4.367 \
    9fbc2a782ee3f8a4db64e7d991e23da75e893f44
  git_at "$d/VulkanMemoryAllocator" https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git v3.5.0 \
    0f1a757da579831283413295cc7f3b47eb521c77
  git_at "$d/robin-map" https://github.com/Tessil/robin-map.git v1.4.1 bd14e6830a1474fed9d2d03f5c3b0683d818d540
  # Boost: the headers only (the renderer's Boost::headers, BOOST_ASIO_STANDALONE), as the release has them.
  if [ -e "$d/boost" ]; then
    grep -q '#define BOOST_VERSION 108800' "$d/boost/boost/version.hpp" 2>/dev/null ||
      stop "$d/boost is not Boost 1.88.0 (move it away to fetch it again)"
    echo "$d/boost: already 1.88.0"
  else
    download boost_1_88_0.tar.gz https://archives.boost.io/release/1.88.0/source/boost_1_88_0.tar.gz \
      3621533e820dcab1e8012afd583c0c73cf0f77694952b81352bf38c1488f9cb4
    echo "extract Boost 1.88.0 headers"
    rm -rf "$d/boost.part"
    mkdir -p "$d/boost.part"
    # The archive on stdin: GNU tar takes a "C:/..." file name for host:path.
    tar -xzf - -C "$d/boost.part" --strip-components=1 \
      boost_1_88_0/LICENSE_1_0.txt boost_1_88_0/boost < "$CACHE/boost_1_88_0.tar.gz"
    mv "$d/boost.part" "$d/boost"
  fi
  # Snapdragon Game Super Resolution 1 (spatial, one fragment pass; BSD-3-Clause): the presenter's optional
  # upscale/sharpen pass (B4S_UPSCALE=gsr; runtime/gpu/compat/sgsr_vulkan.cmake makes the Vulkan variant at
  # build time). Only the shader and the license, at the pinned commit, each checked by its SHA-256.
  local gsr=$d/snapdragon-gsr commit=d926f074bcb9d714e179f1ce0fcb9ee2eeb5074e
  local raw=https://raw.githubusercontent.com/SnapdragonStudios/snapdragon-gsr/$commit
  local shader=sgsr/v1/include/glsl/sgsr1_shader_mobile_edge_direction.frag
  download sgsr-${commit:0:7}-edge_direction.frag "$raw/$shader" \
    0863ca68eaf10909ae5cf8455fb077497f80437580aa8e291aaca7529061934d
  download sgsr-${commit:0:7}-LICENSE "$raw/LICENSE" bc496633d3db8c6ca1362216ec382d361b69c7d5518acd6bbfd91503febfb3ef
  mkdir -p "$gsr/$(dirname "$shader")"
  cp "$CACHE/sgsr-${commit:0:7}-edge_direction.frag" "$gsr/$shader"
  cp "$CACHE/sgsr-${commit:0:7}-LICENSE" "$gsr/LICENSE"
  echo "$gsr: Snapdragon GSR 1 shader @ ${commit:0:7}"
}

ext() {
  local e=$ROOT/third_party/ext
  git_at "$e/Basara-4-Sumeragi-Native-PC" https://github.com/krixsan/Basara-4-Sumeragi-Native-PC.git - \
    9fa72fd11fe5b99bf6b2f32dc0908310cdb678bf
  # SDL 3.4.4 as released (the owner's copy, from U3Wii-Android, also carries a Wii remote change in
  # src/joystick/hidapi/SDL_hidapi_wii.c that B4S does not use).
  if [ -e "$e/SDL" ]; then
    grep -q 'define SDL_MICRO_VERSION   4' "$e/SDL/include/SDL3/SDL_version.h" 2>/dev/null &&
      grep -q 'define SDL_MINOR_VERSION   4' "$e/SDL/include/SDL3/SDL_version.h" ||
      stop "$e/SDL is not SDL 3.4.4 (move it away to fetch it again)"
    echo "$e/SDL: already 3.4.4"
  else
    download SDL3-3.4.4.tar.gz https://github.com/libsdl-org/SDL/releases/download/release-3.4.4/SDL3-3.4.4.tar.gz \
      ee712dbe6a89bb140bbfc2ce72358fb5ee5cc2240abeabd54855012db30b3864
    echo "extract SDL 3.4.4"
    rm -rf "$e/SDL.part"
    mkdir -p "$e/SDL.part"
    tar -xzf - -C "$e/SDL.part" --strip-components=1 < "$CACHE/SDL3-3.4.4.tar.gz"
    mv "$e/SDL.part" "$e/SDL"
  fi
  git_at "$e/libadrenotools" https://github.com/bylaws/libadrenotools.git - \
    8fae8ce254dfc1344527e05301e43f37dea2df80 lib/linkernsbypass
}

# turnip <dir> <zip> <url> <zip sha256> <driver .so> <.so sha256>
turnip() {
  local dir=$ROOT/third_party/drivers/$1
  if [ -f "$dir/$5" ] && echo "$6  $dir/$5" | sha256sum -c --quiet - 2>/dev/null; then
    echo "$dir/$5: already there"
    return
  fi
  download "$2" "$3" "$4"
  mkdir -p "$dir"
  cp "$CACHE/$2" "$dir/$2"
  unzip -o -q -j "$dir/$2" "$5" -d "$dir"
  echo "$6  $dir/$5" | sha256sum -c --quiet - || stop "$dir/$5: SHA-256 differs from $6"
  echo "$dir/$5: extracted"
}

driver() {
  turnip vauzi-710-v4.6 Turnip-710-720-722-v4.6.zip \
    https://github.com/Vauzi-17/710/releases/download/4.6/Turnip-710-720-722-v4.6.zip \
    766a0a0993e8c5538d5267b017a0694672cbb6302879eb0a180d11dda7f11498 \
    libvulkan_freedreno.so 6fbfce0e086e5f0ba4e33bbf1d000a0f4abb9f308f80adb7a154c3cf644f6723
}

k11() {
  turnip k11mch1-turnip-v26-r8 Turnip_v26.0.0_R8.zip \
    https://github.com/K11MCH1/AdrenoToolsDrivers/releases/download/v26.0.0-rc08/Turnip_v26.0.0_R8.zip \
    e634db0f929e2205e95511c769071817d0390180ec72c8e690bc76375e813715 \
    vulkan.ad07xx.so fdd378520022f88b0363dd1f77f6989332730271712621523075fe4eb4de2a09
}

recomp() {
  local dir=$ROOT/build/librecomp sum=0a2bf57480be7df02ac18f69ded42eb8724e860f995f6891e3c123c1b8ee64cd
  if [ -f "$dir/librecomp.so" ] && echo "$sum  $dir/librecomp.so" | sha256sum -c --quiet - 2>/dev/null; then
    echo "$dir/librecomp.so: already there"
    return
  fi
  command -v gh > /dev/null || stop "recomp needs gh (GitHub CLI), logged in with access to PotatoRecomp/B4S-Android"
  mkdir -p "$dir"
  echo "download librecomp.so (release recomp-all6c, 112 MB)"
  gh release download recomp-all6c -R PotatoRecomp/B4S-Android -p librecomp.so -D "$dir" --clobber
  echo "$sum  $dir/librecomp.so" | sha256sum -c --quiet - || stop "$dir/librecomp.so: SHA-256 differs from $sum"
}

# tree_sha256 <git checkout>: SHA-256 over its checked-out regular files, submodules included ("<sha256> *<path>"
# per file, sorted by path, as `sha256sum -b` prints it on Linux and in Git for Windows alike). Symlinks and
# uninitialized submodules are left out (Windows checks symlinks out as plain files).
tree_sha256() {
  (cd "$1" && git ls-files -s -z --recurse-submodules | tr '\0' '\n' |
    awk '$1 ~ /^100(644|755)$/ {sub(/^[^\t]*\t/, ""); print}' | LC_ALL=C sort | tr '\n' '\0' |
    xargs -0 sha256sum -b | sha256sum | cut -c1-64)
}

framegen() {
  local dir=$ROOT/third_party/ext/bloodframe sum=014f8dee4d130e27005364ac3d9b7830fa1781f7a3e1160398bcd37306cd289f
  git_at "$dir" https://github.com/ducvd89/bloodframe.git - c29027555cfa8c9fc73c20f03816230becb9f469
  # The library's submodules at the commits Bloodframe pins (not toml11: the fork's config file, not built).
  # PancakeTAS/dxbc no longer exists; GameNative/dxbc has the pinned commit (78ab59a, zlib).
  git -C "$dir" submodule init -q -- thirdparty/dxbc thirdparty/pe-parse thirdparty/volk
  git -C "$dir" config submodule.thirdparty/dxbc.url https://github.com/GameNative/dxbc.git
  git -C "$dir" -c core.autocrlf=false -c core.longpaths=true \
    submodule update -q --depth 1 -- thirdparty/dxbc thirdparty/pe-parse thirdparty/volk
  local want sub
  for want in thirdparty/dxbc:78ab59a8aaeb43cd1b0a5e91ba86722433a10b78 \
    thirdparty/pe-parse:31ac5966503689d5693cd9fb520bd525a8710e17 thirdparty/volk:be3dbd49bf77052665e96b6c7484af855e7e5f67; do
    sub=$(git -C "$dir/${want%%:*}" rev-parse HEAD)
    [ "$sub" = "${want#*:}" ] || stop "$dir/${want%%:*} is at $sub, expected ${want#*:}"
  done
  local have
  have=$(tree_sha256 "$dir")
  [ "$have" = "$sum" ] || stop "$dir: files differ from the pinned tree (SHA-256 $have, expected $sum; local changes?)"
  echo "$dir: Bloodframe c290275 with dxbc, pe-parse, volk (tree SHA-256 ${sum:0:12}…)"
}

# --- deflate (PKGFAST, 2026-12-06) ------------------------------------------------------------------------------
# third_party/deps/libdeflate: libdeflate v1.25 (ebiggers/libdeflate @ c8c56a2, MIT), the fast whole-buffer zlib
# decoder the .pkg reader uses for its compressed 64 KiB blocks (runtime/b4s/pkgfs.c, B4S_PKG_INFLATE;
# runtime/b4s/pkgfs.cmake builds its decompression files; without it pkgfs.c uses zlib only). Checked against the
# SHA-256 of the checked-out files.
deflate() {
  local dir=$ROOT/third_party/deps/libdeflate sum=a1673a9dd69e8dfefbab622f280b7c432e5ac1ef842fc3dee1d5e2936571668c
  git_at "$dir" https://github.com/ebiggers/libdeflate.git v1.25 c8c56a20f8f621e6a966b716b31f1dedab6a41e3
  local have
  have=$(tree_sha256 "$dir")
  [ "$have" = "$sum" ] || stop "$dir: files differ from the pinned tree (SHA-256 $have, expected $sum; local changes?)"
  echo "$dir: libdeflate v1.25 (tree SHA-256 ${sum:0:12}…)"
}
# --- end deflate -------------------------------------------------------------------------------------------------

[ $# -gt 0 ] || set -- fex deps ext driver deflate
for part in "$@"; do
  case "$part" in
    fex|deps|ext|driver|k11|recomp|framegen|deflate) "$part" ;;
    *) stop "unknown part '$part' (fex deps ext driver k11 recomp framegen deflate)" ;;
  esac
done
echo "done: $*"
