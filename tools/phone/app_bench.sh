#!/usr/bin/env bash
# Battle benchmark through the app: bench_battle.sh's route (Free Battle, first character, Osaka) driven
# with BB_PAD_FILE presses, for the APK instead of the adb binary. Set the env.txt arm first
# (app_test.sh env ...); this force-stops the app, starts it (launcher autostart with its saved
# resolution choice; PATCH=<file> goes in the "scene views" slot as `app_test.sh start` does), walks to
# the battle and measures MEASURE seconds: fps from the GPU stats lines in game.log, the big-core cap and
# board temperature, and on which cores the busiest threads ran (from /proc/<pid>/task/*/stat).
#   usage: SERIAL=<ip:port> tools/phone/app_bench.sh <label> [measure seconds=60]
# PROFILE=1 adds simpleperf -e cpu-clock:u over 20 s of the measurement; KEEP=1 leaves the game running.
# SYSSTAT=1 samples the whole phone every 2 s (tools/phone/sysstat_phone.sh; report in <label>/sysstat-summary.txt).
# COOL=<celsius> (default 40, 0 = no wait) waits for the board before starting. The run's game.log,
# thread table and thermal samples go to build/phone-logs/<label>/.
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
A="$ADB -s $SERIAL"
B=F:/basara_work/B4S-Android
PKG=${PKG:-io.github.dezer04.b4s} # B4S Lite: PKG=io.github.dezer04.b4s.lite D=/sdcard/B4S-Lite
D=${D:-/sdcard/B4S}
LOG=$D/logs/game.log
LABEL=${1:?label}
MEASURE=${2:-60}
OUT=$B/build/phone-logs/$LABEL
mkdir -p "$OUT"

board_temp() {
  $A shell 'for z in /sys/class/thermal/thermal_zone*; do case $(cat $z/type) in xo-therm|battery) echo "$(cat $z/type) $(cat $z/temp)";; esac; done' \
    | awk '$1 == "xo-therm" {x = $2} $1 == "battery" {b = $2} END {t = x ? x : b; printf "%d\n", (t > 1000 ? t / 1000 : t)}'
}
focused() { $A shell dumpsys window | grep -q "mCurrentFocus=.*$PKG/"; }
gpu_line() { $A shell "grep 'GPU stats' $LOG | tail -1"; }
pad() { $A shell "echo '${1//+/ }' > $D/pad.txt; sleep ${2:-0.7}; : > $D/pad.txt"; }
fail() {
  echo "STOP ($LABEL): $*"
  focused && $A exec-out screencap -p > "$OUT/fail.png"
  $A pull $LOG "$OUT/game.log" > /dev/null
  exit 1
}
alive() { [ -n "$($A shell pidof $PKG:game | tr -d '\r')" ]; }
# Waits until the newest GPU stats line shows at least $1 draws per frame ($2 seconds at most).
wait_draws() {
  local until=$((SECONDS + $2))
  while [ $SECONDS -lt $until ]; do
    gpu_line | awk -v n="$1" '{exit !($5 >= n)}' && return 0
    alive || fail "the game ended"
    sleep 1
  done
  fail "no screen with $1+ draws after $2 s"
}
# Presses $1 until a screen with $2+ draws shows up: $3 tries, $4 seconds each.
press_until() {
  for _ in $(seq "$3"); do
    pad "$1"
    local until=$((SECONDS + $4))
    while [ $SECONDS -lt $until ]; do
      gpu_line | awk -v n="$2" '{exit !($5 >= n)}' && return 0
      alive || fail "the game ended"
      sleep 1
    done
  done
  fail "no screen with $2+ draws after pressing $1 $3 times"
}

$A shell am force-stop $PKG
$A shell ": > $D/pad.txt"
COOL=${COOL:-40}
if [ "$COOL" != 0 ]; then
  for _ in $(seq 60); do # 10 minutes at most
    t=$(board_temp)
    [ "$t" -lt "$COOL" ] && break
    echo "cooling down: board at $t C (waiting for < $COOL C)"
    sleep 10
  done
fi
echo "start: board at $(board_temp) C, cpu4 cap $($A shell cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq | tr -d '\r') kHz"
$A shell cat $D/env.txt > "$OUT/env.txt"
if [ -n "${PATCH:-}" ]; then
  $A push "$PATCH" $D/boot/patches-540p-views.bin | tail -1
fi
# The app keeps one previous log (game-prev.log); moving it away first makes "the title is up" unambiguous.
$A shell "mv $LOG $D/logs/game-before-$LABEL.log 2>/dev/null"
$A shell am start -n $PKG/io.github.dezer04.b4s.LauncherActivity --ez autostart true > /dev/null
for _ in $(seq 120); do
  $A shell "grep -q 'op_01.mp4: start' $LOG 2>/dev/null" && break
  sleep 1
