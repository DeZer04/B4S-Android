#!/usr/bin/env bash
# Static recompilation on the phone (phase R2; docs/research/recomp-bridge.md "Phone test plan"). Written
# 2026-12-02 by the bridge agent without phone access: not run yet. Uses the app (APK with the bridge in
# libmain.so) through tools/phone/app_test.sh and app_bench.sh.
#
#   tools/recomp/phone_recomp_test.sh push <recomp.so> [funcs.txt]   module (and entry list) to /sdcard/B4S/boot/
#   tools/recomp/phone_recomp_test.sh smoke [seconds=90]             start with the module, check the bridge's log lines
#   tools/recomp/phone_recomp_test.sh ab <label> [seconds=60]        battle bench without, then with the module
#   tools/recomp/phone_recomp_test.sh profile <label> [seconds=60]   with the module and B4S_JIT_PROFILE=1000
#   tools/recomp/phone_recomp_test.sh log                            the bridge's lines from the last game.log
#
# The module comes from tools/recomp/build_module.sh (on rn4qsla: ~/ag/recomp/bridge/<set>/recomp.so). It is
# derived from the game: it goes to the phone's shared storage only, never into the APK or the repo. The app
# copies it into its own files before loading it (/sdcard is mounted noexec).
# funcs.txt: the image offsets whose entries are patched (hex, one per line, '#' comments); without it every
# function of the module is entered from FEX (B4S_RECOMP_FUNCS=all). "none" loads the module but patches
# nothing (the cost of loading alone).
# SERIAL as in app_test.sh (default 6018c441). Extra env.txt lines for every arm: EXTRA_ENV="K=V K=V".
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
A="$ADB -s $SERIAL"
B=F:/basara_work/B4S-Android
D=/sdcard/B4S
MOD=$D/boot/recomp.so
FUNCS=$D/boot/recomp-funcs.txt
LOG=$D/logs/game.log
read -r -a EXTRA <<< "${EXTRA_ENV:-}"

recomp_env() { # the env.txt lines of the "with module" arm
  local funcs=all
  $A shell "test -f $FUNCS" && funcs=$FUNCS
  echo "B4S_RECOMP=$MOD" "B4S_RECOMP_FUNCS=$funcs" "B4S_RECOMP_STATS=1"
}

bridge_lines() {
  $A shell "grep -E 'recomp|FATAL|STOP' $LOG" | tail -n "${1:-40}"
}

check_log() { # the module was loaded and entered; nothing fatal
  local log
  log=$($A shell "cat $LOG")
  echo "$log" | grep -E '\[recomp  \]|recomp:' | head -n 12
  local ok=1
  echo "$log" | grep -qE 'recomp: .*contract ABI [0-9]+( \(x87 state copied\))?, [0-9]+ functions' || { echo "CHECK: the module was not loaded"; ok=0; }
  echo "$log" | grep -q 'recomp: [0-9]* of [0-9]* entries patched' || { echo "CHECK: no patch summary"; ok=0; }
  echo "$log" | grep -q 'recomp: in 10 s: [1-9][0-9]* entries from FEX' || { echo "CHECK: no native entries reported yet"; ok=0; }
  if echo "$log" | grep -E 'recomp: (cannot|.*not used|escape at)|FATAL|STOP:'; then
    echo "CHECK: errors above"
    ok=0
  fi
  echo "$log" | grep -E 'recomp: [0-9]* functions differ|unaligned guest memory accesses' | head -n 4
  [ $ok = 1 ] && echo "smoke: passed" || echo "smoke: FAILED"
}

case "${1:-}" in
push)
  so=${2:?recomp.so}
  $A push "$so" $MOD
  if [ -n "${3:-}" ]; then $A push "$3" $FUNCS; else $A shell "rm -f $FUNCS"; fi
  $A shell "ls -l $D/boot/recomp*"
  ;;
smoke)
  # shellcheck disable=SC2046
  bash "$B/tools/phone/app_test.sh" env $(recomp_env) "${EXTRA[@]}"
  bash "$B/tools/phone/app_test.sh" stop
  bash "$B/tools/phone/app_test.sh" start
  sleep "${2:-90}"
  check_log
  ;;
ab)
  label=${2:?label}
  seconds=${3:-60}
  bash "$B/tools/phone/app_test.sh" env "${EXTRA[@]}"
  bash "$B/tools/phone/app_bench.sh" "$label-fex" "$seconds"
  # shellcheck disable=SC2046
  bash "$B/tools/phone/app_test.sh" env $(recomp_env) "${EXTRA[@]}"
  bash "$B/tools/phone/app_bench.sh" "$label-recomp" "$seconds"
  for arm in fex recomp; do
    echo "== $arm"
    grep -hE 'fps|recomp: in 10 s' "$B/build/phone-logs/$label-$arm/game.log" 2>/dev/null | tail -n 6
  done
  ;;
profile)
  label=${2:?label}
  # shellcheck disable=SC2046
  bash "$B/tools/phone/app_test.sh" env $(recomp_env) B4S_JIT_PROFILE=1000 "${EXTRA[@]}"
  bash "$B/tools/phone/app_bench.sh" "$label-recomp-prof" "${3:-60}"
  $A pull "$($A shell "ls -t $D/logs/jitprof-*.txt" | head -n 1 | tr -d '\r')" "$B/build/phone-logs/$label-recomp-prof/" &&
    echo "read with: python -I tools/phone/jit_profile.py build/phone-logs/$label-recomp-prof/jitprof-*.txt" \
      "(native time: the \"[host] N recomp 0x<offset>\" rows)"
  ;;
log) bridge_lines 60 ;;
*) sed -n '2,20p' "$0"; exit 1 ;;
esac
