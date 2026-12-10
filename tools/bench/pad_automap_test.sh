#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/pad_automap_test.c on a Linux PC (or WSL): the gamepad mappings B4S adds for the
# Android pads SDL maps badly or not at all (runtime/pcport/pad_automap.h; docs/research/gamepad-otg-2026-12-10.md): a
# generic USB pad with numbered buttons, L2/R2 keys, the 0xFFFFFFFF button mask, and the pads it must leave alone.
# Pure C, no SDL. Takes < 1 s; exit status 1 if a case differs.
#
#   bash tools/bench/pad_automap_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
"$CC" -O1 -Wall -Wextra -Werror -I"$SRC/runtime/pcport" "$SRC/tools/bench/pad_automap_test.c" -o "$OUT/pad_automap_test"
"$OUT/pad_automap_test"
