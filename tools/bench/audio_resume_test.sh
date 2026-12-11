#!/usr/bin/env bash
# B4S-Android: builds tools/bench/audio_resume_test.c on a Linux PC (WSL is fine) and runs it: the default build (every
# marker after a pause back at the baseline latency) and B4S_AUDIO_RESUME_FLUSH=0 (the old behaviour: ~450 ms late
# after a long pause) (docs/research/audio-resume-delay-2026-12-11.md). Real time: about 20 s.
#
#   SDL=<SDL3 source tree, e.g. u3wii/third_party/deps/SDL> [SRC=<a tree with runtime/>] [OUT=<dir>] bash tools/bench/audio_resume_test.sh
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
SDL=${SDL:?SDL3 source tree (its include/ is used)}
OUT=${OUT:-/tmp/b4s-audio-resume}
mkdir -p "$OUT"
CC=${CC:-clang}
"$CC" -O2 -g -std=gnu11 -Wall -Wno-unused-function -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" -I"$SDL/include" \
  "$SRC/tools/bench/audio_resume_test.c" -lm -lpthread -o "$OUT/audio_resume_test"
echo "== default"
env -u B4S_AUDIO_RESUME_FLUSH "$OUT/audio_resume_test"
echo "== B4S_AUDIO_RESUME_FLUSH=0"
B4S_AUDIO_RESUME_FLUSH=0 "$OUT/audio_resume_test" expect-late
echo "OK: the resume drops the backlog; without it the sound stays late"
