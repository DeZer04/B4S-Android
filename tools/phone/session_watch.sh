#!/bin/bash
# Session watcher: wall-clock timeline every 2 s, screenshots 15/45/90/150/240 s into the battle.
# Usage: session_watch.sh <serial> <out dir>   (start it before the game; ADB: another adb than the owner's)
# For sessions the owner plays by hand: it waits for the game process, then logs until it ends.
A="${ADB:-/f/android-sdk/platform-tools/adb.exe} -s $1"
L=$2; OUT=$L/timeline.txt
game_up() { $A shell "ps -A | grep -q 'dezer04.b4s:game'"; }
while game_up; do sleep 5; done
until game_up; do sleep 3; done
echo "$(date +%H:%M:%S) game up" > $OUT
t0=; shots="15 45 90 150 240"
while game_up; do
  line=$($A shell "grep -c 'GPU stats' /sdcard/B4S/logs/game.log; grep 'GPU stats' /sdcard/B4S/logs/game.log | tail -1" | tr '\n' ' ')
  echo "$(date +%H:%M:%S) $line" >> $OUT
  d=$(echo "$line" | sed -n 's/.*, \([0-9]*\) draws.*/\1/p')
  if [ -z "$t0" ] && [ -n "$d" ] && [ "$d" -ge 900 ]; then t0=$(date +%s); echo "$(date +%H:%M:%S) battle seen" >> $OUT; fi
  if [ -n "$t0" ] && [ -n "$shots" ]; then
    s=${shots%% *}
    if [ $(( $(date +%s) - t0 )) -ge $s ]; then
      MSYS_NO_PATHCONV=1 $A exec-out screencap -p > $L/battle-$s.png
      echo "$(date +%H:%M:%S) screenshot battle-$s.png" >> $OUT
      [ "$shots" = "$s" ] && shots= || shots=${shots#* }
    fi
  fi
  sleep 2
done
echo "$(date +%H:%M:%S) game gone" >> $OUT
