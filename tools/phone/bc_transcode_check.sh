#!/usr/bin/env bash
# B4S, 2026-12-08 (docs/research/mali-bc-transcode-2026-12-08.md section 6): the BC -> EAC/ETC2 transcode on the
# Poco X6 (Adreno 710, Turnip), which samples BC, EAC and ETC2 in hardware: B4S_BC_TRANSCODE forced on must give
# the picture of the BC run. Three battle_bench.sh runs of the same Osaka route:
#   <label>-off  B4S_BC_TRANSCODE=off                        (the reference)
#   <label>-all  B4S_BC_TRANSCODE=all                        (every BC4/BC5 -> EAC, BC1/BC2/BC3/BC7 -> ETC2)
#   <label>-low  B4S_BC_TRANSCODE=all B4S_TEX_MEM=low        (transcoded and reduced together, more promotions)
# then a summary: the start and 10-s transcode lines, promotions, view or upload errors, fps, and how far the
# screenshots of each run are from the reference's (the battle moves, so only menu.png and prep.png are close).
#   PHONE_OK=1 [SERIAL=<serial or ip:port>] [APK=<apk>] [COOL=40] bash tools/phone/bc_transcode_check.sh [label]
# Only with the owner's go-ahead (PHONE_OK=1): the bench force-stops the game. It installs APK (default
# build/apk-test/b4s-0.1.3-dev47-bc48.apk) when the phone's libmain differs, and leaves env.txt on the defaults.
set -uo pipefail
export MSYS_NO_PATHCONV=1
if [ "${PHONE_OK:-0}" != 1 ]; then
  echo "bc_transcode_check: set PHONE_OK=1 once the owner has said the phone is free (the bench force-stops the game)"
  exit 2
fi
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
A="$ADB -s $SERIAL"
B=$(cd "$(dirname "$0")/../.." && { pwd -W 2> /dev/null || pwd; })
APK=${APK:-$B/build/apk-test/b4s-0.1.3-dev47-bc48.apk}
LABEL=${1:-bc48}
PKG=${PKG:-io.github.dezer04.b4s} # B4S Lite: PKG=io.github.dezer04.b4s.lite
MEASURE=${MEASURE:-90}

want=$(python -I -c "import zipfile, hashlib, sys; print(hashlib.md5(zipfile.ZipFile(sys.argv[1]).read('lib/arm64-v8a/libmain.so')).hexdigest())" "$APK")
path=$($A shell pm path $PKG | head -1 | tr -d '\r' | sed 's/package://; s#/base.apk##')
have=$($A shell md5sum "$path/lib/arm64/libmain.so" 2> /dev/null | cut -d' ' -f1)
if [ "$have" != "$want" ]; then
  echo "installing $(basename "$APK") (libmain $want; the phone has ${have:-none})"
  $A install -r --no-streaming "$APK" | tail -1
fi

run() { # <arm> <KEY=VALUE...>
  local arm=$1
  shift
  COOL=${COOL:-40} SERIAL=$SERIAL bash "$B/tools/phone/battle_bench.sh" "$LABEL-$arm" "$MEASURE" \
    B4S_GPU_STATS=1 BB_FRAME_STATS=1 "$@" > "$B/build/phone-logs/$LABEL-$arm.out" 2>&1
  echo "$arm: $(grep -E '^[0-9a-z-]+: fps' "$B/build/phone-logs/$LABEL-$arm.out" | head -1 | cut -c1-160)"
}
run off B4S_BC_TRANSCODE=off
run all B4S_BC_TRANSCODE=all
run low B4S_BC_TRANSCODE=all B4S_TEX_MEM=low
$A shell "echo '# default settings' > /sdcard/B4S/env.txt"

for arm in off all low; do
  L=$B/build/phone-logs/$LABEL-$arm
  echo "== $arm"
  grep -m2 -E "^Texture (memory|transcode): " "$L/game.log" | cut -c1-260
  grep -E "^Texture transcode \(" "$L/game.log" | tail -1 | cut -c1-260
  grep -m1 -E "^Memory: " "$L/game.log" > /dev/null && grep -E "^Memory: " "$L/game.log" | tail -1 | cut -c1-170
  echo "  promotions: $(grep -c 'back to its BC format' "$L/game.log"); transcode pipelines: $(grep -c 'Creating transcode pipeline' "$L/game.log")"
  echo "  errors: $(grep -cE 'ImageView: .* asked for as|TranscodeImage:|Failed to create image view|has no Vulkan image|not read back' "$L/game.log")"
  grep -E 'ImageView: .* asked for as|TranscodeImage:|Failed to create image view' "$L/game.log" | head -5
done
python -I - "$B/build/phone-logs/$LABEL" << 'PY'
import sys
import numpy as np
from PIL import Image
base = sys.argv[1]
for arm in ('all', 'low'):
    for shot in ('menu.png', 'prep.png', 'battle.png'):
        try:
            a = np.asarray(Image.open('%s-off/%s' % (base, shot)).convert('RGB'), dtype=np.float64)
            b = np.asarray(Image.open('%s-%s/%s' % (base, arm, shot)).convert('RGB'), dtype=np.float64)
        except OSError:
            continue
        if a.shape != b.shape:
            print('%s %s: sizes differ' % (arm, shot))
            continue
        mse = ((a - b) ** 2).mean()
        psnr = 99.0 if mse == 0 else 10 * np.log10(255.0 ** 2 / mse)
        print('%s %s against off: PSNR %.1f dB, %.2f%% of pixels differ by more than 24' %
              (arm, shot, psnr, 100.0 * (np.abs(a - b).max(axis=2) > 24).mean()))
PY
echo "screenshots: build/phone-logs/$LABEL-{off,all,low}/{menu,prep,battle}.png (look at them side by side)"
