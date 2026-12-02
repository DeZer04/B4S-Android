#!/usr/bin/env bash
# Copies the extracted game (v1.02 merged, F:\PS4\CUSA01159\uroot, ~28 GB) to the phone's
# shared storage, where the headless gate binary reads it as /app0. USB is much faster than
# wireless adb. Re-running skips nothing: adb push copies every file again.
#   usage: tools/phone/push_game.sh [adb serial]
set -euo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${1:-}
S=${SERIAL:+-s $SERIAL}
GAME=F:/PS4/CUSA01159/uroot
DEST=/sdcard/B4S/CUSA01159

free_kb=$("$ADB" $S shell df -k /sdcard | awk 'NR==2 {print $4}')
echo "phone free: $((free_kb / 1024 / 1024)) GB; game ~28 GB"
"$ADB" $S shell mkdir -p "$DEST"
for entry in eboot.bin sce_discmap.plt sce_discmap_patch.plt sce_module sce_sys ps4_contents nativePS4; do
  echo "== $entry"
  "$ADB" $S push "$GAME/$entry" "$DEST/" | tail -1
done
"$ADB" $S shell du -sh "$DEST"
