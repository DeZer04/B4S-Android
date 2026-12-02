#!/usr/bin/env bash
# Battle benchmark with another b4s_gpu build under its own name (BIN, default b4s_gpu_ab), so the adb
# tests' own /data/local/tmp/b4s/gate/b4s_gpu stays as it is (written 2026-11-30, not run yet).
# Runs a copy of bench_battle.sh whose pkill/pidof lines name $BIN; run_gpu.sh already pushes
# build/runtime-android/$BIN.stripped as $BIN. PATCHES, EXTRA_ENV, PROFILE, COOL pass through.
#   tools/phone/bench_ab.sh <label> [measure seconds]
#   e.g. EXTRA_ENV="B4S_FAST_COPY=1" tools/phone/bench_ab.sh fastcopy 30
set -euo pipefail
B=F:/basara_work/B4S-Android
export BIN=${BIN:-b4s_gpu_ab}
[ -f "$B/build/runtime-android/$BIN.stripped" ] || { echo "no build/runtime-android/$BIN.stripped"; exit 1; }
copy="$B/build/bench_ab_$BIN.sh"
sed -e "s/pkill -x b4s_gpu;/pkill -x $BIN;/g" -e "s/pidof b4s_gpu /pidof $BIN /g" \
  "$B/tools/phone/bench_battle.sh" > "$copy"
grep -q "pkill -x $BIN;" "$copy" || { echo "bench_battle.sh changed: the pkill lines were not found"; exit 1; }
bash "$copy" "$@"
