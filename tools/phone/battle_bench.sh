#!/usr/bin/env bash
# Battle benchmark through the app, the owner's Osaka route (2026-12-06; app_bench.sh's measurement with a
# shorter menu step), driven with BB_PAD_FILE presses: force-stop, start (launcher autostart with its saved
# resolution choice; PATCH=<file> goes in the "scene views" slot as `app_test.sh start` does), the touchpad
# through the opening movie and the title until the main menu is stable, right once to 自由合戦, circle six
# times (character select, first character, 普通, Osaka, 進軍, 出陣; the last two TAP s long, default 0.7, each
# checked on the GPU stats lines after it and pressed again if the screen did not change), then MEASURE seconds of battle: fps from
# the GPU stats lines in game.log, the big-core cap and board temperature, and on which cores the busiest
# threads ran (from /proc/<pid>/task/*/stat).
#   usage: [SERIAL=<serial or ip:port>] tools/phone/battle_bench.sh <label> [measure seconds=60] [KEY=VALUE...]
# The KEY=VALUE arguments become /sdcard/B4S/env.txt, after the pad file and the GPU/frame stats lines.
# B4S_PRESET=kualitas|seimbang|ringan|superringan|tinggi|1080p|2k among them picks the launcher's graphics preset for this start without the
# screen (the app reads it from env.txt; game.log's device line and "Patches:" line show the file; see
# docs/research/graphics-presets.md).
# SERIAL defaults to the owner's Poco X6 on USB; ADB to the owner's adb.exe. FORCE=1 runs although another
# app is in front. COOL=<celsius> (default 40, 0 = no wait) waits for the board before starting. PROFILE=1
# adds simpleperf -e cpu-clock:u over 20 s of the measurement; KEEP=1 leaves the game running.
# SYSSTAT=1 samples the whole phone every 2 s (tools/phone/sysstat_phone.sh; report in <label>/sysstat-summary.txt).
# SFLAT=1 samples SurfaceFlinger's frame times every 3 s (report in <label>/sflat-summary.txt: refreshes per frame).
# The 自由合戦 check reads a screenshot (tools/phone/menu_check.py: 2712x1220, templates in build/phone-ref made
# from your own screenshots with `menu_check.py build`). Isi layar: with "Regang penuh" (B4S_FIT=stretch, or the
# launcher's choice) the screenshot is squeezed back to the references' 16:9 picture first (--fit, from game.log's
# "surface view" line; Pas and Layar lebar are read as before). STAGE_DRAWS (default 300): the stage select's
# draws (~335-355 with a new save, ~780 with the owner's). The run's game.log, env.txt, screenshots (menu.png,
# prep.png of the battle preparation screen, battle.png at the end), thread table and thermal samples go to
# build/phone-logs/<label>/.
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
A="$ADB -s $SERIAL"
B=$(cd "$(dirname "$0")/../.." && { pwd -W 2> /dev/null || pwd; }) # the repository (F:/... in Git Bash)
PKG=${PKG:-io.github.dezer04.b4s} # B4S Lite: PKG=io.github.dezer04.b4s.lite D=/sdcard/B4S-Lite
D=${D:-/sdcard/B4S}
LOG=$D/logs/game.log
LABEL=${1:?label}; shift
MEASURE=${1:-60}; shift || true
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

# Only from the home screen or our own app: anything else means the phone is in use.
cur=$($A shell dumpsys window | grep mCurrentFocus | tr -d '\r')
# FORCE=1: the owner said to go ahead although another app is in front.
[ "${FORCE:-0}" = 1 ] || case "$cur" in
  *globallauncher*|*io.github.dezer04.b4s*) ;; # either edition: the other one is stopped below
  *) echo "STOP ($LABEL): another app is in front: $cur"; exit 2 ;;
esac
# The KEY=VALUE arguments become env.txt (with the pad file and the stats lines).
{ printf 'BB_PAD_FILE=%s/pad.txt\nB4S_GPU_STATS=1\nBB_FRAME_STATS=1\n' $D; for kv in "$@"; do echo "$kv"; done; } \
  | $A shell "cat > $D/env.txt"
