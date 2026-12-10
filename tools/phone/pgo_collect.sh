#!/usr/bin/env bash
# PGO counters from the owner's phone over adb (B4S, 2026-12-10, agent PGO; docs/research/pgo-thinlto-2026-12-10.md §4):
# the training scenarios on the PGO build (build_apk.ps1 -Pgo, installed over the normal app), then the counters into
# build/pgo/raw/<maker>-<device>/, where tools/pgo/merge.sh import puts the testers' Kirim Log files too.
#
#   [SERIAL=..] tools/phone/pgo_collect.sh run [scenario...]
#       scenarios (default: osaka-ringan osaka-kualitas menu):
#         osaka-ringan, osaka-kualitas  battle_bench.sh's Osaka route with that preset, MEASURE s of battle (default 120)
#                                       with MASH=1 (fighting)
#         menu                          menu_bench.sh: the main menu, 40 s
#         story                         the game started; you play a story stage by hand and press Enter here when done
#       after each one: dump, the game stopped, pull
#   [SERIAL=..] tools/phone/pgo_collect.sh dump   asks the running game to write its counters now and to copy them to
#                                                 <D>/pgo (the private folder is out of adb's reach on a release build)
#   [SERIAL=..] tools/phone/pgo_collect.sh pull   <D>/pgo/libmain-*.profraw -> build/pgo/raw/<maker>-<device>/<session>.profraw
#                                                 (then deleted on the phone; KEEP_ON_PHONE=1 keeps them)
# Then: tools/pgo/merge.sh merge.
# D=/sdcard/B4S (B4S Lite: PKG=io.github.dezer04.b4s.lite D=/sdcard/B4S-Lite). PHONE=<name> overrides <maker>-<device>
# (Build.MANUFACTURER-Build.DEVICE, as Kirim Log names the files).
set -uo pipefail
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
A="$ADB -s $SERIAL"
B=$(cd "$(dirname "$0")/../.." && { pwd -W 2> /dev/null || pwd; }) # the repository (F:/... in Git Bash)
PKG=${PKG:-io.github.dezer04.b4s}
D=${D:-/sdcard/B4S}
phone() {
  [ -n "${PHONE:-}" ] && { echo "$PHONE"; return; }
  echo "$($A shell getprop ro.product.manufacturer | tr -d '\r')-$($A shell getprop ro.product.device | tr -d '\r')" |
    sed 's/[^A-Za-z0-9_.-]\+/_/g'
}

dump() {
  $A shell "mkdir -p $D/pgo && : > $D/pgo/dump-now" || return 1
  for _ in $(seq 60); do
    $A shell "[ -e $D/pgo/dump-now ]" || { echo "counters written and copied"; return 0; }
    sleep 1
  done
  echo "the game did not write its counters within 60 s (not the PGO build, or not running?)"
  $A shell "rm -f $D/pgo/dump-now"
  return 1
}

pull() {
  local dir n=0 f s
  dir=$B/build/pgo/raw/$(phone)
  mkdir -p "$dir"
  for f in $($A shell "ls $D/pgo/libmain-*.profraw 2>/dev/null" | tr -d '\r'); do
    s=$(basename "$f"); s=${s#libmain-}
    $A pull "$f" "$dir/$s" > /dev/null || { echo "pull failed: $f"; continue; }
    echo "pulled $dir/$s ($(wc -c < "$dir/$s") bytes)"
    n=$((n + 1))
    [ "${KEEP_ON_PHONE:-0}" = 1 ] || $A shell "rm -f '$f'"
  done
  echo "$n file(s)"
}

pgo_line() { # the game.log a bench saved has the PGO build's start line
  grep -q "^PGO: instrumented libmain" "$1" 2> /dev/null || echo "WARNING: $1 has no 'PGO: instrumented libmain' line: is the PGO APK installed?"
}

case "${1:-}" in
dump) dump ;;
pull) pull ;;
run)
  shift
  [ $# -gt 0 ] || set -- osaka-ringan osaka-kualitas menu
  for s in "$@"; do
    label=pgo-$s-$(date +%m%d-%H%M)
    echo "== $s ($label)"
    case "$s" in
    osaka-ringan | osaka-kualitas)
      KEEP=1 MASH=1 SERIAL=$SERIAL PKG=$PKG D=$D bash "$B/tools/phone/battle_bench.sh" "$label" "${MEASURE:-120}" \
        "B4S_PRESET=${s#osaka-}" || echo "$s: the bench stopped early (its counters are still taken)"
      pgo_line "$B/build/phone-logs/$label/game.log"
      ;;
    menu)
      KEEP=1 SERIAL=$SERIAL PKG=$PKG D=$D bash "$B/tools/phone/menu_bench.sh" "$label" 40 || echo "menu: the bench stopped early"
      pgo_line "$B/build/phone-logs/$label/game.log"
      ;;
    story)
      $A shell am force-stop "$PKG"
      $A shell am start -n "$PKG/io.github.dezer04.b4s.LauncherActivity" --ez autostart true > /dev/null
      read -r -p "play a story stage on the phone (a few minutes of battle), then press Enter here " _
      ;;
    *) echo "unknown scenario $s"; continue ;;
    esac
    dump
    $A shell am force-stop "$PKG"
    pull
  done
  ;;
*)
  sed -n 2,19p "$0"
  exit 1
  ;;
esac
