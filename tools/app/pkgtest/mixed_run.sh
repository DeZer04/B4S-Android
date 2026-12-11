#!/usr/bin/env bash
# B4S-Android (GPL-2.0-or-later): the mixed game source's Linux test (B4S, 2026-12-11; docs/research/mixed-source-2026-12-11.md).
# Builds runtime/b4s/pkgfs.c and tools/app/pkgtest/mixed_test.c (with runtime/pcport/runtime_file.c) and runs it on the
# made-up data of `PkgTest mixed-selftest <dir>` (no game data): the base folder + update .pkg, base .pkg + update
# folder and two-folder indexes, the two packages' version 1 index (as before), the plain game folder mode, and a
# BB_MODS_DIR file over a folder layer's; then pkgfs_test.c on the same packages-only index (unchanged). ASan + UBSan by
# default (SAN= to build without).
#
#   java -cp classes PkgTest mixed-selftest <dir>          (Windows or Linux, JDK 17+)
#   tools/app/pkgtest/mixed_run.sh <dir> [work dir]        (Linux/WSL: cc, zlib)
set -euo pipefail
R=$(cd "$(dirname "$0")/../../.." && pwd)
D=$1
T=${2:-$(mktemp -d)}
CC=${CC:-cc}
SAN=${SAN--fsanitize=address,undefined -fno-omit-frame-pointer}
mkdir -p "$T"
# shellcheck disable=SC2086
$CC -std=gnu11 -O1 -g $SAN -Wall -Wextra -I "$R/runtime/b4s" -c "$R/runtime/b4s/pkgfs.c" -o "$T/pkgfs.o"
# shellcheck disable=SC2086
$CC -std=gnu11 -O1 -g $SAN -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
    -I "$R/runtime/pcport" -I "$R/runtime/b4s" -c "$R/tools/app/pkgtest/mixed_test.c" -o "$T/mixed_test.o"
# shellcheck disable=SC2086
$CC $SAN "$T/mixed_test.o" "$T/pkgfs.o" -lz -lpthread -o "$T/mixed_test"
# shellcheck disable=SC2086
$CC -O1 -g $SAN -Wall -Wextra -I "$R/runtime/b4s" "$R/tools/app/pkgtest/pkgfs_test.c" -lz -lpthread -o "$T/pkgfs_test"
status=0
for mode in pkg fp pf ff folder; do
    echo "=== $mode"
    (unset BB_MODS_DIR B4S_PKG_DISK_CACHE; "$T/mixed_test" "$mode" "$D") || status=1
done
for mode in fp folder; do
    echo "=== $mode, BB_MODS_DIR"
    (unset B4S_PKG_DISK_CACHE; BB_MODS_DIR="$D/mods" "$T/mixed_test" "$mode" "$D") || status=1
done
echo "=== fp, disk cache on (only the package layer is cached)"
rm -rf "${T:?}/dc"
(unset BB_MODS_DIR; B4S_PKG_DISK_CACHE="$T/dc" B4S_PKG_DISK_CACHE_MB=64 "$T/mixed_test" fp "$D") || status=1
echo "=== pkgfs_test.c on the packages-only index (version 1)"
"$T/pkgfs_test" "$D" || status=1
exit $status
