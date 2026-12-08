#!/usr/bin/env bash
# tools/recomp/bridge_test/fex/run_fex.sh: the bridge with the real FEX on a Linux x86-64 machine (rn4qsla's
# WSL): fex_harness (cpu_fex.cpp + recomp_bridge.cpp + FEXCore + fex_module.c) as a static arm64 Android binary
# under qemu-aarch64, guest code assembled from fex_guest.S with the machine's x86-64 GNU as.
#   run_fex.sh            build, then the correctness check
#   run_fex.sh count      also arm64 instructions per crossing for each scenario: qemu logs every executed
#                         instruction (-one-insn-per-tb -d exec); (count(n2) - count(n1)) / (n2 - n1)
# FEXCore and its headers come from an app build tree (SHARED, default ~/ag/b4s-ps4: src/B4S-Android and
# build/fex-android), read only. OUT (default /tmp/b4s-fex-harness), NDK (default ~/android-ndk-r28c).
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../../../.." && pwd)
RT=$ROOT/runtime
SHARED=${SHARED:-$HOME/ag/b4s-ps4}
FEX=$SHARED/src/B4S-Android/third_party/FEX
FEXB=$SHARED/build/fex-android
COMPAT=$SHARED/src/B4S-Android/patches/fex/compat/android_compat.h
OUT=${OUT:-/tmp/b4s-fex-harness}
NDK=${NDK:-$HOME/android-ndk-r28c}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
mkdir -p "$OUT"

as --64 -o "$OUT/guest.o" "$HERE/fex_guest.S"
objcopy -O binary -j .text "$OUT/guest.o" "$OUT/guest.bin"

TARGET=(--target=aarch64-linux-android30 -march=armv8.2-a)
CXXFLAGS=("${TARGET[@]}" -O2 -std=gnu++20 -fno-exceptions -Wall -Wextra -Wno-unused-parameter
  -DARCHITECTURE_arm64=1 -DFEXCORE_HAS_PRESERVE_ALL_ATTR=1 "-DFEXCORE_PRESERVE_ALL_ATTR=__attribute__((preserve_all))"
  -DFEX_DISABLE_TELEMETRY=1 -DJIT_ARM64 -I"$RT/b4s" -I"$RT/pcport" -I"$RT/recomp/include" -I"$FEX/FEXCore/include"
  -I"$FEXB/include" -I"$FEX/External/fmt/include" -I"$FEX/FEXHeaderUtils" -I"$FEX/External/unordered_dense/include")
"$BIN/clang++" "${CXXFLAGS[@]}" -include "$COMPAT" -c "$RT/b4s/cpu_fex.cpp" -o "$OUT/cpu_fex.o"
"$BIN/clang++" "${CXXFLAGS[@]}" -include "$COMPAT" -c "$RT/b4s/recomp_bridge.cpp" -o "$OUT/recomp_bridge.o"
"$BIN/clang++" "${CXXFLAGS[@]}" -c "$HERE/fex_harness.cpp" -o "$OUT/fex_harness.o"
"$BIN/clang" "${TARGET[@]}" -c "$RT/b4s/host_call.S" -o "$OUT/host_call.o"
"$BIN/clang" "${TARGET[@]}" -c "$RT/b4s/recomp_bridge.S" -o "$OUT/recomp_bridge_S.o"
"$BIN/clang" "${TARGET[@]}" -O2 -std=gnu11 -Wall -DB4S_RECOMP_TSO=1 -ffp-contract=off -fwrapv -fno-strict-aliasing \
  -I"$RT/recomp/include" -c "$HERE/fex_module.c" -o "$OUT/fex_module.o"
"$BIN/clang++" "${TARGET[@]}" -static -static-libstdc++ -o "$OUT/fex_harness" "$OUT/fex_harness.o" "$OUT/cpu_fex.o" \
  "$OUT/recomp_bridge.o" "$OUT/host_call.o" "$OUT/recomp_bridge_S.o" "$OUT/fex_module.o" \
  -Wl,--start-group "$FEXB/FEXCore/Source/libFEXCore.a" "$FEXB/FEXCore/Source/libFEXCore_Base.a" \
  "$FEXB/FEXCore/Source/libJemallocLibs.a" "$FEXB/External/rpmalloc/librpmalloc.a" "$FEXB/External/fmt/libfmt.a" \
  "$FEXB/External/xxhash/cmake_unofficial/libxxhash.a" "$FEXB/External/cephes/libcephes_128bit.a" \
  "$FEXB/External/SoftFloat-3e/libsoftfloat_3e.a" -Wl,--end-group -ldl
echo "== correctness (real FEX under qemu-aarch64 -cpu max)"
qemu-aarch64 -cpu max "$OUT/fex_harness" "$OUT/guest.bin" check 2>"$OUT/check.stderr" || {
  tail -20 "$OUT/check.stderr"
  exit 1
}

