#!/usr/bin/env bash
# tools/ndraw/test/run.sh: runtime/b4s/ndraw_stats.cpp on a synthetic frame (test_ndraw.cpp) on a Linux
# x86-64 machine with clang and python3, then tools/ndraw/ndraw_decode.py on the capture it wrote: the
# runtime's per-frame lines must match the decoder's (the first captured frame's "also in the previous
# frame" counts excepted: the decoder has no frame before it) and the counts test_ndraw.cpp expects.
# Then BB_EARLY_LABEL: runtime/gpu/shim/bbport_frame_memory.cpp on a fake image and sRender
# (test_frame_memory.cpp), and the model of the early labels against the game's frame protocol
# (early_label_sim.py). Then B4S_NDRAW_NATIVE=1/m2/mesh on the guest side (test_marker.cpp, test_native.cpp), the
# descriptor-set cache (test_desc_cache.cpp), the walk's native runs (test_walk.cpp, B4S_NDRAW_NATIVE=mesh) and the
# pipeline-selection memo's parts (test_select_memo.cpp, B4S_SELECT_MEMO). With
# GAME_CODE set (a blob of game_code.py), test_viewport.cpp, test_lcue.cpp and test_walk.cpp against the game's own
# executor 0xdbf170 also run.
# OUT (default /tmp/b4s-ndraw-test) holds the build and the capture.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/tmp/b4s-ndraw-test}
rm -rf "$OUT"
mkdir -p "$OUT"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -DB4S_NDRAW_TEST \
  -I"$ROOT/runtime/b4s" -I"$ROOT/runtime/recomp/include" \
  "$ROOT/runtime/b4s/ndraw_stats.cpp" "$HERE/test_ndraw.cpp" -o "$OUT/test_ndraw" -lpthread
"$OUT/test_ndraw" "$OUT" > "$OUT/runtime.log"
cat "$OUT/runtime.log"
capture=$(ls "$OUT"/ndraw-[0-9]*.bin)
python3 -I "$ROOT/tools/ndraw/ndraw_decode.py" "$capture" --draws --objects 3 > "$OUT/decode.log"
cat "$OUT/decode.log"
python3 -I - "$OUT/runtime.log" "$OUT/decode.log" <<'PY'
import re, sys
def frames(path):
    out = {}
    for line in open(path):
        m = re.search(r'ndraw-frame (\d+): (.*)', line)
        if m:
            out[int(m.group(1))] = dict(kv.split('=') for kv in m.group(2).replace('|', '').split())
    return out
runtime, decoded = frames(sys.argv[1]), frames(sys.argv[2])
expect = {}
for line in open(sys.argv[1]):
    m = re.match(r'expect frame (\d+): (.*)', line)
    if m:
        expect[int(m.group(1))] = dict(kv.split('=') for kv in m.group(2).split())
bad = 0
for n, values in expect.items():
    for k, v in values.items():
        if runtime[n].get(k) != v:
            print(f'FAIL frame {n}: {k}={runtime[n].get(k)}, expected {v}')
            bad += 1
first = min(decoded)
for n, d in decoded.items():
    for k, v in d.items():
        r = runtime[n].get(k)
        if '/' in v and n == first:  # distinct/prev/transient/uses: no previous frame in the capture
            r, v = r.split('/'), v.split('/')
            r[1] = v[1] = '-'
        if r != v:
            print(f'FAIL frame {n}: {k}: runtime {r}, decoder {v}')
            bad += 1
print(f'{"FAILED" if bad else "passed"}: {len(decoded)} captured frames compared ({sorted(decoded)}), '
      f'{len(expect)} frames checked against the expected counts, {bad} differences')
sys.exit(1 if bad else 0)
PY

echo "== B4S_NDRAW_PASSES: the pass dump"
python3 -I "$ROOT/tools/ndraw/ndraw_passes.py" "$(ls "$OUT"/ndraw-passes-*.bin)" --extract "$OUT/passes" > "$OUT/passes.log"
cat "$OUT/passes.log"
python3 -I - "$OUT/runtime.log" "$OUT/passes.log" <<'PY'
import re, sys
want = sorted(l.split('expect pass: ', 1)[1].strip() for l in open(sys.argv[1]) if l.startswith('expect pass: '))
got = sorted(re.sub(r'^pass \d+: key=0x[0-9a-f]+ ', '', l.strip()) for l in open(sys.argv[2]) if l.startswith('pass '))
bad = [f'FAIL pass: expected {w}' for w in want if w not in got] + [f'FAIL pass: unexpected {g}' for g in got if g not in want]
print('\n'.join(bad) if bad else f'passed: {len(got)} passes in the dump as expected')
sys.exit(1 if bad else 0)
PY