done
# A notification shade or a heads-up popup can hold the focus for a moment.
for _ in $(seq 10); do focused && break; sleep 2; done
focused || fail "the app is not in front"
sleep 10
press_until touchpad 110 3 40           # main menu, ~116 draws
# 自由合戦: each look classifies a screenshot (tools/phone/menu_check.py: the selected entry, read from the
# menu's columns against build/phone-ref/menu-slots.npz, or the ネットバサラ屋 info page), and the driver
# (menu_check.py drive, its state in $OUT/menu-state.json) acts only on two looks in a row that saw the same
# entry (at ~15 fps a turn is slow). It presses once toward 自由合戦 (not over ネットバサラ屋 when avoidable)
# and checks the press on the next settled look: a press that moved two entries ran into the menu's
# auto-repeat (20261203-t5-unlock: 0.25 s presses seen for 5 frames, right and left in turn around 自由合戦),
# so the next is shorter and waited out longer; one that did not move is held longer. The info page is
# closed (the touchpad: its 了解) only when the screenshot shows it, never from draw counts (with
# ネットバサラ屋 selected the menu shows a poster and has as many draws as the page, and a stale GPU stats
# line misled the old loop for minutes: 20261202-r3c-a). MENU_TIMEOUT (150 s) bounds the step; the last
# screenshot stays as menu.png, the failure's as fail.png. Offline test: menu_check.py simulate.
[ -f "$B/build/phone-ref/menu-slots.npz" ] ||
  fail "no main menu references: python -I tools/phone/menu_check.py build (from build/phone-ref/menu-labels.txt)"
sleep 6
menu_until=$((SECONDS + ${MENU_TIMEOUT:-150}))
state= picked=0
rm -f "$OUT/menu-state.json"
while [ $SECONDS -lt $menu_until ]; do
  focused || fail "the app is not in front"
  alive || fail "the game ended"
  $A exec-out screencap -p > "$OUT/menu.png"
  state=$(python -I "$B/tools/phone/menu_check.py" drive "$OUT/menu.png" "$OUT/menu-state.json" 2>&1)
  echo "menu: $state"
  action= hold= wait=
  read -r action hold wait <<< "$(echo "$state" | sed -n 's/^action=\([a-z]*\) hold=\([0-9.]*\) wait=\([0-9.]*\) .*/\1 \2 \3/p')"
  case "$action" in
    done) picked=1; break ;;
    right|left|touchpad) pad "$action" "$hold" ;;
    look) ;;
    *) wait=2 ;;                        # menu_check.py failed: look again
  esac
  sleep "${wait:-2}"
done
[ "$picked" = 1 ] || fail "main menu: 自由合戦 not selected in ${MENU_TIMEOUT:-150} s (last: $state)"
press_until circle 180 3 25             # character select
sleep 8; pad circle; sleep 6            # first character: difficulty
pad circle; sleep 12                    # 普通: stage select, or tips pages first (~450 draws)
for _ in 1 2 3 4 5; do                  # tips pages want the touchpad
  gpu_line | awk '{exit !($5 >= 400 && $5 < 500)}' || break
  pad touchpad; sleep 8
done
wait_draws 520 60; sleep 5              # stage select (Osaka first)
pad circle; sleep 10                    # battle preparation
pad circle; sleep 10                    # 進軍: the 出陣 screen
press_until circle 1000 3 60            # 出陣: in battle
echo "in battle; settling 15 s, measuring $MEASURE s"
# B4S, 2026-12-06 (docs/research/battle-stutter.md): SYSSTAT=1 samples the whole phone every 2 s from here
# to the end (tools/phone/sysstat_phone.sh: /proc/stat, meminfo, vmstat, pressure, every process's CPU) and
# keeps the event log's lmkd kills and process starts; tools/phone/sysstat_summary.py then says what ran
# besides the game while the frame rate was low.
SYSSTAT_PID=
if [ "${SYSSTAT:-0}" = 1 ]; then
  $A shell mkdir -p /data/local/tmp/b4s
  $A push "$B/tools/phone/sysstat_phone.sh" /data/local/tmp/b4s/sysstat_phone.sh > /dev/null
  EVENTS_FROM=$($A shell "date '+%m-%d %H:%M:%S.000'" | tr -d '\r')
  $A shell "sh /data/local/tmp/b4s/sysstat_phone.sh $((MEASURE + 20)) $LOG 2" > "$OUT/sysstat.txt" 2>&1 &
  SYSSTAT_PID=$!
fi
sleep 15
first=$($A shell "wc -l < $LOG" | tr -d '\r')
( while :; do # big-core cap (MHz), board temperature, GPU clock (Hz) every 5 s
    echo "$($A shell cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq | tr -d '\r') $(board_temp)"
    sleep 5
  done ) > "$OUT/thermal.txt" &
SAMPLER=$!
# Which core each thread was on: /proc stat (field 39, last cpu) every 0.5 s for 20 s; the CPU time a
# thread used between two samples is put on the core it was on at the later one.
$A shell 'p=$(pidof '$PKG':game); i=0; while [ $i -lt 40 ]; do echo "S $i"; cat /proc/$p/task/*/stat 2>/dev/null; i=$((i+1)); sleep 0.5; done' \
  > "$OUT/stat-samples.txt"
