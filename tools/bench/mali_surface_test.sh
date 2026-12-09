#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/mali_surface_test.cpp on a Linux PC (or WSL): the swapchain size a Mali gets
# for a screen-sized surface (B4S_MALI_SURFACE, docs/research/mali-0x88-native-surface-2026-12-09.md), and that the
# app's own fixed size passes through it. Takes ~1 s; exit status 1 on a failure.
#
#   bash tools/bench/mali_surface_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CXX=${CXX:-c++}
"$CXX" -std=c++20 -O1 -Wall -Wextra -I"$SRC/runtime/gpu/shadps4" "$SRC/tools/bench/mali_surface_test.cpp" -o "$OUT/mali_surface_test"
"$OUT/mali_surface_test"
