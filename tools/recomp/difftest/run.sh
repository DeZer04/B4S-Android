#!/bin/bash
# Differential tests of the lifter's generated C against the original x86-64 code (README.md).
#
#   tools/recomp/difftest/run.sh <lift out dir> [function list]
#
# Runs on an x86-64 Linux host (the test box: WSL Ubuntu on rn4qsla). Compiles every *.c under the out dir
# for x86-64 together with the harness, builds the candidate list (default: the leaf functions of the
# generated table, see pick.py) unless one is given, runs them in parallel and writes
#   $DT_WORK/results/<tag>-<time>.{jsonl,txt}  and  results/latest.{jsonl,txt} (+ <tag>-latest.*)
#
# Environment: DT_WORK (~/ag/recomp/difftest), DT_GAME (~/ag/recomp/game: boot-linked.bin, eboot.bin),
#   DT_JOBS (12), DT_CC_JOBS (compiles at once; DT_JOBS), DT_SEEDS (24), DT_MODE (leaf | all | table),
#   DT_TAG (out dir name), DT_CC (clang), DT_CXX (clang++),
#   DT_GEN_CFLAGS (-O2 -ffp-contract=off -fno-strict-aliasing -fno-math-errno -fwrapv), DT_ARGS (extra
#   difftest options), DT_INCLUDE (include dirs first, space separated; default: the out dir, then the
#   newest ~/ag/recomp/lift/src*/runtime/recomp/include not newer than the out dir's table.c), DT_PYLIB (capstone; $DT_WORK/pylib), DT_LATEST (1:
#   also update results/latest.*), DT_BRIDGE=1 (bridge mode: the generated side runs through
#   runtime/b4s/recomp_bridge.cpp, see README.md; tag <out>-bridge, latest.* left alone).
set -euo pipefail

