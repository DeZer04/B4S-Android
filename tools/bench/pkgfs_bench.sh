#!/usr/bin/env bash
# B4S-Android: builds tools/bench/pkgfs_bench.c and compares the .pkg reader's loading settings on this PC
# (Linux or WSL; docs/research/pkg-fast-read.md). The player's own packages are read in place, never copied.
#
#   IDX=<game.idx> BASE=<base.pkg> UPDATE=<update.pkg> [FOLDER=<extracted game folder>] tools/bench/pkgfs_bench.sh [arms...]
#
# game.idx comes from `PkgTest index` (tools/app/pkgtest). Arms (default: all): base libdeflate pool readahead
# ram little all disk evict folder; each runs the scenes of tools/bench/pkgfs_scenes.txt twice from memory (MODE=mem, the CPU
# cost alone) and twice from the files (MODE=file), or as MODES says. OUT=<dir> keeps the binaries and logs
# (default /tmp/pkgfs_bench). THINK=<ms per MB>: the loader's own work between reads (pkgfs_bench --think).
# libdeflate: tools/deps/fetch_deps.sh deflate.
set -euo pipefail
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
: "${IDX:?IDX=<game.idx>}" "${BASE:?BASE=<base.pkg>}" "${UPDATE:?UPDATE=<update.pkg>}"
OUT=${OUT:-/tmp/pkgfs_bench}
MODES=${MODES:-mem file}
SCENES=${SCENES:-$REPO/tools/bench/pkgfs_scenes.txt}
LD=$REPO/third_party/deps/libdeflate
mkdir -p "$OUT"

# libdeflate's decompression files, as runtime/b4s/pkgfs.cmake builds them
i=0
rm -f "$OUT"/ld_*.o
for f in deflate_decompress zlib_decompress adler32 crc32 utils x86/cpu_features arm/cpu_features; do
  i=$((i + 1))
  cc -O2 -w -c -I "$LD" "$LD/lib/$f.c" -o "$OUT/ld_$i.o"
done
rm -f "$OUT/libdeflate_dec.a" && ar rcs "$OUT/libdeflate_dec.a" "$OUT"/ld_*.o
cc -O2 -Wall -Wextra -Wno-unused-function -DB4S_HAVE_LIBDEFLATE -I "$REPO/runtime/b4s" -I "$LD" \
  "$REPO/tools/bench/pkgfs_bench.c" "$OUT/libdeflate_dec.a" -lz -lpthread -o "$OUT/pkgfs_bench"

run() { # run <arm> <mode> [env...]
  local arm=$1 mode=$2
  shift 2
  local extra=()
  [ "$mode" = mem ] && extra+=(--mem)
  echo "== $arm ($mode)"
  env -u B4S_PKG_INFLATE -u B4S_PKG_THREADS -u B4S_PKG_RAM_CACHE_MB -u B4S_PKG_READAHEAD_KB -u B4S_PKG_DISK_CACHE \
    "$@" "$OUT/pkgfs_bench" "$IDX" "$BASE" "$UPDATE" "$SCENES" --repeat 2 --think "${THINK:-0}" "${extra[@]}" 2>&1 |
    tee "$OUT/$arm-$mode.log" | grep -E '^(RESULT|CONFIG|\(memory|  )' | sed 's/^/  /'
}

ARMS=${*:-base libdeflate pool readahead ram little all disk evict folder}
for arm in $ARMS; do
  for mode in $MODES; do
    case $arm in
      base) run base "$mode" B4S_PKG_INFLATE=zlib ;;
      libdeflate) run libdeflate "$mode" B4S_PKG_INFLATE=libdeflate ;;
      pool) run pool "$mode" B4S_PKG_THREADS=3 B4S_PKG_THREADS_CORES=any ;;
      readahead) run readahead "$mode" B4S_PKG_THREADS=1 B4S_PKG_THREADS_CORES=any B4S_PKG_READAHEAD_KB=2048 ;;
      ram) run ram "$mode" B4S_PKG_RAM_CACHE_MB=64 ;;
      little) run little "$mode" B4S_PKG_THREADS=2 B4S_PKG_READAHEAD_KB=2048 B4S_PKG_RAM_CACHE_MB=64 ;;
      evict)
        # a disk cache smaller than the scenes: least recently used blocks punched out while it fills
        rm -rf "$OUT/diskcache-small"
        run evict "$mode" B4S_PKG_DISK_CACHE="$OUT/diskcache-small" B4S_PKG_DISK_CACHE_MB=200 ;;
      all) run all "$mode" B4S_PKG_THREADS=3 B4S_PKG_THREADS_CORES=any B4S_PKG_READAHEAD_KB=2048 B4S_PKG_RAM_CACHE_MB=64 ;;
      disk)
        # the first round fills the disk cache (in $OUT, a local disk), the second reads from it
        rm -rf "$OUT/diskcache"
        run disk "$mode" B4S_PKG_DISK_CACHE="$OUT/diskcache" B4S_PKG_DISK_CACHE_MB=2048 ;;
      folder)
        if [ -n "${FOLDER:-}" ] && [ "$mode" = file ]; then
          echo "== folder (extracted game, pread)"
          "$OUT/pkgfs_bench" "$IDX" "$BASE" "$UPDATE" "$SCENES" --repeat 2 --think "${THINK:-0}" --folder "$FOLDER" 2>&1 |
            tee "$OUT/folder.log" | grep -E '^(RESULT|CONFIG|  )' | sed 's/^/  /'
        fi ;;
      *) echo "unknown arm $arm" ;;
    esac
  done
done
