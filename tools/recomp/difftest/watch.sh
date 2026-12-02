#!/bin/bash
# Tests every lifter output that is new or changed since its last run and rebuilds results/latest.txt
# (README.md). On the test host:
#
#   tools/recomp/difftest/watch.sh [--loop SECONDS] [--bridge]
#
# Out dirs: every ~/ag/recomp/lift/out/<name>/ with a table.c, except symlinks (cur-*), superseded
# versions (leaf when leaf2 exists, all when all2 exists) and the dirs LIFT's STATUS.txt lists after
# "Obsolete:"; *noflags* dirs (flags not materialized) run with --flags-soft. leaf* runs in leaf mode,
# everything else in table mode (all its functions; callees reached through b4s_recomp_call run
# natively). --bridge also runs bridge mode for hot* dirs. A dir is re-run when its table.c or the
# harness (difftest.c) is newer than its last report. results/latest.txt gets a summary line per current
# dir, then their full reports (hot*, leaf*, the rest), bridge last.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${DT_WORK:-$HOME/ag/recomp/difftest}
LIFT_OUT=${DT_LIFT_OUT:-$HOME/ag/recomp/lift/out}
RESULTS=$WORK/results
LOOP=0
BRIDGE=0
while [ $# -gt 0 ]; do
    case $1 in
    --loop) LOOP=$2; shift 2 ;;
    --bridge) BRIDGE=1; shift ;;
    *) sed -n '2,14p' "$0"; exit 2 ;;
    esac
done
mkdir -p "$RESULTS" "$WORK/logs"

family() { echo "$1" | sed 's/[0-9]*$//'; }
version() { local v; v=$(echo "$1" | grep -o '[0-9]*$'); echo "${v:-1}"; }
superseded() { # a higher numbered version (2 or more) of the same family has a table.c
    local f v d n w
    f=$(family "$1"); v=$(version "$1")
    for d in "$LIFT_OUT"/*/; do
        n=$(basename "$d")
        [ -f "$d/table.c" ] && [ "$(family "$n")" = "$f" ] || continue
        w=$(version "$n")
        [ "$w" -ge 2 ] && [ "$w" -gt "$v" ] && return 0
    done
    return 1
}
obsolete() { # LIFT's STATUS.txt: "Obsolete: out/leaf out/all2 ..." (may span lines until a blank line)
    [ -f "$LIFT_OUT/../STATUS.txt" ] || return 1
    awk '/^Obsolete/ {on = 1} on && /^$/ {on = 0} on' "$LIFT_OUT/../STATUS.txt" |
        grep -o 'out/[A-Za-z0-9_.-]*' | grep -qx "out/$1"
}
current_dirs() { # hot* first, then leaf*
    local d n
    for d in "$LIFT_OUT"/hot*/ "$LIFT_OUT"/leaf*/ "$LIFT_OUT"/*/; do
        n=$(basename "$d")
        [ -f "$d/table.c" ] && [ ! -L "${d%/}" ] || continue # cur-* are symlinks to numbered dirs
        superseded "$n" && continue
        obsolete "$n" && continue
        echo "$n"
    done | awk '!seen[$0]++'
}

run_dir() { # name mode bridge
    local name=$1 mode=$2 bridge=$3 tag=$1
    [ "$bridge" = 1 ] && tag=$name-bridge
    local report=$RESULTS/$tag-latest.txt table=$LIFT_OUT/$name/table.c
    if [ -f "$report" ] && [ ! "$table" -nt "$report" ] && [ ! "$HERE/difftest.c" -nt "$report" ]; then
        return 0 # tested since the last change of the lifter output and of the harness
    fi
    local args=${DT_ARGS:-}
    case $name in *noflags*) args="$args --flags-soft" ;; esac # flags not materialized: compare the rest
    echo "watch: $(date +%H:%M:%S) testing $name ($mode, bridge $bridge)"
    DT_ARGS=$args DT_LATEST=0 DT_MODE=$mode DT_BRIDGE=$bridge DT_TAG=$tag "$HERE/run.sh" "$LIFT_OUT/$name" \
        > "$WORK/logs/$tag.log" 2>&1 || { echo "watch: $tag failed, see logs/$tag.log"; tail -3 "$WORK/logs/$tag.log"; }
}

compose_latest() {
    local tmp=$RESULTS/latest.txt.tmp dirs r t
    dirs=$(current_dirs)
    {
        echo "B4S difftest: latest results per lifter output ($(date '+%Y-%m-%d %H:%M'))"
        echo "Summary per current lifter output, then each one's full report (failure groups with a minimal"
        echo "reproducer, its disassembly and generated C, rerun commands). Superseded outputs are left out."
        echo
        for suffix in "" "-bridge"; do
            for n in $dirs; do
                r=$RESULTS/$n$suffix-latest.txt
                [ -f "$r" ] && printf '  %-20s %s\n' "$n$suffix" "$(sed -n 3p "$r")"
            done
        done
        for suffix in "" "-bridge"; do
            for n in $dirs; do
                r=$RESULTS/$n$suffix-latest.txt
                [ -f "$r" ] || continue
                echo
                echo "################################################################################"
                cat "$r"
            done
        done
    } > "$tmp"
    mv "$tmp" "$RESULTS/latest.txt"
}

while :; do
    for name in $(current_dirs); do
        case $name in
        leaf*) run_dir "$name" leaf 0 ;;
        *) run_dir "$name" table 0 ;;
        esac
        case $name in hot*) [ "$BRIDGE" = 1 ] && run_dir "$name" table 1 ;; esac
    done
    compose_latest
    [ "$LOOP" -gt 0 ] || break
    sleep "$LOOP"
done
