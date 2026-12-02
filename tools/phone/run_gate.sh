#!/usr/bin/env bash
# Phase 1 gate on the phone: boots the game's x86-64 code under FEX (headless GPU, null audio)
# until its first command submission. Needs the game on the phone (push_game.sh) and the boot
# files from tools/bbprobe/build_boot.py + gen_import_names.py in build/out.
#   usage: tools/phone/run_gate.sh [adb serial] [timeout seconds]
set -euo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${1:-}
S=${SERIAL:+-s $SERIAL}
TIMEOUT=${2:-300}
B=F:/basara_work/B4S-Android
OUT=$B/build/out
DIR=/data/local/tmp/b4s/gate

"$ADB" $S shell mkdir -p "$DIR/user"
"$ADB" $S push "$B/build/runtime-android/b4s_headless.stripped" "$DIR/b4s_headless" | tail -1
"$ADB" $S push "$OUT/boot-linked.bin" "$OUT/import_names.txt" "$DIR/" | tail -1
"$ADB" $S push "F:/basara_work/Basara4_PC_release_v2.1.2/Basara4_Sumeragi_PC_v2.1.2/content.bin" "$DIR/" | tail -1
"$ADB" $S shell chmod 755 "$DIR/b4s_headless"

LOG=$B/build/gate-$(date +%Y%m%d-%H%M%S).log
echo "running (timeout ${TIMEOUT}s), log: $LOG"
"$ADB" $S shell "cd $DIR && ./b4s_headless boot-linked.bin --app0 /sdcard/B4S/CUSA01159 --user $DIR/user \
  --import-names import_names.txt --content-profile content.bin --timeout $TIMEOUT; echo exit=\$?" 2>&1 | tee "$LOG" | tail -40