$A shell am force-stop io.github.dezer04.b4s   # both editions: a game of the other one keeps the focus
$A shell am force-stop io.github.dezer04.b4s.lite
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
# The opening movie (the touchpad skips it), the title (~83 draws, "start": the touchpad again), the main
# menu (~116). A transient 115-draw line shows up between the movie and the title (20261206-bat-A), so
# the menu counts only when the last two GPU stats lines both have 95+ draws (101 with the cursor on
# 戦国創世・極 after a story session, ~116 on other entries; the title has ~83).
menu2() { $A shell "grep 'GPU stats' $LOG | tail -2" | awk '$5 >= 95 {c++} END {exit !(c == 2)}'; }
# B4S, 2026-12-10 (docs/research/res-2k-2026-12-10.md): TITLE_SHOT=1 also saves title.png, once the last two GPU stats lines
# have the title's draws (60-94: ~83), for the look checks at each render size. Off by default (the route as before).
title2() { $A shell "grep 'GPU stats' $LOG | tail -2" | awk '$5 >= 60 && $5 < 95 {c++} END {exit !(c == 2)}'; }
for _ in 1 2 3 4 5 6; do
  pad touchpad
  until=$((SECONDS + 15))
  while [ $SECONDS -lt $until ]; do
    if [ "${TITLE_SHOT:-0}" = 1 ] && [ ! -s "$OUT/title.png" ] && title2; then
      sleep 2
      focused && $A exec-out screencap -p > "$OUT/title.png"
    fi
    menu2 && break 2
    alive || fail "the game ended"
    sleep 1
  done
done
menu2 || fail "no main menu after the touchpad"
# The owner's route (2026-12-06): right once to 自由合戦, then circle five times. A short press, then the
# screenshot check (menu_check.py: exit 0 = 自由合戦 selected); the old driver loop only as a fallback.
# B4S, 2026-12-10: "Isi layar" in force, from the view's "surface view" line in game.log (env.txt's B4S_FIT alone
# does not decide: Layar lebar or a 16:9 screen turn Regang penuh off). Regang penuh stretches the picture over the
# whole screen and menu_check.py squeezes it back to the references' 16:9 picture (--fit stretch: the 20261209-dev6
# -fit-stretch and -lite-fit-stretch screenshots read "uncertain score 0.29" as they are, 自由合戦 0.96 squeezed);
# Pas and Layar lebar ("Pas" in the line) are read as they are, as before. No line (an older build): --fit auto,
# from the screenshot (squeezed only when it has no black bars at the sides and does not read as it is).
case "$($A shell "grep 'surface view' $LOG | tail -1")" in
  *"Regang penuh"*) FIT=stretch ;;
  *", Pas"*) FIT=pas ;;
  *) FIT=auto ;;
esac
echo "Isi layar: $FIT (menu_check.py --fit)"
sleep 6
pad right 0.12; sleep 4
$A exec-out screencap -p > "$OUT/menu.png"
if ! python -I "$B/tools/phone/menu_check.py" --fit "$FIT" "$OUT/menu.png"; then
  menu_until=$((SECONDS + ${MENU_TIMEOUT:-150})); state= picked=0
  rm -f "$OUT/menu-state.json"
  while [ $SECONDS -lt $menu_until ]; do
    focused || fail "the app is not in front"
    alive || fail "the game ended"
    $A exec-out screencap -p > "$OUT/menu.png"
    state=$(python -I "$B/tools/phone/menu_check.py" --fit "$FIT" drive "$OUT/menu.png" "$OUT/menu-state.json" 2>&1)
    echo "menu: $state"
    action= hold= wait=
    read -r action hold wait <<< "$(echo "$state" | sed -n 's/^action=\([a-z]*\) hold=\([0-9.]*\) wait=\([0-9.]*\) .*/\1 \2 \3/p')"
    case "$action" in
      done) picked=1; break ;;
      right|left|touchpad) pad "$action" "$hold" ;;
      look) ;;
      *) wait=2 ;;
    esac
    sleep "${wait:-2}"
  done
  [ "$picked" = 1 ] || fail "main menu: 自由合戦 not selected (last: $state)"
