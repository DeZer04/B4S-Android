#!/usr/bin/env bash
# Longer headless run on the phone with the fake GPU: CPU-side loop rate over time plus
# temperatures and big-core clocks before and after, to see thermal throttling.
#   usage: tools/phone/run_soak.sh <adb serial> <seconds> [--unlock-fps]
set -euo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
S="-s $1"
SECONDS_RUN=$2
EXTRA=${3:-}
CONTENT=${CONTENT:-content.bin}
B=F:/basara_work/B4S-Android
DIR=/data/local/tmp/b4s/gate
TAG=$(date +%Y%m%d-%H%M%S)${EXTRA:+-unlocked}
LOG=$B/build/soak-$TAG.log

thermal() {
  "$ADB" $S shell 'for z in /sys/class/thermal/thermal_zone*; do t=$(cat $z/type 2>/dev/null); v=$(cat $z/temp 2>/dev/null); case "$t" in *cpu*|*gpu*|*battery*|*skin*|*soc*) echo "$t=$((v/1000))C";; esac; done | sort | head -12 | tr "\n" " "; echo; for c in 4 7; do echo "cpu$c cur=$(cat /sys/devices/system/cpu/cpu$c/cpufreq/scaling_cur_freq) max=$(cat /sys/devices/system/cpu/cpu$c/cpufreq/scaling_max_freq)"; done'
}

{
  echo "== before"; thermal
  "$ADB" $S shell "cd $DIR && ./b4s_headless boot-linked.bin --app0 /sdcard/B4S/CUSA01159 --user $DIR/user \
    --import-names import_names.txt --content-profile $CONTENT $EXTRA --timeout $SECONDS_RUN 2>&1; echo exit=\$?"
  echo "== after"; thermal
} > "$LOG" 2>&1
echo "log: $LOG"
grep -E "^== |C |cpu[47] |GATE|FATAL|STOP|exit=" "$LOG"
grep fakegpu "$LOG" | awk '{for(i=1;i<=NF;i++) if($i=="loop") print $(i+1)}' > "$LOG.fps"
awk 'NR>0 {a[NR]=$1; s+=$1} END{n=asort(a); printf "fps: %d samples, mean %.1f, min %.1f, median %.1f, max %.1f\n", n, s/n, a[1], a[int(n/2)+1], a[n]}' "$LOG.fps"
# Per-minute means show any slowdown over time.
awk '{s+=$1; n++; if (n==60) {printf "  minute %d: %.1f fps\n", ++m, s/n; s=0; n=0}} END{if(n) printf "  last %ds: %.1f fps\n", n, s/n}' "$LOG.fps"
