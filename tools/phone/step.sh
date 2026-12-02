#!/usr/bin/env bash
# One step of driving a running b4s_gpu by hand: press a button (or "none"), wait N seconds of game
# log time, save a screenshot (build/shots/<name>.png; FULL=1 for full size), print the newest GPU
# stats line.   usage: step.sh <button|none> <seconds> <name> [hold seconds=0.7]
B=F:/basara_work/B4S-Android
LOG=$(ls -t "$B"/build/gpu-2026*.log | head -1)
[ "$1" != none ] && bash "$B/tools/phone/pad.sh" "$1" "${4:-0.7}"
t0=$(tail -1 "$LOG" | awk '{print int($1)}')
until tail -1 "$LOG" | awk -v t="$t0" -v w="$2" '{exit !($1 >= t + w)}'; do sleep 1; done
bash "$B/tools/phone/shot.sh" "$3" > /dev/null
grep "GPU stats" "$LOG" | tail -1
