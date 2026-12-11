#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/pad_route_test.c on a Linux PC (or WSL): "2 pemain: sentuh + gamepad"
# (runtime/pcport/runtime_pad.c touch_port; B4S, 2026-12-11, owner): which user the on-screen controls and the gamepad play
# with B4S_TOUCH_PORT=1, then 2 and off while playing (runtime_pad_set_touch_port), port.2= in basara.ini ignored in the
# mode and honoured without it, a second pad, the buzz, user 2's touch points. A fake SDL with gamepads is in the test.
# Takes ~6 s; exit status 1 if a read is wrong.
#
#   bash tools/bench/pad_route_test.sh     (from the repository; SRC=<B4S-Android> elsewhere,
#                                           SDL_INCLUDE=<SDL3 include folder>, default the U3Wii-Android copy)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
SDL_INCLUDE=${SDL_INCLUDE:-$SRC/../U3Wii-Android/third_party/deps/SDL/include}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
"$CC" -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -pthread -I"$SRC/runtime/pcport" \
  -I"$SRC/runtime/b4s" -I"$SDL_INCLUDE" -DPAD_C="\"$SRC/runtime/pcport/runtime_pad.c\"" \
  "$SRC/tools/bench/pad_route_test.c" -o "$OUT/pad_route_test"
TMPDIR=$OUT "$OUT/pad_route_test"
