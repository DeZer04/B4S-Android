#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/tex_mem_test.cpp on a Linux PC (or WSL): the low-memory texture mode's
# policy (TexMem::SkipLevels: B4S_TEX_MEM_MIN / B4S_TEX_MEM_CAP on the sizes in the Mali tester's log) and its level
# mapping (HostLevelRange, HostMinLod; docs/research/mali-texture-memory.md). Takes ~1 s; exit status 1 on a failure.
#
#   bash tools/bench/tex_mem_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CXX=${CXX:-c++}
"$CXX" -std=c++20 -O1 -Wall -Wextra -I"$SRC/runtime/gpu/shadps4" "$SRC/tools/bench/tex_mem_test.cpp" -o "$OUT/tex_mem_test"
"$OUT/tex_mem_test"
