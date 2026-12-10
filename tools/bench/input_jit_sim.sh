#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/input_jit_sim.cpp on a Linux PC (or WSL): B4S_INPUT_JIT's decision code
# (runtime/b4s/input_jit.h) in a model of the game's frame path (docs/research/input-latency-2026-12-10.md), each
# scenario with the JIT off and on. Takes ~1 s; exit status 1 if a check fails.
#
#   bash tools/bench/input_jit_sim.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CXX=${CXX:-c++}
"$CXX" -std=c++17 -O2 -Wall -Wextra -I"$SRC/runtime/b4s" "$SRC/tools/bench/input_jit_sim.cpp" -o "$OUT/input_jit_sim"
"$OUT/input_jit_sim"
