#!/usr/bin/env bash
# Several app_bench.sh runs in a row (A/B arms): one env.txt per arm, then a short summary block each.
#   tools/phone/app_bench_arms.sh <COOL celsius, 0 = no wait> <label>[=<"KEY=V KEY=V">] ...
# e.g. app_bench_arms.sh 0 ab-top200="B4S_RECOMP=/sdcard/B4S/boot/recomp.so B4S_RECOMP_FUNCS=..." ab-fex
# Every arm also gets BB_FRAME_STATS=1. Labels become build/phone-logs/<date>-<label>.
# An APK that carries librecomp.so runs it by default: a FEX-only arm needs B4S_RECOMP=none.
export SERIAL=${SERIAL:-6018c441} MSYS_NO_PATHCONV=1
cd "$(dirname "$0")/../.." || exit 1
DAY=$(date +%Y%m%d)
COOL_C=$1; shift
for arm in "$@"; do
  label=${arm%%=*}; env=${arm#*=}
  [ "$env" = "$arm" ] && env=""
  # shellcheck disable=SC2086
  bash tools/phone/app_test.sh env BB_FRAME_STATS=1 $env > /dev/null
  echo "=== $label ($env)"
  COOL=$COOL_C bash tools/phone/app_bench.sh "$DAY-$label" 60 2>&1 \
    | grep -E "^(start|STOP|$DAY)|all threads|Frame stats" | cut -c1-330
  O=build/phone-logs/$DAY-$label
  grep -E "SDLThread|GpuComm|VkRecorder" "$O/threads.txt" 2>/dev/null | head -3
  grep -E "GPU label waits:|recomp: in 10 s" "$O/game.log" 2>/dev/null | tail -2 | cut -c1-260
done
bash tools/phone/app_test.sh env BB_FRAME_STATS=1 > /dev/null
echo "env.txt reset"
