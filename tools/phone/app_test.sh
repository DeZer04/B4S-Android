#!/usr/bin/env bash
# Phase 5 app tests on the phone (written 2026-11-30 while phone tests were on hold; not run yet).
# The APK (tools/app/build_apk.ps1) reads the game in place from /sdcard/B4S, as the adb tests do;
# this script installs it, puts the PC-built boot files where the app looks, and drives it.
#
#   tools/phone/app_test.sh setup              install the APK, push boot/ files, grant file access
#   tools/phone/app_test.sh start [patch.bin]  start the game (launcher autostart); optional patch file
#   tools/phone/app_test.sh log [lines]        the game's log (/sdcard/B4S/logs/game.log) and logcat
#   tools/phone/app_test.sh pause [seconds]    Home, wait, back to the game (surface loss + recreation)
#   tools/phone/app_test.sh tap <button>       a tap on the on-screen control (touchpad options circle cross
#                                              triangle square l1 r1 l2 r2); 2712x1220 layout (Poco X6)
#   tools/phone/app_test.sh pad <names...>     hold buttons through BB_PAD_FILE (needs `pad` in setup: env.txt)
#   tools/phone/app_test.sh shot [name]        a screenshot (composited: the game as the player sees it)
#   tools/phone/app_test.sh stop               force-stop the app
#   tools/phone/app_test.sh env [KEY=VALUE...] rewrite env.txt: setup's lines plus these (A/B arms)
#   tools/phone/app_test.sh perf [lines]       the run's perf/pacing/ADPF/thermal lines from game.log
#   tools/phone/app_test.sh cool [celsius]     wait until the board is below 40 C (or the given value)
# SERIAL (default 6018c441, the Poco X6 on USB; over wireless adb its IP:port), APK (default the newest build/apk/*.apk).
# The adb tests' files in /data/local/tmp/b4s are not touched.
set -euo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
A="$ADB -s $SERIAL"
B=F:/basara_work/B4S-Android
PKG=${PKG:-io.github.dezer04.b4s} # B4S Lite: PKG=io.github.dezer04.b4s.lite D=/sdcard/B4S-Lite
D=${D:-/sdcard/B4S}
APK=${APK:-$(ls -t "$B"/build/apk/*.apk 2>/dev/null | head -1)}

cmd=${1:-}
shift || true
case "$cmd" in
  setup)
    [ -n "$APK" ] || { echo "no APK in build/apk (tools/app/build_apk.ps1)"; exit 1; }
    # HyperOS refuses streamed installs (INSTALL_FAILED_USER_RESTRICTED).
    $A install --no-streaming -r "$APK"
    $A shell mkdir -p $D/boot $D/logs $D/user
    # Game-derived (build/out from tools/bbprobe): pushed, never in the APK.
    $A push "$B/build/out/boot-linked.bin" "$B/build/out/import_names.txt" "$B/tools/phone/content-nodlc.bin" $D/boot/ | tail -1
    for p in "$B"/build/out/patches-*.bin; do $A push "$p" $D/boot/ | tail -1; done
    # "All files access" without the settings screen.
    $A shell appops set --uid $PKG MANAGE_EXTERNAL_STORAGE allow
    # Scripted input for `pad` (pcport/runtime_pad.c BB_PAD_FILE) and the GPU stats lines.
    printf 'BB_PAD_FILE=%s/pad.txt\nB4S_GPU_STATS=1\n' $D | $A shell "cat > $D/env.txt"
    $A shell ": > $D/pad.txt"
    echo "setup done: $($A shell ls $D/boot | tr '\r\n' '  ')"
    ;;
  start)
    if [ -n "${1:-}" ]; then
      # The launcher's resolution setting picks a file by name; a test patch goes in place of the 540p one.
      $A push "$1" $D/boot/patches-540p-views.bin | tail -1
      echo "note: $D/boot/patches-540p-views.bin is now $(basename "$1") (setup restores it)"
    fi
    $A shell am start -n $PKG/io.github.dezer04.b4s.LauncherActivity --ez autostart true
    ;;
  log)
    $A shell tail -n "${1:-80}" $D/logs/game.log
    echo "--- logcat (B4S, SDL, Vulkan, crashes)"
    $A logcat -d -s B4S:* B4S/app:* B4S/loader:* B4S/vulkan:* SDL:* AndroidRuntime:* DEBUG:* libc:* | tail -n 60
    ;;
  pause)
    $A shell input keyevent KEYCODE_HOME
    sleep "${1:-10}"
    # The launcher intent brings the existing task (with the game on top) back, as the app icon does.
    $A shell am start -a android.intent.action.MAIN -c android.intent.category.LAUNCHER -n $PKG/io.github.dezer04.b4s.LauncherActivity
    sleep 5
    $A shell grep -E "B4S: (Android surface|in the background|back in the foreground)|New Android surface|surface lost|Runtime: audio (paused|resumed|queued)" $D/logs/game.log | tail -n 10
    ;;
  tap)
    # Button centres for a 2712x1220 landscape screen (TouchControlsView: multiples of the short side).
    case "${1:-}" in
      touchpad) xy="1356 98" ;; options) xy="1759 244" ;;
      triangle) xy="2419 439" ;; circle) xy="2566 610" ;; cross) xy="2419 781" ;; square) xy="2273 610" ;;
      l2) xy="122 98" ;; l1) xy="122 244" ;; r2) xy="2590 98" ;; r1) xy="2590 244" ;;
      *) echo "unknown button ${1:-}"; exit 1 ;;
    esac
    $A shell input tap $xy
    ;;
  pad)
    echo "$*" | $A shell "cat > $D/pad.txt"
    sleep 0.7
    $A shell ": > $D/pad.txt"
    ;;
  shot)
    mkdir -p "$B/build/shots"
    out="$B/build/shots/app-${1:-$(date +%H%M%S)}.png"
    $A exec-out screencap -p > "$out"
    echo "$out"
    ;;
  stop)
    $A shell am force-stop $PKG
    ;;
  env)
    # env.txt for the next start: the setup lines plus KEY=VALUE arguments (A/B arms; none: setup's).
    { printf 'BB_PAD_FILE=%s/pad.txt\nB4S_GPU_STATS=1\n' $D; for kv in "$@"; do echo "$kv"; done; } \
      | $A shell "cat > $D/env.txt"
    $A shell cat $D/env.txt
    ;;
  perf)
    # The perf lines of the current run (b4s/perf_android.c, the present path, pacing, the 30 fps mode).
    $A shell grep -E "B4S: device|\\[perf|ADPF|governor|present path|display refresh|surface frame rate|frame step limit|30 fps mode|frame limit|GPU progress read|GPU stats|Audio stats|Mods: open" \
      $D/logs/game.log | tail -n "${1:-60}"
    ;;
  cool)
    # Waits until the board (xo-therm, else battery) is below ${1:-40} C, then prints the big-core cap.
    temp() {
      $A shell 'for z in /sys/class/thermal/thermal_zone*; do case $(cat $z/type) in xo-therm|battery) echo "$(cat $z/type) $(cat $z/temp)";; esac; done' \
        | awk '$1 == "xo-therm" {x = $2} $1 == "battery" {b = $2} END {t = x ? x : b; printf "%d\n", (t > 1000 ? t / 1000 : t)}'
    }
    while t=$(temp); [ "$t" -ge "${1:-40}" ]; do echo "cooling down: board at $t C"; sleep 30; done
    echo "board at $(temp) C, cpu4 cap $($A shell cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq | tr -d '\r') kHz"
    ;;
  *)
    sed -n '2,19p' "$0"
    exit 1
    ;;
esac
