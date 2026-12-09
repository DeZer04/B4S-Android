#!/usr/bin/env bash
# B4S-Android (GPL-2.0-or-later): builds and runs the missing-movie test (movie_skip_test.cpp, movie_file_host.c) on a
# Linux PC (gcc or clang, C++20), with AddressSanitizer and UBSan, once with B4S_MOVIE_MISSING unset (= skip) and once
# with =off. No game data.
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
$CXX $SAN "$T/obj/skip.o" "$T/obj/file.o" -lpthread -o "$T/movie_skip_test"
status=0
for mode in default off; do
    rm -rf "${T:?}/$mode"
    mkdir -p "$T/$mode"
    echo "=== B4S_MOVIE_MISSING=$mode"
    if [ "$mode" = default ]; then
        (unset B4S_MOVIE_MISSING; "$T/movie_skip_test" "$T/$mode") || status=1
    else
        B4S_MOVIE_MISSING=$mode "$T/movie_skip_test" "$T/$mode" || status=1
    fi
done
exit $status
