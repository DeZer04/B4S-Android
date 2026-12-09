#!/usr/bin/env bash
# Menu measurement through the app: app_bench.sh's start (launcher autostart), the touchpad until the main
# menu (~116 draws at Kualitas, ~101 at Ringan: 95 or more), then MEASURE seconds there. Prints fps from the GPU stats lines and the last
# Frame stats / Submit / Present lines.  usage: SERIAL=<ip:port> menu_bench.sh <label> [measure=40] [KEY=VALUE...]
# The KEY=VALUE arguments become env.txt (with the pad file and GPU stats lines, as app_test.sh env does).
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:?serial}
A="$ADB -s $SERIAL"
B=$(cd "$(dirname "$0")/../.." && { pwd -W 2> /dev/null || pwd; }) # the repository (F:/... in Git Bash)
PKG=${PKG:-io.github.dezer04.b4s} # B4S Lite: PKG=io.github.dezer04.b4s.lite D=/sdcard/B4S-Lite
D=${D:-/sdcard/B4S}
LOG=$D/logs/game.log
LABEL=${1:?label}; shift
MEASURE=${1:-40}; shift || true
OUT=$B/build/phone-logs/$LABEL
mkdir -p "$OUT"

focused() { $A shell dumpsys window | grep -q "mCurrentFocus=.*$PKG/"; }
gpu_line() { $A shell "grep 'GPU stats' $LOG | tail -1"; }
pad() { $A shell "echo '${1//+/ }' > $D/pad.txt; sleep ${2:-0.7}; : > $D/pad.txt"; }
alive() { [ -n "$($A shell pidof $PKG:game | tr -d '\r')" ]; }
fail() {
  echo "STOP ($LABEL): $*"
  focused && $A exec-out screencap -p > "$OUT/fail.png"
  $A pull $LOG "$OUT/game.log" > /dev/null
  $A shell am force-stop $PKG
  exit 1
}

# Only from the home screen or our own app: anything else means the phone is in use.
cur=$($A shell dumpsys window | grep mCurrentFocus | tr -d '\r')
case "$cur" in
  *globallauncher*|*$PKG*) ;;
  *) echo "STOP ($LABEL): another app is in front: $cur"; exit 2 ;;
esac

{ printf 'BB_PAD_FILE=%s/pad.txt\nB4S_GPU_STATS=1\nBB_FRAME_STATS=1\n' $D; for kv in "$@"; do echo "$kv"; done; } \
  | $A shell "cat > $D/env.txt"
$A shell cat $D/env.txt > "$OUT/env.txt"
$A shell am force-stop $PKG
$A shell ": > $D/pad.txt"
echo "start ($LABEL): $(tr '\n' ' ' < "$OUT/env.txt" | tr -d '\r')"
$A shell "mv $LOG $D/logs/game-before-$LABEL.log 2>/dev/null"
$A shell am start -n $PKG/io.github.dezer04.b4s.LauncherActivity --ez autostart true > /dev/null
for _ in $(seq 120); do
  $A shell "grep -q 'op_01.mp4: start' $LOG 2>/dev/null" && break
  sleep 1
done
for _ in $(seq 10); do focused && break; sleep 2; done
focused || fail "the app is not in front"
sleep 10
ok=0
for _ in 1 2 3; do
  pad touchpad
  until=$((SECONDS + 40))
  while [ $SECONDS -lt $until ]; do
    gpu_line | awk '{exit !($5 >= 95)}' && { ok=1; break 2; }
    alive || fail "the game ended"
    sleep 1
  done
done
[ $ok = 1 ] || fail "no main menu"
echo "main menu; settling 10 s, measuring $MEASURE s"
sleep 10
first=$($A shell "wc -l < $LOG" | tr -d '\r')
sleep "$MEASURE"
focused && $A exec-out screencap -p > "$OUT/menu.png"
$A pull $LOG "$OUT/game.log" > /dev/null
[ "${KEEP:-0}" = 1 ] || $A shell am force-stop $PKG
tail -n +"$first" "$OUT/game.log" | awk '/^GPU stats/ {f += $3; d += $5; n++; if (!m || $3 < m) m = $3}
  END {if (n) printf "fps %.1f (lowest %.1f, draws %.0f/frame, %d samples)\n", f / n, m, d / n, n; else print "no samples"}' \
  | sed "s/^/$LABEL: /"
grep -m3 -E "VK_SUBOPTIMAL_KHR|presents (on|go)" "$OUT/game.log" | cut -c1-300
tail -n +"$first" "$OUT/game.log" | grep -E "^(Frame stats|Submit:|Present:)" | tail -n 3 | cut -c1-700
