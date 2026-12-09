#!/usr/bin/env bash
# B4S-Android: builds and runs tools/bench/kbase_import_hook_test.c on a Linux x86-64 PC (or WSL): B4S_KBASE_IMPORT's
# words and flags, and the hook end to end on a stand-in driver library that calls ioctl through its PLT
# (runtime/b4s/kbase_import_hook.c, docs/research/mali-0x88-root-cause-2026-12-09.md). Takes ~1 s; exit status 1 on a
# failure.
#
#   bash tools/bench/kbase_import_hook_test.sh     (from the repository; SRC=<B4S-Android> elsewhere)
set -euo pipefail
SRC=${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}
OUT=${OUT:-$(mktemp -d)}
CC=${CC:-cc}
# The stand-in driver: named like the player's PanVK file, full RELRO and immediate binding as Android's linker does.
cat > "$OUT/x88_driver.c" <<'C'
#include <sys/ioctl.h>
int x88_driver_ioctl(int fd, unsigned long request, void *arg) { return ioctl(fd, request, arg); }
C
"$CC" -O1 -fPIC -shared -Wl,-z,now -Wl,-z,relro "$OUT/x88_driver.c" -o "$OUT/custom_x88_libvulkan_panfrost.so"
"$CC" -std=gnu11 -O1 -Wall -Wextra -DB4S_KBASE_HOOK_TEST -I"$SRC/runtime/b4s" \
  "$SRC/tools/bench/kbase_import_hook_test.c" "$SRC/runtime/b4s/kbase_import_hook.c" -ldl -o "$OUT/kbase_import_hook_test"
"$OUT/kbase_import_hook_test" "$OUT/custom_x88_libvulkan_panfrost.so"
