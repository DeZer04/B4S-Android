#!/usr/bin/env bash
# Battle benchmark on the phone: starts b4s_gpu (run_gpu.sh; PATCHES and EXTRA_ENV pass through,
# B4S_GPU_STATS=1 is added), walks the menus to a Free Battle (自由合戦: the first character, the
# first stage, Osaka) with pad presses, then measures MEASURE seconds of battle: fps from the GPU
# stats lines and the GPU's busy share (KGSL gpubusy). Screens are recognised by their draw counts.
#   usage: tools/phone/bench_battle.sh [label] [measure seconds=40]
# Japanese release: Circle confirms, Cross goes back; the title and tips screens want the touchpad.
# Route: title, menu, 自由合戦, first character, 普通, (tips), Osaka, 進軍, 出陣.
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
B=F:/basara_work/B4S-Android
G=/data/local/tmp/b4s/gate
A="$ADB -s $SERIAL"
LABEL=${1:-bench}
MEASURE=${2:-40}

$A shell "pkill -x b4s_gpu; pkill -x b4s_headless; rm -f $G/dumps/* $G/dump.trigger; : > $G/pad.txt"

# The fps follows the temperature: a warm Poco X6 caps its big cores (cpu4-7) at 1.5 of 2.4 GHz,
# and back-to-back runs differed by up to 50 %. Each run starts once the board (xo-therm, else the
# battery) is below COOL degrees (default 40; 0 skips the wait), and the big cores' frequency cap and
# the board temperature are sampled during the measurement.
board_temp() {
  $A shell 'for z in /sys/class/thermal/thermal_zone*; do case $(cat $z/type) in xo-therm|battery) echo "$(cat $z/type) $(cat $z/temp)";; esac; done' \
    | awk '$1 == "xo-therm" {x = $2} $1 == "battery" {b = $2} END {t = x ? x : b; printf "%d\n", (t > 1000 ? t / 1000 : t)}'
}
BIGCPU=$($A shell 'n=0; top=0; for f in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/cpuinfo_max_freq; do v=$(cat $f); [ $v -gt $top ] && { top=$v; n=${f#/sys/devices/system/cpu/cpu}; n=${n%%/*}; }; done; echo $n' | tr -d '\r')
COOL=${COOL:-40}
if [ "$COOL" != 0 ]; then
  for _ in $(seq 60); do # 10 minutes at most
    t=$(board_temp)
    [ "$t" -lt "$COOL" ] && break
    echo "cooling down: board at $t C (waiting for < $COOL C)"
    sleep 10
  done
fi
echo "start: board at $(board_temp) C, cpu$BIGCPU cap $($A shell cat /sys/devices/system/cpu/cpu$BIGCPU/cpufreq/scaling_max_freq | tr -d '\r') kHz"
EXTRA_ENV="B4S_GPU_STATS=1 BB_AVPLAYER_TRACE=0 ${EXTRA_ENV:-}" bash "$B/tools/phone/run_gpu.sh" "$SERIAL" 1200 \
  > "$B/build/bench-$LABEL.out" 2>&1 &
RUN=$!
OLD=$(ls -t "$B"/build/gpu-2026*.log 2>/dev/null | head -1)
LOG=$OLD
until [ "$LOG" != "$OLD" ] && [ -n "$LOG" ]; do # run_gpu.sh starts the log after pushing the files
  sleep 1
  kill -0 $RUN 2>/dev/null || { echo "STOP ($LABEL): run_gpu.sh ended"; exit 1; }
  LOG=$(ls -t "$B"/build/gpu-2026*.log | head -1)
done

pad() { bash "$B/tools/phone/pad.sh" "$1" 0.7; } # held over several frames at low fps
now() { tail -1 "$LOG" | awk '{print int($1)}'; }
fail() { echo "STOP ($LABEL): $*"; bash "$B/tools/phone/shot.sh" "fail-$LABEL" > /dev/null; $A shell "pkill -x b4s_gpu; pkill -x b4s_headless"; wait $RUN; exit 1; }
# Waits until the newest GPU stats line shows at least $1 draws per frame ($2 seconds at most).
wait_draws() {
  local until=$((SECONDS + $2))
  while [ $SECONDS -lt $until ]; do
    if grep "GPU stats" "$LOG" | tail -1 | awk -v n="$1" '{exit !($6 >= n)}'; then return 0; fi
    kill -0 $RUN 2>/dev/null || fail "the game ended"
    sleep 1
  done
  fail "no screen with $1+ draws after $2 s"
}
wait_log() {
  local until=$((SECONDS + $2))
  while [ $SECONDS -lt $until ]; do
    grep -q "$1" "$LOG" && return 0
    kill -0 $RUN 2>/dev/null || fail "the game ended"
    sleep 1
  done
  fail "no '$1' after $2 s"
}

# Presses $1 until a screen with $2+ draws shows up: $3 tries, $4 seconds each.
press_until() {
  for _ in $(seq "$3"); do
    pad "$1"
    local until=$((SECONDS + $4))
    while [ $SECONDS -lt $until ]; do
      if grep "GPU stats" "$LOG" | tail -1 | awk -v n="$2" '{exit !($6 >= n)}'; then return 0; fi
      kill -0 $RUN 2>/dev/null || fail "the game ended"
      sleep 1
    done
  done
  fail "no screen with $2+ draws after pressing $1 $3 times"
}