echo "== BB_EARLY_LABEL: the frame memory classification"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  "$ROOT/runtime/gpu/shim/bbport_frame_memory.cpp" "$HERE/test_frame_memory.cpp" -o "$OUT/test_frame_memory" -lpthread
"$OUT/test_frame_memory"
echo "== BB_EARLY_LABEL: the model"
python3 -I "$HERE/early_label_sim.py"

echo "== B4S_NDRAW_NATIVE: the marker"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -DB4S_NDRAW_TEST \
  -I"$ROOT/runtime/b4s" -I"$ROOT/runtime/recomp/include" \
  "$ROOT/runtime/b4s/ndraw_stats.cpp" "$HERE/test_marker.cpp" -o "$OUT/test_marker" -lpthread
"$OUT/test_marker"
echo "== M2: the descriptor-set cache"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  -I"$ROOT/third_party/deps/Vulkan-Headers/include" \
  "$ROOT/runtime/gpu/shim/bbport_desc_cache.cpp" "$HERE/test_desc_cache.cpp" -o "$OUT/test_desc_cache"
"$OUT/test_desc_cache"
echo "== The shader cache's start-up guard (a warm-up that died sets the cache aside)"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  "$HERE/test_cache_guard.cpp" -o "$OUT/test_cache_guard"
"$OUT/test_cache_guard" "$OUT"
echo "== The shader cache's slot-layout pipeline records (B4S_NDRAW_NATIVE=mesh)"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  "$HERE/test_slot_cache.cpp" -o "$OUT/test_slot_cache"
"$OUT/test_slot_cache"
echo "== B4S_NDRAW_NATIVE=1: the run splitting"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -DB4S_NDRAW_TEST \
  -I"$ROOT/runtime/b4s" -I"$ROOT/runtime/recomp/include" \
  "$ROOT/runtime/b4s/ndraw_stats.cpp" "$HERE/test_native.cpp" -o "$OUT/test_native" -lpthread
"$OUT/test_native"
echo "== B4S_NDRAW_NATIVE=m2: the run splitting, passes the renderer refused"
"$OUT/test_native" m2
echo "== B4S_NDRAW_NATIVE=mesh: the run splitting, version-4 markers, runs the walk does not build"
"$OUT/test_native" mesh
"$OUT/test_native" mesh-compare
echo "== B4S_NDRAW_NATIVE=mesh: the walk's native runs decoded against its own expectations"
clang++ -std=c++20 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  "$HERE/test_walk.cpp" -o "$OUT/test_walk"
"$OUT/test_walk" - 400 1
echo "== B4S_NDRAW_NATIVE=mesh: the rings' growth (no memory back within a few frames)"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim"   "$HERE/test_ring.cpp" -o "$OUT/test_ring"
"$OUT/test_ring"
echo "== B4S_SELECT_MEMO: the register-state hash, the table, the memo's contract on a model selection, the line"
clang++ -std=c++20 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  "$HERE/test_select_memo.cpp" -o "$OUT/test_select_memo"
"$OUT/test_select_memo"
echo "== B4S_NDRAW_NATIVE on Arm Mali (B4S_NDRAW_MALI=1) and without draw-preparation workers (B4S_NDRAW_NO_WORKERS=1)"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
  "$HERE/test_ndraw_gate.cpp" -o "$OUT/test_ndraw_gate"
"$OUT/test_ndraw_gate"

echo "== B4S_NDRAW_NATIVE: viewports and scissors against the game's own 0xdc02a0"
if [ -n "${GAME_CODE:-}" ]; then
  clang++ -std=c++20 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
    "$HERE/test_viewport.cpp" -o "$OUT/test_viewport"
  "$OUT/test_viewport" "$GAME_CODE"
  echo "== B4S_NDRAW_NATIVE: the Gnmx LCUE against the game's own setters and preDraw"
  clang++ -std=c++20 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -I"$ROOT/runtime/gpu/shim" \
    "$HERE/test_lcue.cpp" -o "$OUT/test_lcue"
  "$OUT/test_lcue" "$GAME_CODE"
  echo "== B4S_NDRAW_NATIVE: the walk (the compare's expectations, the native runs' PM4) against the game's own executor"
  "$OUT/test_walk" "$GAME_CODE" 1500 1
  "$OUT/test_walk" "$GAME_CODE" 1500 2
  "$OUT/test_walk" "$GAME_CODE" 60 3 long
else
  echo "skipped: set GAME_CODE to the blob tools/ndraw/test/game_code.py writes"
fi
