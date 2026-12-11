#!/usr/bin/env bash
# B4S-Android: builds tools/bench/audio_resume_test.c on a Linux PC (WSL is fine) and runs its scenarios with the
# defaults and with the switches off (docs/research/audio-resume-delay-2026-12-11.md):
#   pause      the resume drops the pause's backlog (B4S_AUDIO_RESUME_FLUSH), no latency guard drop in normal play;
#   stall      a device that starts 1 s late, then stalls 1 s: the latency guard's drop (B4S_AUDIO_LATENCY_GUARD);
#   slips      one missed device pull a second for 20 s: the guard's pace keeps the delay bounded;
#   drift      a device clock 1 % slow, fastdrift 1 % fast, for 20 s: the pace follows, no underrun, nothing dropped.
# Real time: about 3.5 min. The "audio queue" line comes every 5 s here (GUARD_REPORT_NS; 60 s in the app).
#
#   SDL=<SDL3 source tree, e.g. u3wii/third_party/deps/SDL> [SRC=<a tree with runtime/>] [OUT=<dir>] bash tools/bench/audio_resume_test.sh
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
SDL=${SDL:?SDL3 source tree (its include/ is used)}
OUT=${OUT:-/tmp/b4s-audio-resume}
mkdir -p "$OUT"
CC=${CC:-clang}
"$CC" -O2 -g -std=gnu11 -Wall -Wno-unused-function -DGUARD_REPORT_NS=5000000000ull -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" -I"$SDL/include" \
  "$SRC/tools/bench/audio_resume_test.c" -lm -lpthread -o "$OUT/audio_resume_test"
T="$OUT/audio_resume_test"
clean=(env -u B4S_AUDIO_RESUME_FLUSH -u B4S_AUDIO_LATENCY_GUARD -u B4S_AUDIO_LATENCY_GUARD_MS)
echo "== pause, defaults"
"${clean[@]}" "$T" pause
echo "== pause, B4S_AUDIO_RESUME_FLUSH=0 B4S_AUDIO_LATENCY_GUARD=0"
"${clean[@]}" B4S_AUDIO_RESUME_FLUSH=0 B4S_AUDIO_LATENCY_GUARD=0 "$T" pause expect-late
for s in stall slips drift fastdrift; do
  echo "== $s, defaults"
  "${clean[@]}" "$T" $s
  echo "== $s, B4S_AUDIO_LATENCY_GUARD=0"
  "${clean[@]}" B4S_AUDIO_LATENCY_GUARD=0 "$T" $s expect-late
done
echo "OK: the resume and the latency guard keep the sound on time; without them it stays late"