wait_log "(MediaCodec)" 150             # title screen (its background movie)
sleep 10
press_until touchpad 110 3 40           # main menu, ~116 draws (the transition into it shows 83-100)
sleep 8; bash "$B/tools/phone/pad.sh" right 0.25; sleep 3             # 自由合戦 (menu ignores input while animating in; a long hold auto-repeats)
press_until circle 180 3 25              # character select
sleep 8; pad circle; sleep 6             # first character: difficulty (難易度選択)
pad circle; sleep 12                     # 普通: stage select, or tips pages first (~450 draws)
for _ in 1 2 3 4 5; do                   # tips pages want the touchpad (了解)
  grep "GPU stats" "$LOG" | tail -1 | awk '{exit !($6 >= 400 && $6 < 500)}' || break
  pad touchpad; sleep 8
done
wait_draws 520 60; sleep 5               # stage select (Osaka first)
pad circle; sleep 10                     # the stage: battle preparation
pad circle; sleep 10                     # 進軍: the 出陣 screen
press_until circle 1000 3 60             # 出陣: in battle
echo "battle at $(now) s; settling 15 s, measuring ${MEASURE} s"
sleep 15
start=$(now)
busy0=$($A shell cat /sys/class/kgsl/kgsl-3d0/gpubusy)
# THREADS=1: CPU time (user + kernel) per thread over the measurement, from /proc/<pid>/task.
thread_times() {
  $A shell 'p=$(pidof b4s_gpu b4s_headless); for t in /proc/$p/task/*; do echo "${t##*/}|$(cat $t/comm)|$(sed "s/.*) //" $t/stat | cut -d" " -f12,13) $(grep -h ctxt_switches $t/status | awk "{printf \"%s \", \$2}")"; done'
}
[ "${THREADS:-0}" = 1 ] && thread_times > "$B/build/threads0-$LABEL.txt"
( while :; do # the big cores' cap (MHz) and the board temperature, every 5 s
    echo "$($A shell cat /sys/devices/system/cpu/cpu$BIGCPU/cpufreq/scaling_max_freq | tr -d '\r') $(board_temp)"
    sleep 5
  done ) > "$B/build/thermal-$LABEL.txt" &
SAMPLER=$!
if [ "${PROFILE:-0}" = 1 ]; then
  # PROFILE=1: CPU samples of the game during the measurement (user mode only: HyperOS's SELinux
  # policy does not give the shell the perf_event "kernel" permission). Saved as
  # build/perf-<label>.data (symbolize with the NDK's simpleperf report and build/symfs).
  $A shell "simpleperf record -e cpu-clock:u -f 2000 -p \$(pidof b4s_gpu b4s_headless) --duration $MEASURE \
    -o /data/local/tmp/b4s/perf.data" 2>&1 | tail -1
  $A pull /data/local/tmp/b4s/perf.data "$B/build/perf-$LABEL.data" | tail -1
else
  sleep "$MEASURE"
fi
busy1=$($A shell cat /sys/class/kgsl/kgsl-3d0/gpubusy)
kill $SAMPLER 2>/dev/null
if [ "${THREADS:-0}" = 1 ]; then
  thread_times > "$B/build/threads1-$LABEL.txt"
  python -I - "$B/build/threads0-$LABEL.txt" "$B/build/threads1-$LABEL.txt" "$MEASURE" <<'PYEOF'
import sys
def load(path):
    out = {}
    for line in open(path, encoding='utf-8', errors='replace'):
        parts = line.strip().split('|')
        if len(parts) == 3 and parts[2]:
            fields = [int(x) for x in parts[2].split()]
            fields += [0] * (4 - len(fields))
            out[parts[0]] = (parts[1], *fields[:4])  # user, kernel ticks; voluntary, forced switches
    return out
a, b, secs = load(sys.argv[1]), load(sys.argv[2]), float(sys.argv[3])
rows = []
for tid, (name, u1, s1, v1, f1) in b.items():
    if tid in a:
        _, u0, s0, v0, f0 = a[tid]
        # ticks of 10 ms -> % of a core; switches per second
        rows.append((name, (u1 - u0) / secs, (s1 - s0) / secs, (v1 - v0) / secs, (f1 - f0) / secs))
rows.sort(key=lambda r: -(r[1] + r[2]))
print('threads (% of one core, user + kernel; context switches per second, voluntary/forced):')
for name, u, k, v, f in rows[:14]:
    print(f'  {name:18s} {u + k:5.0f}%  (user {u:4.0f}, kernel {k:4.0f})  switches {v:6.0f}/{f:5.0f}')
PYEOF
fi
end=$(now)
bash "$B/tools/phone/shot.sh" "battle-$LABEL" > /dev/null
$A shell "pkill -x b4s_gpu; pkill -x b4s_headless"
wait $RUN
awk -v s="$start" -v e="$end" '/GPU stats/ && $1 >= s && $1 <= e {f += $4; d += $6; n++}
  END {if (n) printf "fps %.1f (draws %.0f/frame, %d samples)\n", f / n, d / n, n; else print "no samples"}' "$LOG" \
  | sed "s/^/$LABEL: /"
echo "$LABEL: gpubusy $busy0 -> $busy1 (busy/total in the KGSL window)"
awk 'NF == 2 && $1 > 0 {c += $1 / 1000; if (!m || $1 / 1000 < m) m = $1 / 1000; t += $2; n++}
  END {if (n) printf "big-core cap %.0f MHz on average (lowest %.0f), board %.1f C\n", c / n, m, t / n}' \
  "$B/build/thermal-$LABEL.txt" | sed "s/^/$LABEL: /"
grep "HLE time" "$LOG" | awk -v s="$start" '$1 >= s' | tail -1 | cut -c1-900
echo "log: $LOG, frame: build/shots/battle-$LABEL.png"