fi
press_until circle 180 3 25             # 1: 自由合戦 → character select
sleep 8; pad circle; sleep 6            # 2: first character → difficulty
pad circle; sleep 12                    # 3: 普通 → stage select, or tips pages first (~450 draws)
for _ in 1 2 3 4 5; do                  # tips pages want the touchpad
  gpu_line | awk '{exit !($5 >= 400 && $5 < 500)}' || break
  pad touchpad; sleep 8
done
# Stage select (Osaka first). B4S, 2026-12-10: its draws follow the save, not only the preset: ~760-790 with the owner's
# Poco X6 save (dev6), ~335-355 with a new one (its first character on the right: B4S Lite 20261209-dev6-lite-fit-pas,
# the X7 Pro's x7-x88-screen), which the old 520 left waiting on the stage list until "no screen with 520+ draws".
# STAGE_DRAWS (default 300) is above the character select and difficulty screens (~180-200) and the loading (~10-25);
# the last two GPU stats lines must both have it, so a line of the screen's fade-in does not count (replayed on the
# saved logs: the owner's runs go on at the same line as with 520 or one later, never earlier).
STAGE_DRAWS=${STAGE_DRAWS:-300}
stage2() { $A shell "grep 'GPU stats' $LOG | tail -2" | awk -v n="$STAGE_DRAWS" '$5 >= n {c++} END {exit !(c == 2)}'; }
stage_until=$((SECONDS + 60))
until stage2; do
  [ $SECONDS -lt $stage_until ] || fail "no stage select (two GPU stats lines with $STAGE_DRAWS+ draws) after 60 s"
  alive || fail "the game ended"
  sleep 1
done
sleep 5
pad circle; sleep 10                    # 4: battle preparation
focused && $A exec-out screencap -p > "$OUT/prep.png" # its look (grass, shadows: graphics-presets.md)
# 5: 進軍 opens the 出陣 screen (出陣 / 合戦準備に戻る); 6: 出陣 starts the loading (~12 draws), then the battle.
# Each press is checked on the GPU stats lines written after it, not on the newest line: in the dev23 builds the
# preparation screen itself draws ~1,640 a frame (every preset) and the 出陣 screen ~790, so the old ">= 1000 draws =
# battle" test passed on the preparation screen, 出陣 was never pressed and 20261206-t23-early/-both/-base2/-sb-gp
# measured the 出陣 screen (docs/research/input-path.md). TAP=<seconds> (default 0.7) is the length of these two presses: TAP=0.1 is the
# short-tap check (B4S_PAD_BUFFERED=0 among the KEY=VALUE arguments: the same without the latch).
TAP=${TAP:-0.7}
gpu_lines() { $A shell "grep -c 'GPU stats' $LOG" | tr -d '\r'; }
# Presses circle for TAP s until a GPU stats line written after the press has fewer than $1 draws: $2 presses at
# most, $3 s each. TRY: the press that worked. $4 (optional): also done when a line has at least that many draws
# (2026-12-09: with warm caches the loading after 出陣 can end between two stats lines, so the battle comes first).
tap_until_below() {
  local n until
  TRY=0
  while [ $TRY -lt "$2" ]; do
    TRY=$((TRY + 1))
    n=$(gpu_lines)
    pad circle "$TAP"
    until=$((SECONDS + $3))
    while [ $SECONDS -lt $until ]; do
      $A shell "grep 'GPU stats' $LOG | tail -n +$((n + 1))" |
        awk -v lim="$1" -v above="${4:-0}" '$5 < lim || (above > 0 && $5 >= above) {f = 1} END {exit !f}' && return 0
      alive || fail "the game ended"
      sleep 1
    done
  done
  return 1
}
prep=$(gpu_line | awk '{print int($5)}'); prep=${prep:-1000}
tap_until_below $((prep * 4 / 5)) 4 10 || fail "進軍: no 出陣 screen after 4 presses of $TAP s (preparation screen: $prep draws)"
echo "進軍 -> 出陣 screen: taken on press $TRY of $TAP s"
sleep 5                                 # the screen's opening animation
tap_until_below 40 4 10 500 || fail "出陣: no loading screen or battle after 4 presses of $TAP s"
echo "出陣 -> loading: taken on press $TRY of $TAP s"
wait_draws 500 90                       # the battle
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
# B4S, 2026-12-08 (docs/research/opt-plan-final-2026-12-08.md step 1): MASH=1, the combat variant: square through the
# pad file every 0.4 s for the whole measurement, so the player fights (new effects, shader compiles, damage) instead
# of standing at the battle start.
MASH_PID=
if [ "${MASH:-0}" = 1 ]; then
  ( while :; do $A shell "echo square > $D/pad.txt; sleep 0.15; : > $D/pad.txt"; sleep 0.25; done ) > /dev/null 2>&1 &
  MASH_PID=$!
