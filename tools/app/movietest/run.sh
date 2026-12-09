#!/usr/bin/env bash
# B4S-Android (GPL-2.0-or-later): builds and runs the missing-movie test (movie_skip_test.cpp, movie_file_host.c) on a
# Linux PC (gcc or clang, C++20), with AddressSanitizer and UBSan, once with B4S_MOVIE_MISSING unset (= skip) and once
# with =off; B4S, 2026-12-09: the first run also checks the video watchdog (B4S_MOVIE_WATCHDOG, its default limit), and
# a third run has it off. No game data.
#
#   tools/app/movietest/run.sh [work dir]     (default: a new temporary folder)
set -euo pipefail
R=$(cd "$(dirname "$0")/../../.." && pwd)
T=${1:-$(mktemp -d)}
CC=${CC:-cc}
CXX=${CXX:-c++}
SAN=${SAN:--fsanitize=address,undefined -fno-omit-frame-pointer}
mkdir -p "$T/obj"
# shellcheck disable=SC2086
$CC -std=gnu11 -O1 -g $SAN -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
    -I "$R/runtime/pcport" -I "$R/runtime/b4s" -c "$R/tools/app/movietest/movie_file_host.c" -o "$T/obj/file.o"
# shellcheck disable=SC2086
$CXX -std=c++20 -O1 -g $SAN -Wall -Wextra -Wno-unused-parameter \
    -I "$R/tools/app/movietest/fakendk" -I "$R/runtime/b4s" -I "$R/runtime/gpu/shadps4" \
    -c "$R/tools/app/movietest/movie_skip_test.cpp" -o "$T/obj/skip.o"
# shellcheck disable=SC2086
$CXX $SAN "$T/obj/skip.o" "$T/obj/file.o" -lz -lpthread -o "$T/movie_skip_test"
status=0
for mode in default off; do
    rm -rf "${T:?}/$mode"
    mkdir -p "$T/$mode"
    echo "=== B4S_MOVIE_MISSING=$mode"
    if [ "$mode" = default ]; then
        (unset B4S_MOVIE_MISSING B4S_MOVIE_WATCHDOG B4S_MOVIE_WATCHDOG_MS B4S_MOVIE_DECODER
         "$T/movie_skip_test" "$T/$mode") || status=1
    else
        (unset B4S_MOVIE_WATCHDOG B4S_MOVIE_WATCHDOG_MS B4S_MOVIE_DECODER
         B4S_MOVIE_MISSING=$mode "$T/movie_skip_test" "$T/$mode") || status=1
    fi
done
rm -rf "${T:?}/watchdog-off"
mkdir -p "$T/watchdog-off"
echo "=== B4S_MOVIE_WATCHDOG=off"
(unset B4S_MOVIE_MISSING; B4S_MOVIE_WATCHDOG=off "$T/movie_skip_test" "$T/watchdog-off") || status=1
exit $status
