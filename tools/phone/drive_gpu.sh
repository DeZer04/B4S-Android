#!/usr/bin/env bash
# Runs tools/phone/run_gpu.sh and drives it from the PC: presses a button every few seconds
# (BB_PAD_FILE) and saves a frame every few seconds (BB_FINAL_DUMP_TRIGGER), then pulls the
# frames to build/dumps-<time>/ and prints how much of each is not black.
#   usage: tools/phone/drive_gpu.sh [seconds=120] [button=cross] [press from second=25]
#          [press every=3] [dump every=8]   (EXTRA_ENV passes through to run_gpu.sh)
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
DURATION=${1:-120}
BUTTON=${2:-cross}
PRESS_FROM=${3:-25}
PRESS_EVERY=${4:-3}
DUMP_EVERY=${5:-8}
B=F:/basara_work/B4S-Android
G=/data/local/tmp/b4s/gate
A="$ADB -s $SERIAL"

$A shell "pkill -x b4s_gpu; rm -f $G/dumps/* $G/dump.trigger; : > $G/pad.txt"
bash "$B/tools/phone/run_gpu.sh" "$SERIAL" "$DURATION" > "$B/build/drive-run.out" 2>&1 &
RUN=$!
START=$SECONDS
while kill -0 $RUN 2>/dev/null; do
  T=$((SECONDS - START))
  if [ "$BUTTON" != none ] && [ $T -ge "$PRESS_FROM" ] && [ $((T % PRESS_EVERY)) -eq 0 ]; then
    $A shell "echo $BUTTON > $G/pad.txt; sleep 0.4; : > $G/pad.txt"
  fi
  if [ "$DUMP_EVERY" -gt 0 ] && [ $((T % DUMP_EVERY)) -eq 0 ] && [ $T -gt 0 ]; then
    $A shell touch $G/dump.trigger
  fi
  sleep 1
done
wait $RUN
LOG=$(ls -t "$B"/build/gpu-2026*.log | head -1)
echo "log: $LOG"
OUT=$B/build/dumps-$(date +%H%M%S)
mkdir -p "$OUT"
$A pull "$G/dumps/." "$OUT" | tail -1
grep "Dump:" "$LOG" | awk '{printf "%s ", $1}'; echo
python -I -c "
import glob, os, sys
for f in sorted(glob.glob(os.path.join(sys.argv[1], '*.raw'))):
    d = open(f, 'rb').read()
    s = [d[i * 4:i * 4 + 3] for i in range(0, len(d) // 4, 997)]
    lit = sum(1 for p in s if any(p))
    print(os.path.basename(f)[:4], 'not black %4d/%d' % (lit, len(s)))
" "$OUT"
echo "frames: $OUT"
