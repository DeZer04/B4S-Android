#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/nan_export_test.cpp on a Linux PC (or WSL): B4S_NAN_EXPORT's choice per
# GPU and setting, the fixed-point targets it applies to, the cache folder suffix, and the colour buffer model of the
# Mali flood (docs/research/effect-flood-2026-12-09.md). Takes ~1 s; exit status 1 on a failure.
#
#   bash tools/bench/nan_export_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CXX=${CXX:-c++}
"$CXX" -std=c++20 -O1 -Wall -Wextra -I"$SRC/runtime/gpu/shadps4" "$SRC/tools/bench/nan_export_test.cpp" -o "$OUT/nan_export_test"
SRC="$SRC" "$OUT/nan_export_test"
