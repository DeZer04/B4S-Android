#!/usr/bin/env bash
# Phase 3 renderer test on the phone: the game under FEX with the real (shadPS4-based) renderer,
# headless: offscreen images instead of a window, Turnip loaded through its HAL entry. Frames are
# saved on request: `adb shell touch /data/local/tmp/b4s/gate/dump.trigger` dumps the next
# presented frame to dumps/ (raw BGRA; tools/phone/raw2png.py converts it). Log lines carry the
# seconds since the start (PC side). Buttons: write names to pad.txt (BB_PAD_FILE, e.g. "cross";
# an empty file releases them). EXTRA_ENV adds variables to the run.
#   usage: tools/phone/run_gpu.sh [adb serial] [timeout seconds] [driver dir: vauzi|k11]
set -euo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${1:-6018c441}
S="-s $SERIAL"
TIMEOUT=${2:-120}
DRIVER_DIR=${3:-vauzi}
B=F:/basara_work/B4S-Android
OUT=$B/build/out
DIR=/data/local/tmp/b4s/gate
case $DRIVER_DIR in
  vauzi) DRIVER=/data/local/tmp/b4s/vauzi/libvulkan_freedreno.so ;;
  k11) DRIVER=/data/local/tmp/b4s/k11/vulkan.ad07xx.so ;;
  *) echo "unknown driver $DRIVER_DIR"; exit 1 ;;
esac

"$ADB" $S shell mkdir -p "$DIR/user" "$DIR/dumps"
BIN=${BIN:-b4s_gpu} # b4s_headless: the fake GPU (CPU side only)
"$ADB" $S push "$B/build/runtime-android/$BIN.stripped" "$DIR/$BIN" | tail -1
"$ADB" $S push "$OUT/boot-linked.bin" "$OUT/import_names.txt" "$B/tools/phone/content-nodlc.bin" "$DIR/" | tail -1
"$ADB" $S shell chmod 755 "$DIR/$BIN"
# PATCHES=<patches.bin> (tools/bbprobe/make_patches.py): game patches, e.g. the render resolution.
PATCH_ARG=
if [ -n "${PATCHES:-}" ]; then
  "$ADB" $S push "$PATCHES" "$DIR/patches.bin" | tail -1
  PATCH_ARG="--patches patches.bin"
fi

LOG=$B/build/gpu-$(date +%Y%m%d-%H%M%S).log
echo "running (timeout ${TIMEOUT}s, driver $DRIVER), log: $LOG"
"$ADB" $S shell "cd $DIR && B4S_HEADLESS=1 B4S_VK_DRIVER=$DRIVER BB_UPSCALER=none \
  BB_FINAL_DUMP_TRIGGER=$DIR/dump.trigger BB_DUMP_DIR=$DIR/dumps BB_PAD_FILE=$DIR/pad.txt ${EXTRA_ENV:-} \
  ./$BIN boot-linked.bin --app0 /sdcard/B4S/CUSA01159 --user $DIR/user \
  --import-names import_names.txt --content-profile content-nodlc.bin $PATCH_ARG --timeout $TIMEOUT; echo exit=\$?" 2>&1 \
  | python -u -c "import sys, time
t0 = time.time()
for line in sys.stdin: print(f'{time.time() - t0:7.2f} {line}', end='', flush=True)" > "$LOG"
tail -60 "$LOG"