$A shell "cat /sys/class/thermal/thermal_message/sconfig" > "$OUT/sconfig.txt" 2>&1
if [ "${PROFILE:-0}" = 1 ]; then
  # -p is refused for an app; --app works for this profileable one (both processes are recorded).
  $A shell "simpleperf record --app $PKG -e cpu-clock:u -f 1000 --call-graph dwarf,16384 --duration 20 \
    -o /data/local/tmp/b4s/perf-app.data" 2>&1 | tail -1
  $A pull /data/local/tmp/b4s/perf-app.data "$B/build/perf-app-$LABEL.data" | tail -1
fi
rest=$((MEASURE - 20 - (${PROFILE:-0} == 1 ? 20 : 0)))
[ $rest -gt 0 ] && sleep $rest
kill $SAMPLER 2>/dev/null
focused && $A exec-out screencap -p > "$OUT/battle.png"
$A pull $LOG "$OUT/game.log" > /dev/null
if [ -n "$SYSSTAT_PID" ]; then
  kill $SYSSTAT_PID 2>/dev/null; wait $SYSSTAT_PID 2>/dev/null
  $A shell "logcat -d -b events -T '$EVENTS_FROM'" 2>/dev/null \
    | grep -E 'killinfo|am_kill|am_proc_start|am_proc_died|am_low_memory' > "$OUT/events.txt"
  python -I "$B/tools/phone/sysstat_summary.py" "$OUT/sysstat.txt" "$OUT/game.log" --big 4-7 > "$OUT/sysstat-summary.txt"
  sed -n '/^slow/,$p' "$OUT/sysstat-summary.txt"
fi
[ "${KEEP:-0}" = 1 ] || $A shell am force-stop $PKG
tail -n +"$first" "$OUT/game.log" | awk '/^GPU stats/ {f += $3; d += $5; n++; if (!m || $3 < m) m = $3; if ($3 < 18) slow++}
  END {if (n) printf "fps %.1f (lowest %.1f, draws %.0f/frame, %d samples, %d under 18 fps)\n", f / n, m, d / n, n, slow; else print "no samples"}' \
  | sed "s/^/$LABEL: /"
awk 'NF == 2 {c += $1 / 1000; if (!m || $1 / 1000 < m) m = $1 / 1000; t += $2; n++}
  END {if (n) printf "big-core cap %.0f MHz on average (lowest %.0f), board %.1f C\n", c / n, m, t / n}' \
  "$OUT/thermal.txt" | sed "s/^/$LABEL: /"
python -I - "$OUT/stat-samples.txt" <<'PYEOF' | tee "$OUT/threads.txt"
import sys
samples, cur = [], None
for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
    line = line.rstrip('\r\n')
    if line.startswith('S '):
        cur = {}
        samples.append(cur)
    elif cur is not None and ') ' in line:
        head, rest = line.rsplit(') ', 1)
        tid, name = head.split(' (', 1)
        f = rest.split()
        cur[tid] = (name, int(f[11]) + int(f[12]), int(f[36]))  # utime + stime (ticks), last cpu
total, big = {}, {}
for a, b in zip(samples, samples[1:]):
    for tid, (name, ticks, cpu) in b.items():
        if tid in a:
            d = ticks - a[tid][1]
            key = (tid, name)
            total[key] = total.get(key, 0) + d
            if cpu >= 4:
                big[key] = big.get(key, 0) + d
secs = 0.5 * max(len(samples) - 1, 1)
rows = sorted(total.items(), key=lambda kv: -kv[1])
print('threads by CPU time (% of one core) and the share of it on the big cores (cpu4-7):')
for (tid, name), t in rows[:16]:
    if t:
        print(f'  {name:18s} {t / secs:5.0f}%   on big cores {100 * big.get((tid, name), 0) / t:4.0f}%')
all_t = sum(total.values()); all_b = sum(big.values())
print(f'  all threads: {all_t / secs:.0f}% of a core, {100 * all_b / max(all_t, 1):.0f}% of it on the big cores')
PYEOF
# BB_FRAME_STATS=1 / BB_GPU_PROFILE=1 / B4S_NGS2_STATS=1 in env.txt: their last report in the measurement.
tail -n +"$first" "$OUT/game.log" | grep -E "^Frame stats" | tail -n 2 | cut -c1-420
tail -n +"$first" "$OUT/game.log" | awk '/^GPU profile: [0-9]/ {block = $0; n = 0; next}
  /^ +[0-9.]+ ms\/frame/ && n < 25 {block = block "\n" $0; n++} END {if (block) print block}'
tail -n +"$first" "$OUT/game.log" | grep -E "Ngs2 stats" | tail -n 1
echo "log: $OUT/game.log"
