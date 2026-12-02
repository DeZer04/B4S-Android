#!/usr/bin/env bash
# Copies the boot files the APK bundles into app/src/main/assets/boot (BootFiles.installBundled puts them in
# /sdcard/B4S/boot), then checks they hold no game data (check_bundled.py against the PC's game copy):
#   build/out/import_names.txt   tools/bbprobe/gen_import_names.py: "NID library symbol" (SDK names, NID hashes)
#   tools/phone/content-nodlc.bin  the content profile without add-ons (ours)
#   build/out/patches-*.bin      tools/bbprobe/make_patches.py: our replacement bytes at image offsets
# boot-linked.bin is never bundled: the app makes it from the player's game (BootLinker).
#
#   tools/app/boottest/sync_assets.sh [game dir for the check]
set -euo pipefail
export MSYS_NO_PATHCONV=1
B=F:/basara_work/B4S-Android
GAME=${1:-F:/PS4/CUSA01159/uroot}
A=$B/app/src/main/assets/boot
mkdir -p "$A"
rm -f "$A"/*
cp "$B/build/out/import_names.txt" "$B/tools/phone/content-nodlc.bin" "$B"/build/out/patches-*.bin "$A/"
if ! python -I "$B/tools/app/boottest/check_bundled.py" "$GAME" "$A"; then
  rm -f "$A"/*
  echo "sync_assets: check failed, assets/boot emptied"
  exit 1
fi
echo "assets/boot: $(ls "$A" | wc -l) files, $(cat "$A"/* | wc -c) bytes"