# B4S, 2026-12-06 (docs/research/crash-evm014.md): a recompiled function whose patched bytes jump into a code
# cave, called 3000 times from FEX code. 64 MiB of host stack, as the game's main thread has on the phone.
echo "== code cave: the bridge leaves the function to FEX"
qemu-aarch64 -cpu max -s 67108864 "$OUT/fex_harness" "$OUT/guest.bin" cave 3000 2>"$OUT/cave.stderr" || {
  tail -20 "$OUT/cave.stderr"
  exit 1
}
grep -E "code cave|entries patched" "$OUT/cave.stderr"
echo "== code cave, the bridge before the fix (no patch writes reported): it must stop at the nesting limit"
if qemu-aarch64 -cpu max -s 67108864 "$OUT/fex_harness" "$OUT/guest.bin" cave-old 3000 2>"$OUT/cave-old.stderr"; then
  echo "FAIL: cave-old ran to the end"
  exit 1
fi
grep -m 2 "never returned" "$OUT/cave-old.stderr" | cut -c1-240
grep "nested native activations" "$OUT/cave-old.stderr" || {
  echo "FAIL: cave-old stopped without the nesting limit"
  tail -20 "$OUT/cave-old.stderr"
  exit 1
}

# B4S, 2026-12-08 (docs/research/crash-decodeproc-2026-12-08.md): a recompiled function whose lift takes an in-body
# jump-table dispatch for a tail call (the GUI parser 0xd84090 that decodeProc runs), called 3000 times from FEX.
echo "== jump into the function's own body: FEX runs the rest as an escape"
qemu-aarch64 -cpu max -s 67108864 "$OUT/fex_harness" "$OUT/guest.bin" inbody 3000 2>"$OUT/inbody.stderr" || {
  tail -20 "$OUT/inbody.stderr"
  exit 1
}
grep -E "own body" "$OUT/inbody.stderr"
if grep -q "never returned" "$OUT/inbody.stderr"; then
  echo "FAIL: inbody stranded native activations"
  grep -m 2 "never returned" "$OUT/inbody.stderr"
  exit 1
fi
echo "== the same with B4S_RECOMP_INBODY=0 (the handoff before the fix): it must stop at the nesting limit"
if qemu-aarch64 -cpu max -s 67108864 "$OUT/fex_harness" "$OUT/guest.bin" inbody-old 3000 2>"$OUT/inbody-old.stderr"; then
  echo "FAIL: inbody-old ran to the end"
  exit 1
fi
grep -m 2 "never returned" "$OUT/inbody-old.stderr" | cut -c1-400
grep "nested native activations" "$OUT/inbody-old.stderr" || {
  echo "FAIL: inbody-old stopped without the nesting limit"
  tail -20 "$OUT/inbody-old.stderr"
  exit 1
}

if [ "${1:-}" = count ]; then
  echo "== arm64 instructions per crossing (qemu -one-insn-per-tb -d exec; n1=${N1:=200}, n2=${N2:=1200})"
  count() { # <scenario> <n>: instructions the whole run executes
    local fifo=$OUT/exec.fifo
    rm -f "$fifo"
    mkfifo "$fifo"
    grep -c '^Trace' < "$fifo" > "$OUT/count.txt" &
    local reader=$!
    qemu-aarch64 -cpu max -one-insn-per-tb -d exec,nochain -D "$fifo" "$OUT/fex_harness" "$OUT/guest.bin" "$1" "$2" \
      > /dev/null 2>&1
    wait $reader
    rm -f "$fifo"
    cat "$OUT/count.txt"
  }
  for s in fexnative fexguest nativefex hle dispatch direct; do
    a=$(count $s "$N1")
    b=$(count $s "$N2")
    awk -v s=$s -v a="$a" -v b="$b" -v n=$((N2 - N1)) 'BEGIN { printf "%-10s %8.0f instructions per iteration\n", s, (b - a) / n }'
  done
fi

if [ "${1:-}" = profile ]; then # run_fex.sh profile <scenario>: instructions per iteration by symbol
  "$BIN/llvm-nm" -n "$OUT/fex_harness" > "$OUT/syms.txt"
  prof() {
    local fifo=$OUT/exec.fifo
    rm -f "$fifo"
    mkfifo "$fifo"
    python3 "$HERE/exec_profile.py" "$OUT/syms.txt" < "$fifo" > "$OUT/prof-$2.txt" &
    local reader=$!
    qemu-aarch64 -cpu max -one-insn-per-tb -d exec,nochain -D "$fifo" "$OUT/fex_harness" "$OUT/guest.bin" "$1" "$2" \
      > /dev/null 2>&1
    wait $reader
    rm -f "$fifo"
  }
  s=${2:-fexnative}
  prof "$s" "${N1:=200}"
  prof "$s" "${N2:=1200}"
  echo "== $s: arm64 instructions per iteration by function"
  python3 - "$OUT/prof-$N1.txt" "$OUT/prof-$N2.txt" $((N2 - N1)) <<'PY'
import sys
def load(p):
    d = {}
    for line in open(p):
        n, name = line.rstrip('\n').split('\t', 1)
        d[name] = int(n)
    return d
a, b, n = load(sys.argv[1]), load(sys.argv[2]), int(sys.argv[3])
rows = sorted(((b.get(k, 0) - a.get(k, 0)) / n, k) for k in set(a) | set(b))
total = sum(r[0] for r in rows)
for per, name in reversed(rows):
    if per >= 1:
        print(f'{per:8.1f}  {name}')
print(f'{total:8.1f}  total')
PY
fi
