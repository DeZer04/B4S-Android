#!/usr/bin/env bash
# B4S-Android (GPL-2.0-or-later): builds tools/app/deduptest/dedup_test.c (runtime/pcport/runtime_file.c and
# runtime/b4s/dedupfs.c on a Linux PC; needs zlib and OpenSSL's libcrypto) and runs its self-test with a made-up
# folder (no game data): B4S_DEDUP unset, =shared and =off, and with a BB_MODS_DIR file over a file of the index; then
# the diagnostics (B4S_DEDUP_LOG + B4S_DEDUP_VERIFY, also with =shared and with B4S_DEDUP_DELAY_US; 2026-12-09,
# docs/research/lite-white-screen-2026-12-09.md).
# ASan + UBSan by default (SAN= to build without, e.g. for verify/bench on real data: SAN= OPT=-O2).
#
#   tools/app/deduptest/run.sh [work dir]          (default: a new temporary folder)
#   then, on a deduplicated folder:  <work dir>/dedup_test verify <folder> <original folder> [reads per file] [threads]
#                                    <work dir>/dedup_test bench <folder> <original folder> <files> [seconds]
set -euo pipefail
R=$(cd "$(dirname "$0")/../../.." && pwd)
T=${1:-$(mktemp -d)}
CC=${CC:-cc}
SAN=${SAN--fsanitize=address,undefined -fno-omit-frame-pointer}
OPT=${OPT:--O1 -g}
mkdir -p "$T"
# shellcheck disable=SC2086
$CC -std=gnu11 $OPT $SAN -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
    -DB4S_NO_PKGFS -I "$R/runtime/pcport" -I "$R/runtime/b4s" "$R/tools/app/deduptest/dedup_test.c" -o "$T/dedup_test" \
    -lz -lcrypto -lpthread
# shellcheck disable=SC2086
$CC -std=gnu11 $OPT $SAN -Wall -Wextra -Wno-unused-parameter \
    -DB4S_ANDROID=1 -I "$R/runtime/pcport" -I "$R/runtime/b4s" \
    "$R/runtime/pcport/runtime_file.c" "$R/runtime/b4s/pkgfs.c" "$R/runtime/b4s/dedupfs.c" \
    "$R/tools/app/deduptest/pkg_dedup_test.c" -o "$T/pkg_dedup_test" \
    -lz -lcrypto -lpthread
status=0
for mode in default shared off mods diag diag-shared diag-delay; do
    rm -rf "${T:?}/$mode"
    mkdir -p "$T/$mode"
    echo "=== $mode"
    case $mode in
        default) (unset B4S_DEDUP BB_MODS_DIR; "$T/dedup_test" selftest "$T/$mode") || status=1 ;;
        shared|off) (unset BB_MODS_DIR; B4S_DEDUP=$mode "$T/dedup_test" selftest "$T/$mode") || status=1 ;;
        mods) (unset B4S_DEDUP; BB_MODS_DIR="$T/$mode/mods" "$T/dedup_test" selftest "$T/$mode") || status=1 ;;
        diag) (unset B4S_DEDUP BB_MODS_DIR; B4S_DEDUP_LOG=1 B4S_DEDUP_VERIFY=1 "$T/dedup_test" selftest "$T/$mode") || status=1 ;;
        diag-shared) (unset BB_MODS_DIR; B4S_DEDUP=shared B4S_DEDUP_LOG=1 B4S_DEDUP_VERIFY=1 "$T/dedup_test" selftest "$T/$mode") || status=1 ;;
        diag-delay) (unset B4S_DEDUP BB_MODS_DIR; B4S_DEDUP_LOG=1 B4S_DEDUP_DELAY_US=200 "$T/dedup_test" selftest "$T/$mode") || status=1 ;;
    esac
done
for mode in pkg-default pkg-off pkg-mods pkg-diag; do
    rm -rf "${T:?}/$mode"
    mkdir -p "$T/$mode"
    echo "=== $mode"
    case $mode in
        pkg-default) (unset B4S_DEDUP BB_MODS_DIR; "$T/pkg_dedup_test" selftest "$T/$mode") || status=1 ;;
        pkg-off) (unset BB_MODS_DIR; B4S_DEDUP=off "$T/pkg_dedup_test" selftest "$T/$mode") || status=1 ;;
        pkg-mods) (unset B4S_DEDUP; BB_MODS_DIR="$T/$mode/mods" "$T/pkg_dedup_test" selftest "$T/$mode") || status=1 ;;
        pkg-diag) (unset B4S_DEDUP BB_MODS_DIR; B4S_DEDUP_LOG=1 B4S_DEDUP_VERIFY=1 "$T/pkg_dedup_test" selftest "$T/$mode") || status=1 ;;
    esac
done
for dmg in crc trunc-index short-pack wrong-setid missing-pack; do
    rm -rf "${T:?}/pkg-dmg-$dmg"
    mkdir -p "$T/pkg-dmg-$dmg"
    echo "=== pkg-damage-$dmg"
    (unset B4S_DEDUP BB_MODS_DIR; "$T/pkg_dedup_test" selftest-damage "$T/pkg-dmg-$dmg" "$dmg") || status=1
done
exit $status
