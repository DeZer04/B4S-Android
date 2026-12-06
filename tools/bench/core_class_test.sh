#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/core_class_test.c on a Linux PC (or WSL) with 8 CPUs or more: the core
# classes (runtime/b4s/cpu_cores.c: cpu_capacity, else cpuinfo_max_freq; B4S_CORE_CLASS) and the thread placement
# on them (runtime/b4s/thread_placement.c: kept threads, few fast cores, B4S_NARROW_PLACE; docs/research/
# thread-budget.md §9) on fake sysfs trees of the Poco X6, the Helio G99, the Snapdragon 732G, an all-equal 8-core
# phone and the 8 Elite. Takes ~1 s; exit status 1 if a class, a set, a pool size or a thread's CPUs is wrong.
#
#   bash tools/bench/core_class_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
"$CC" -O1 -Wall -Wextra -Wno-unused-parameter -pthread -I"$SRC/runtime/pcport" -I"$SRC/runtime/b4s" \
  -DB4S_CPU_SYSFS='getenv("B4S_TEST_SYSFS")' "$SRC/tools/bench/core_class_test.c" "$SRC/runtime/b4s/cpu_cores.c" \
  "$SRC/runtime/b4s/thread_placement.c" -o "$OUT/core_class_test"
TMPDIR=$OUT "$OUT/core_class_test"