[ $# -ge 1 ] || { sed -n '2,17p' "$0"; exit 2; }
OUT=$(realpath "$1")
LIST=${2:+$(realpath "$2")}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
WORK=${DT_WORK:-$HOME/ag/recomp/difftest}
GAME=${DT_GAME:-$HOME/ag/recomp/game}
JOBS=${DT_JOBS:-12}
SEEDS=${DT_SEEDS:-24}
MODE=${DT_MODE:-leaf}
BRIDGE=${DT_BRIDGE:-0}
if [ "$BRIDGE" = 1 ]; then
    TAG=${DT_TAG:-$(basename "$OUT")-bridge}
    DT_LATEST=${DT_LATEST:-0}
else
    TAG=${DT_TAG:-$(basename "$OUT")}
fi
CC=${DT_CC:-clang}
CXX=${DT_CXX:-clang++}
GEN_CFLAGS=${DT_GEN_CFLAGS:--O2 -ffp-contract=off -fno-strict-aliasing -fno-math-errno -fwrapv}
PYLIB=${DT_PYLIB:-$WORK/pylib}
BUILD=$WORK/build/$TAG
RESULTS=$WORK/results
OBJ=$WORK/build/obj # objects of generated files, shared by all tags (keyed by source path and flags)
mkdir -p "$BUILD" "$OBJ" "$RESULTS"
export PYTHONPATH=$PYLIB
export DT_CAPSTONE=${DT_CAPSTONE:-$PYLIB/capstone/lib/libcapstone.so} # misaligned-access check

# LIFT's semantics header (b4s_x86_ops.h) as of the out dir's generation: its src*/ copies are versions
LIFT_INC=""
for d in $(ls -d "$HOME"/ag/recomp/lift/src*/runtime/recomp/include 2>/dev/null); do
    h=$d/b4s_x86_ops.h
    [ -f "$h" ] || continue
    if [ ! -f "$OUT/table.c" ] || [ ! "$h" -nt "$OUT/table.c" ]; then
        if [ -z "$LIFT_INC" ] || [ "$h" -nt "$LIFT_INC/b4s_x86_ops.h" ]; then LIFT_INC=$d; fi
    fi
done
INC=()
for d in ${DT_INCLUDE:-} "$OUT" "$OUT/include" $LIFT_INC "$REPO/runtime/recomp/include"; do
    [ -d "$d" ] && INC+=(-I"$d")
done
echo "difftest: includes ${INC[*]}"
[ -f "$OUT/cflags.txt" ] && GEN_CFLAGS="$GEN_CFLAGS $(cat "$OUT/cflags.txt")"

# 1. facts about every eboot function (leaf, undefined flags at return, globals)
CAND=$WORK/candidates.jsonl
if [ ! -s "$CAND" ] || [ "$GAME/eboot.bin" -nt "$CAND" ] || [ "$HERE/candidates.py" -nt "$CAND" ]; then
    echo "difftest: analysing the eboot's functions (candidates.jsonl)"
    nice python3 "$HERE/candidates.py" "$GAME/eboot.bin" "$CAND.tmp" && mv "$CAND.tmp" "$CAND"
fi

# 2. compile the generated C (incremental) and the harness
find "$OUT" -name '*.c' | sort > "$BUILD/sources.txt"
[ -s "$BUILD/sources.txt" ] || { echo "difftest: no .c files under $OUT"; exit 1; }
FLAGSUM=$(echo "$CC $GEN_CFLAGS ${INC[*]}" | md5sum | cut -c1-8)
export CC GEN_CFLAGS OBJ FLAGSUM
export INCS="${INC[*]}"
compile_one() {
    local src=$1 obj
    obj=$OBJ/$(echo "$src" | md5sum | cut -c1-12)-$FLAGSUM.o
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
        # shellcheck disable=SC2086
        $CC $GEN_CFLAGS $INCS -w -c "$src" -o "$obj.$$.tmp" 2> "$obj.log" && mv "$obj.$$.tmp" "$obj" || {
            echo "difftest: compile failed: $src (log $obj.log)" >&2; head -3 "$obj.log" >&2; return 1; }
    fi
    echo "$obj"
}
export -f compile_one
echo "difftest: compiling $(wc -l < "$BUILD/sources.txt") generated files with ${DT_CC_JOBS:-$JOBS} jobs"
nice -n 10 xargs -P "${DT_CC_JOBS:-$JOBS}" -I{} bash -c 'compile_one "$@"' _ {} < "$BUILD/sources.txt" > "$BUILD/objects.txt"
BIN=$BUILD/difftest
# the harness and the bridge use this repo's contract header (the newest ABI; older modules are a prefix)
HINC=(-I"$REPO/runtime/recomp/include" "${INC[@]}")
$CC -c "$HERE/dt_tramp.S" -o "$BUILD/dt_tramp.o"
if [ "$BRIDGE" = 1 ]; then
    # runtime/b4s/recomp_bridge.cpp against tools/recomp/bridge_test's FEX stand-in, glue in dt_bridge.cpp
    BINC=(-I"$REPO/tools/recomp/bridge_test" -I"$REPO/runtime/b4s" "${HINC[@]}")
    $CC -O2 -g -Wall -DDT_BRIDGE "${BINC[@]}" -c "$HERE/difftest.c" -o "$BUILD/difftest.o"
    $CXX -std=c++20 -O1 -g -DB4S_RECOMP_BRIDGE_TEST "${BINC[@]}" -c "$REPO/runtime/b4s/recomp_bridge.cpp" -o "$BUILD/recomp_bridge.o"
    $CXX -std=c++20 -O1 -g -Wall -DB4S_RECOMP_BRIDGE_TEST "${BINC[@]}" -c "$HERE/dt_bridge.cpp" -o "$BUILD/dt_bridge.o"
    # shellcheck disable=SC2046
    $CXX -o "$BIN" "$BUILD/difftest.o" "$BUILD/dt_tramp.o" "$BUILD/recomp_bridge.o" "$BUILD/dt_bridge.o" \
        $(cat "$BUILD/objects.txt") -lm -ldl -lpthread
else
    $CC -O2 -g -Wall "${HINC[@]}" -c "$HERE/difftest.c" -o "$BUILD/difftest.o"
    # shellcheck disable=SC2046
    $CC -o "$BIN" "$BUILD/difftest.o" "$BUILD/dt_tramp.o" $(cat "$BUILD/objects.txt") -lm -ldl
fi

# 3. what to test
"$BIN" --print-table > "$BUILD/table.txt"
MANIFEST=$(find "$OUT" -maxdepth 2 -name 'manifest.jsonl' -size +0 | head -1)
PICK=(--candidates "$CAND" --table "$BUILD/table.txt")
[ -n "$MANIFEST" ] && PICK+=(--manifest "$MANIFEST")
[ "$BRIDGE" = 1 ] && [ -n "$MANIFEST" ] && PICK+=(--skip-escapes "$MANIFEST")
if [ -n "$LIST" ]; then
    python3 "$HERE/pick.py" "${PICK[@]}" --mode list --list "$LIST" > "$BUILD/list.txt"
else
    python3 "$HERE/pick.py" "${PICK[@]}" --mode "$MODE" > "$BUILD/list.txt"
fi
echo "difftest: $(wc -l < "$BUILD/table.txt") functions in the table, testing $(wc -l < "$BUILD/list.txt") ($MODE)"

# 4. run
STAMP=$(date +%Y%m%d-%H%M%S)
RES=$RESULTS/$TAG-$STAMP
# shellcheck disable=SC2086
nice -n 5 "$BIN" --image "$GAME/boot-linked.bin" --list "$BUILD/list.txt" --jobs "$JOBS" --seeds "$SEEDS" \
    --out "$RES.jsonl" ${DT_ARGS:-}
python3 "$HERE/summarize.py" "$RES.jsonl" --candidates "$CAND" --image "$GAME/boot-linked.bin" \
    --out-dir "$OUT" --tag "$TAG" --seeds "$SEEDS" --bin "$BIN" ${MANIFEST:+--manifest "$MANIFEST"} > "$RES.txt"
cp "$RES.jsonl" "$RESULTS/$TAG-latest.jsonl"
cp "$RES.txt" "$RESULTS/$TAG-latest.txt"
if [ "${DT_LATEST:-1}" = 1 ]; then
    cp "$RES.jsonl" "$RESULTS/latest.jsonl"
    cp "$RES.txt" "$RESULTS/latest.txt"
fi
sed -n '1,25p' "$RES.txt"
echo "difftest: report $RES.txt"