fi
( while :; do # big-core cap (MHz), board temperature, GPU clock (Hz) every 5 s
    echo "$($A shell cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq | tr -d '\r') $(board_temp)"
    sleep 5
  done ) > "$OUT/thermal.txt" &
SAMPLER=$!
# B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): SFLAT=1 samples SurfaceFlinger's frame times of the
# game's layer every 3 s (dumpsys SurfaceFlinger --latency): how many refreshes each shown frame lasted
# (tools/phone/sf_latency.py), the display's side of the "Pacing:" line (B4S_PACE_VSYNC).
SFLAT_PID=
if [ "${SFLAT:-0}" = 1 ]; then
  layer=$($A shell dumpsys SurfaceFlinger --list | tr -d '\r' | grep "SurfaceView\[$PKG" | grep -m1 BLAST)
  [ -n "$layer" ] || layer=$($A shell dumpsys SurfaceFlinger --list | tr -d '\r' | grep -m1 "SurfaceView\[$PKG")
  echo "SurfaceFlinger layer: ${layer:-none found}"
  ( while [ -n "$layer" ]; do
      echo "=== $layer"
      $A shell "dumpsys SurfaceFlinger --latency '$layer'" | tr -d '\r'
      sleep 3
    done ) > "$OUT/sflat.txt" &
  SFLAT_PID=$!
fi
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
[ -n "$SFLAT_PID" ] && kill $SFLAT_PID 2>/dev/null
[ -n "$MASH_PID" ] && { kill $MASH_PID 2>/dev/null; $A shell ": > $D/pad.txt"; }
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
# The pad's "Pad input" lines (docs/research/input-path.md): presses received, seen by the game, kept by the latch.
grep -E "^Pad input|^Runtime: pad:" "$OUT/game.log" | tail -n 4 | cut -c1-420
# B4S_PACE_VSYNC=1 / BB_GPU_PROFILE=1 with B4S_UPSCALE (docs/research/present-gsr2-pacing.md): the pacing
# buckets and the display pass (GSR or blit) cost; SFLAT=1: the frames SurfaceFlinger showed, by refreshes.
tail -n +"$first" "$OUT/game.log" | grep -E "^Pacing:|^GPU profile, display pass" | tail -n 3
[ -s "$OUT/sflat.txt" ] && python -I "$B/tools/phone/sf_latency.py" "$OUT/sflat.txt" | tee "$OUT/sflat-summary.txt"
# B4S, 2026-12-08: the run without the phone's background (reclaim, kills, starts; needs SYSSTAT=1), hitches per battle
# minute, uneven frames and compiles (tools/phone/bench_clean.py).
python -I "$B/tools/phone/bench_clean.py" "$OUT" --from-line "$first" | tee "$OUT/clean-summary.txt"
echo "log: $OUT/game.log"
