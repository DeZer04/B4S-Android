#!/usr/bin/env bash
# Presses pad buttons in a running b4s_gpu (BB_PAD_FILE): pad.sh <button>[+button...] [hold s=0.3]
# [repeat=1]. Button names: cross circle square triangle l1 r1 l2 r2 l3 r3 options touchpad
# up down left right, lx=/ly=/rx=/ry= (0..255) for the sticks.
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
G=/data/local/tmp/b4s/gate
BUTTONS=${1:?button}
HOLD=${2:-0.3}
REPEAT=${3:-1}
for _ in $(seq "$REPEAT"); do
  "$ADB" -s "$SERIAL" shell "echo '${BUTTONS//+/ }' > $G/pad.txt; sleep $HOLD; : > $G/pad.txt; sleep 0.3"
done
