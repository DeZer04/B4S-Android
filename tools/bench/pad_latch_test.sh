#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/pad_latch_test.c on a Linux PC (or WSL): the pad's press/release
# latch (runtime/pcport/runtime_pad.c, B4S_PAD_BUFFERED; docs/research/input-path.md) with presses between two
# of the game's reads from the on-screen controls, the gamepad, the keyboard and the pad file; once with the
# latch (every press reaches a read) and once without it (B4S_PAD_BUFFERED=0: the same presses are missed and
# counted). Takes ~3 s; exit status 1 if a read is wrong.
#
#   bash tools/bench/pad_latch_test.sh     (from the repository; SRC=<B4S-Android> elsewhere,
#                                           SDL_INCLUDE=<SDL3 include folder>, default the U3Wii-Android copy)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
SDL_INCLUDE=${SDL_INCLUDE:-$SRC/../U3Wii-Android/third_party/deps/SDL/include}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
"$CC" -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -pthread -I"$SRC/runtime/pcport" \
  -I"$SRC/runtime/b4s" -I"$SDL_INCLUDE" -DPAD_C="\"$SRC/runtime/pcport/runtime_pad.c\"" \
  "$SRC/tools/bench/pad_latch_test.c" "$SRC/runtime/b4s/sdl_headless.c" -o "$OUT/pad_latch_test"
status=0
TMPDIR=$OUT "$OUT/pad_latch_test" latch || status=1
TMPDIR=$OUT "$OUT/pad_latch_test" plain || status=1
exit $status
