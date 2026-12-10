#!/usr/bin/env bash
# B4S static recompilation: compiles a folder of the lifter's generated C into the module the runtime loads
# with B4S_RECOMP=<module> (runtime/b4s/recomp_bridge.cpp; docs/research/recomp-bridge.md).
#
#   tools/recomp/build_module.sh <dir with generated .c files> [out.so]
#
# Environment:
#   NDK      Android NDK (default ~/android-ndk-r28c)
#   TARGET   android (default: arm64, API 30, ARMv8.2 like the runtime) or host (the build machine's own
#            compiler, for tools/recomp/bridge_test)
#   JOBS     parallel compiles (default 8)
#   OPT      optimization (default -O2)
#   CFLAGS_EXTRA  more compiler flags
#   EXCLUDE  "<hex image offsets>": functions to run under FEX (see below)
#   PATCHES  "<patch files>": the loader's --patches files; functions they patch are added to EXCLUDE
#   STACK_TSO  0: the lifter's rsp-based accesses (B4S_LDS/B4S_STS) are plain loads/stores, as FEX does
#            (OpcodeDispatcher IsNonTSOReg: base rsp = no TSO); 1: acquire/release. Default 0 when the
#            headers keep rbp-based frame locals apart (B4S_LDF/B4S_STF, lifter v4+), else 1 (lifter v3 put
#            them into B4S_LDS too, and a frame variable another thread writes needs acquire loads).
#   RELR     android: 1 (default) packs the relative relocations as DT_RELR (API 30+), 0 keeps .rela.dyn
#   MARCH    android -march (default armv8.2-a like the runtime; armv8.2-a+rcpc makes the TSO loads LDAPR,
#            cheaper than LDAR and what FEX uses where the cores have RCpc, as the X6's A78/A55 do: such a module
#            exports b4s_recomp_needs_lrcpc and runs only where /proc/cpuinfo has lrcpc, the launcher and the bridge
#            check it, docs/research/rcpc-2026-12-10.md; armv8-a is the
#            ARMv8.0 build, B4S_ARMV80: lock ops become calls to compiler-rt's outline helpers, LSE or LDAXR/STLXR by
#            HWCAP, and an unaligned one is emulated by FEX like the inline ones, docs/research/armv80-2026-12-10.md)
#   RECOMP_INC    the contract headers (b4s_recomp.h, the lifter's b4s_x86_ops.h; default runtime/recomp/include)
#   NOINLINE "<hex image offsets>": generated functions clang must not inline into their callers, so that every
#            native call reaches them through a `bl`/`b` the runtime's host wrappers redirect
#            (b4s_recomp_bridge_wrap; B4S_JOB_GUARD wraps 0x71bd0 and 0x179f90, docs/research/jobcrash-2026-12-10.md)
# Output: out.so (stripped; default <dir>/recomp.so), out.unstripped.so (symbols: simpleperf --symfs,
# addr2line), objects in out.obj/ (reused while a source, the headers and the flags are unchanged).
#
# Besides the generated files the module gets glue.c: b4s_recomp_call / b4s_recomp_escape as forwarders to
# what the runtime passes to b4s_recomp_module_bind after dlopen (an app's libmain.so is not in the global
# symbol scope of the libraries it opens), so the module needs nothing from the runtime at link time:
# -Wl,--no-undefined checks that only libc/libm remain undefined. Everything is hidden except
# b4s_recomp_table, b4s_recomp_abi, b4s_recomp_src (optional) and b4s_recomp_module_bind (calls between
# generated functions stay direct branches, no PLT).
#
# Flags that matter for x86 semantics (the lifter's tested set, ~/ag/recomp/lift/STATUS.txt, plus the
# module's own): -ffp-contract=off (no FMA fusion: the Jaguar rounds every mul and add), -fwrapv (wrapping
# signed arithmetic), -fno-strict-aliasing (guest memory is accessed through any type), -fno-math-errno
# (sqrt and co. as instructions), B4S_RECOMP_TSO=1 (acquire/release guest memory accesses, b4s_recomp.h).
#
# Generated code and modules are derived from the game: never commit them or put them in the APK.
set -euo pipefail
SRC=${1:?usage: build_module.sh <dir with generated .c files> [out.so]}
SRC=$(cd "$SRC" && pwd)
OUT=${2:-$SRC/recomp.so}
OUT=$(cd "$(dirname "$OUT")" && pwd)/$(basename "$OUT")
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
INC=${RECOMP_INC:-$HERE/../../runtime/recomp/include}
TARGET=${TARGET:-android}
JOBS=${JOBS:-8}
OPT=${OPT:--O2}
NDK=${NDK:-$HOME/android-ndk-r28c}
[ -f "$INC/b4s_recomp.h" ] || { echo "no contract header at $INC/b4s_recomp.h"; exit 1; }
if [ -z "${STACK_TSO:-}" ]; then
  grep -q 'B4S_LDF' "$INC/b4s_x86_ops.h" 2>/dev/null && STACK_TSO=0 || STACK_TSO=1
fi

# PATCHES="<patch files>": the loader's --patches files (BBPATCH2/G3PATCH2, krixsan's resolution and shadow
# patches). Every function of the lifter's manifest.jsonl with a patched byte goes to EXCLUDE: its native
# copy has the original bytes, and recompiled callers would reach it by a direct call.
if [ -n "${PATCHES:-}" ]; then
  [ -f "$SRC/manifest.jsonl" ] || { echo "PATCHES needs the lifter's $SRC/manifest.jsonl"; exit 1; }
  # shellcheck disable=SC2086
  patched=$(python3 -I - "$SRC/manifest.jsonl" $PATCHES <<'PY'
import bisect, json, struct, sys
funcs = sorted((int(j['off'], 16), int(j['off'], 16) + int(j['size'])) for j in map(json.loads, open(sys.argv[1])))
starts = [f[0] for f in funcs]
hit = set()
for path in sys.argv[2:]:
    with open(path, 'rb') as f:
        if f.read(8) not in (b'BBPATCH2', b'G3PATCH2'):
            sys.exit(f'{path}: not a BBPATCH2/G3PATCH2 patch file')
        base, count = struct.unpack('<QQ', f.read(16))
        for _ in range(count):
            offset, length = struct.unpack('<QQ', f.read(16))
            f.read(length)
            for a in range(offset, offset + length):
                i = bisect.bisect_right(starts, a) - 1
                if i >= 0 and a < funcs[i][1]:
                    hit.add(funcs[i][0])
print(' '.join(hex(h) for h in sorted(hit)))
PY
) || exit 1
  echo "PATCHES: functions with patched bytes: ${patched:-none}"
  EXCLUDE="${EXCLUDE:-} $patched"
fi

case "$TARGET" in
android)
  BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
  CC=("$BIN/clang" --target=aarch64-linux-android30)
  ARCH=(-march="${MARCH:-armv8.2-a}")
  LINK=(-fuse-ld=lld -Wl,-z,max-page-size=16384)
  # RELR=1 (default): the ~51k R_AARCH64_RELATIVE relocations of b4s_recomp_table & co. packed as DT_RELR
  # (bionic loads it from API 30, the module's target), 1.2 MB less in the module; RELR=0 keeps .rela.dyn.
  [ "${RELR:-1}" = 1 ] && LINK+=(-Wl,--pack-dyn-relocs=relr)
  STRIP=$BIN/llvm-strip
  NM=$BIN/llvm-nm
  ;;
host)
  CC=(clang)
  ARCH=()
  LINK=(-fuse-ld=lld)
  STRIP=$(command -v llvm-strip || command -v strip)
  NM=$(command -v llvm-nm || command -v nm)
  ;;
*) echo "TARGET is android or host"; exit 1 ;;
esac

OBJ=${OUT%.so}.obj
mkdir -p "$OBJ/log"
start=$(date +%s.%N)

# What the module exports, force-included ahead of every file (a declaration's visibility carries over to
# the definition), and the glue.
cat > "$OBJ/b4s_recomp_module.h.new" <<'EOF'
/* tools/recomp/build_module.sh: the module's exports; everything else is hidden (-fvisibility=hidden). */
#include "b4s_recomp.h"
#if !B4S_STACK_TSO && !defined(B4S_LDS)
/* STACK_TSO=0: the lifter's stack accesses as plain (possibly unaligned) loads and stores */
#define B4S_LDS(T, addr) ({ T b4s_v_; memcpy(&b4s_v_, B4S_PTR(const void, addr), sizeof(T)); b4s_v_; })
#define B4S_STS(T, addr, v) ((void)({ T b4s_v_ = (T)(v); memcpy(B4S_PTR(void, addr), &b4s_v_, sizeof(T)); }))
#endif
extern const B4SRecompEntry b4s_recomp_table[] __attribute__((visibility("default")));
extern const unsigned b4s_recomp_abi __attribute__((visibility("default")));
#ifndef B4S_RECOMP_SRC_INFO_DEFINED
#define B4S_RECOMP_SRC_INFO_DEFINED
/* Optional, proposed (runtime/b4s/recomp_bridge.h): per table entry the function's size and the FNV-1a 32
 * hash of the bytes it was lifted from, so the runtime leaves functions the loaded image differs in alone. */
typedef struct B4SRecompSrcInfo {
    uint32_t size;
    uint32_t fnv1a;
} B4SRecompSrcInfo;
#endif
extern const B4SRecompSrcInfo b4s_recomp_src[] __attribute__((visibility("default")));
#ifndef B4S_RECOMP_VARIANT_DEFINED
#define B4S_RECOMP_VARIANT_DEFINED
/* Optional (runtime/b4s/recomp_bridge.h): lifts of functions as boot patch files leave them; the runtime
 * picks per offset the candidate whose hash matches the loaded image. */
typedef struct B4SRecompVariant {
    uint64_t image_offset;
    uint32_t size;
    uint32_t fnv1a;
    void (*fn)(B4SRecompCtx *c);
    const char *label;
} B4SRecompVariant;
#endif
extern const B4SRecompVariant b4s_recomp_variants[] __attribute__((visibility("default")));
EOF
cat > "$OBJ/glue.c.new" <<'EOF'
/* tools/recomp/build_module.sh: the runtime's entry points, bound after dlopen (runtime/b4s/recomp_bridge.cpp). */
typedef void (*B4SRecompRuntimeFn)(B4SRecompCtx *c, uint64_t address);
static B4SRecompRuntimeFn bound_call, bound_escape;
__attribute__((visibility("default"))) void b4s_recomp_module_bind(B4SRecompRuntimeFn call, B4SRecompRuntimeFn escape) {
    bound_call = call;
    bound_escape = escape;
}
void b4s_recomp_call(B4SRecompCtx *c, uint64_t target) { bound_call(c, target); }
void b4s_recomp_escape(B4SRecompCtx *c, uint64_t rip) { bound_escape(c, rip); }
/* CPU features the code needs beyond the runtime's own (LSE): one export b4s_recomp_needs_<name> each, <name> as
 * /proc/cpuinfo spells it. The launcher (DeviceInfo.moduleNeeds, from the dynamic symbols) and the bridge (HWCAP) refuse
 * the module on a phone without it. Only features older modules lacked, so their builds stay bit-identical. */
#if defined(__aarch64__) && defined(__ARM_FEATURE_RCPC)
__attribute__((visibility("default"))) const unsigned char b4s_recomp_needs_lrcpc = 1; /* LDAPR: MARCH=...+rcpc */
#endif
EOF
for f in b4s_recomp_module.h glue.c; do
  cmp -s "$OBJ/$f.new" "$OBJ/$f" 2>/dev/null && rm "$OBJ/$f.new" || mv "$OBJ/$f.new" "$OBJ/$f"
done

CFLAGS=("${ARCH[@]}" "$OPT" -g0 -std=gnu11 -fPIC -fvisibility=hidden -DB4S_RECOMP_TSO=1 -DB4S_STACK_TSO="$STACK_TSO"
  -ffp-contract=off -fwrapv -fno-strict-aliasing -fno-math-errno -fno-delete-null-pointer-checks -fno-omit-frame-pointer
  -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-label -Wno-unused-but-set-variable
  -I"$INC" -I"$SRC" -include "$OBJ/b4s_recomp_module.h" ${CFLAGS_EXTRA:-})
STAMP="${CC[*]} ${CFLAGS[*]} EXCLUDE=${EXCLUDE:-}"
[ -n "${NOINLINE:-}" ] && STAMP+=" NOINLINE=$NOINLINE"
if [ "$(cat "$OBJ/flags.txt" 2>/dev/null)" != "$STAMP" ]; then
  rm -f "$OBJ"/*.o
  printf '%s' "$STAMP" > "$OBJ/flags.txt"
fi
# Headers changed: everything again.
NEWEST_H=$(find "$INC" "$SRC" "$OBJ/b4s_recomp_module.h" -maxdepth 1 -name '*.h' -newer "$OBJ/flags.txt" -print -quit)
[ -n "$NEWEST_H" ] && rm -f "$OBJ"/*.o && touch "$OBJ/flags.txt"

mapfile -t SOURCES < <(find "$SRC" -maxdepth 1 -name '*.c' | sort)
[ ${#SOURCES[@]} -gt 0 ] || { echo "no .c files in $SRC"; exit 1; }
SOURCES+=("$OBJ/glue.c")

# EXCLUDE="<hex image offsets>": functions that must not run natively, typically because the loader patches
# their bytes at run time (v1.02: GPU label waits 0xdbec30 0xdbed20, frame timing 0x56060, and 0xdabe40 with
# --unlock-fps). Their table entries are dropped and their definitions renamed (g_<x>__lifted); a stub with
# the original name hands every native call to the runtime, which finds no recompiled function there and
# runs the (patched) guest code under FEX. Sources are not touched: edited copies go to out.obj/patched/.
if [ -n "${EXCLUDE:-}" ]; then
  mkdir -p "$OBJ/patched"
  declare -A EDITS=()
  table=$SRC/table.c
  stubs="/* tools/recomp/build_module.sh EXCLUDE: run under FEX through the runtime */"
  declare -A SEEN=()
  for x in $EXCLUDE; do
    x=$(printf '%x' "$((16#${x#0x}))")
    [ -n "${SEEN[$x]:-}" ] && continue
    SEEN[$x]=1
    def=$(grep -l -x "void g_$x(B4SRecompCtx \*c)" "$SRC"/*.c | head -1 || true)
    if [ -z "$def" ]; then echo "EXCLUDE: g_$x is not defined in $SRC (skipped)"; continue; fi
    EDITS[$def]+="s/^void g_$x\\(B4SRecompCtx \\*c\\)\$/void g_${x}__lifted(B4SRecompCtx *c)/;"
    stubs+=$'\n'"void g_$x(B4SRecompCtx *c) { b4s_recomp_call(c, B4S_RECOMP_IMAGE_BASE + 0x${x}ull); }"
  done
  for f in "${!EDITS[@]}"; do
    out=$OBJ/patched/$(basename "$f")
    sed -E "${EDITS[$f]}" "$f" > "$out.new"
    cmp -s "$out.new" "$out" 2>/dev/null && rm "$out.new" || mv "$out.new" "$out"
    for i in "${!SOURCES[@]}"; do [ "${SOURCES[$i]}" = "$f" ] && SOURCES[$i]=$out; done
  done
  # table.c: drop the excluded functions' entries from b4s_recomp_table and the same positions from the
  # parallel b4s_recomp_src (one entry per line in both), and fix b4s_recomp_count.
  out=$OBJ/patched/table.c
  python3 -I - "$table" "$out.new" "${!SEEN[@]}" <<'PY' || exit 1
import re, sys
src, dst, drop = sys.argv[1], sys.argv[2], {int(x, 16) for x in sys.argv[3:]}
lines = open(src).read().split('\n')
out, block, index, gone, removed, removed_variants = [], None, 0, set(), 0, 0
for line in lines:
    if re.search(r'\bb4s_recomp_table\s*\[\]', line):
        block, index = 'table', 0
    elif re.search(r'\bb4s_recomp_src\s*\[\]', line):
        block, index = 'src', 0
    elif re.search(r'\bb4s_recomp_variants\s*\[\]', line):
        block, index = 'variants', 0
    elif block and line.strip().startswith('};'):
        block = None
    elif block == 'variants' and (m := re.match(r'\s*\{\s*0x([0-9a-fA-F]+)(?:ull|ULL|u)?\s*,', line)):
        if int(m.group(1), 16) in drop: # an excluded offset's patched variants go too
            removed_variants += 1
            continue
    elif block == 'table' and (m := re.match(r'\s*\{0x([0-9a-f]+)ull, g_[0-9a-f]+\},', line)):
        index += 1
        if int(m.group(1), 16) in drop:
            gone.add(index - 1)
            removed += 1
            continue
    elif block == 'src' and re.match(r'\s*\{\d+u?, 0x[0-9a-f]+u?\},', line):
        index += 1
        if index - 1 in gone:
            continue
    out.append(line)
text = '\n'.join(out)
text = re.sub(r'(const unsigned b4s_recomp_count = )(\d+);', lambda m: f'{m.group(1)}{int(m.group(2)) - removed};', text)
open(dst, 'w').write(text)
print(f'EXCLUDE: table.c without {removed} entries (b4s_recomp_table and b4s_recomp_src) and {removed_variants} patched variants')
PY
  cmp -s "$out.new" "$out" 2>/dev/null && rm "$out.new" || mv "$out.new" "$out"
  for i in "${!SOURCES[@]}"; do [ "${SOURCES[$i]}" = "$table" ] && SOURCES[$i]=$out; done
  printf '%s\n' "$stubs" > "$OBJ/excluded.c.new"
  cmp -s "$OBJ/excluded.c.new" "$OBJ/excluded.c" 2>/dev/null && rm "$OBJ/excluded.c.new" || mv "$OBJ/excluded.c.new" "$OBJ/excluded.c"
  SOURCES+=("$OBJ/excluded.c")
  echo "EXCLUDE: $(grep -c '^void g_' "$OBJ/excluded.c") functions run under FEX instead ($EXCLUDE)"
fi
# NOINLINE="<hex image offsets>": the definitions get __attribute__((noinline)) (edited copies in out.obj/patched/,
# like EXCLUDE's): clang inlines small generated functions into callers in the same file, and a host wrapper
# (b4s_recomp_bridge_wrap) only sees calls. An excluded offset has no lifted body left under its name (skipped).
if [ -n "${NOINLINE:-}" ]; then
  mkdir -p "$OBJ/patched"
  noinlined=0
  for x in $NOINLINE; do
    x=$(printf '%x' "$((16#${x#0x}))")
    def=""
    for f in "${SOURCES[@]}"; do
      if grep -q -x "void g_$x(B4SRecompCtx \*c)" "$f"; then def=$f; break; fi
    done
    if [ -z "$def" ]; then echo "NOINLINE: g_$x is not defined (or EXCLUDE took it): skipped"; continue; fi
    out=$OBJ/patched/$(basename "$def")
    sed -E "s/^void g_$x\(B4SRecompCtx \*c\)\$/__attribute__((noinline)) void g_$x(B4SRecompCtx *c)/" "$def" > "$out.new"
    if [ "$def" = "$out" ]; then
      mv "$out.new" "$out" # already an edited copy (EXCLUDE): edited again
    else
      cmp -s "$out.new" "$out" 2>/dev/null && rm "$out.new" || mv "$out.new" "$out"
    fi
    for i in "${!SOURCES[@]}"; do [ "${SOURCES[$i]}" = "$def" ] && SOURCES[$i]=$out; done
    noinlined=$((noinlined + 1))
  done
  echo "NOINLINE: $noinlined functions kept out of their callers ($NOINLINE)"
fi
export OBJ
compile_one() { # <source> <compiler and flags...>
  local src=$1 name obj
  shift
  name=$(basename "${src%.c}")
  obj=$OBJ/$name.o
  [ "$src" = "$OBJ/glue.c" ] && obj=$OBJ/zz_glue.o
  if [ -f "$obj" ] && [ "$obj" -nt "$src" ]; then return 0; fi
  if ! "$@" -c "$src" -o "$obj" > "$OBJ/log/$name.log" 2>&1; then
    echo "FAILED $src"
    rm -f "$obj"
  fi
}
export -f compile_one
printf '%s\0' "${SOURCES[@]}" | xargs -0 -P "$JOBS" -I{} bash -c 'compile_one "$@"' _ {} "${CC[@]}" "${CFLAGS[@]}" \
  > "$OBJ/failed.txt" || true
if [ -s "$OBJ/failed.txt" ]; then
  cat "$OBJ/failed.txt"
  head -n 40 "$(grep -l -m1 'error' "$OBJ"/log/*.log | head -1)" 2>/dev/null || true
  exit 1
fi
compiled=$(date +%s.%N)
warnings=$(cat "$OBJ"/log/*.log 2>/dev/null | grep -c 'warning:' || true)

find "$OBJ" -maxdepth 1 -name '*.o' | sort > "$OBJ/objects.txt"
UNSTRIPPED=${OUT%.so}.unstripped.so
"${CC[@]}" -shared "${LINK[@]}" -Wl,--no-undefined -Wl,-Bsymbolic -Wl,-soname,b4s_recomp.so -Wl,--build-id \
  -o "$UNSTRIPPED" @"$OBJ/objects.txt" -lm
"$STRIP" --strip-unneeded -o "$OUT" "$UNSTRIPPED"
end=$(date +%s.%N)

functions=$("$NM" --defined-only "$UNSTRIPPED" | grep -c ' [tT] g_' || true)
undefined=$("$NM" -D --undefined-only "$OUT" | awk '{print $NF}' | sort -u | tr '\n' ' ')
exports=$("$NM" -D --defined-only "$OUT" | awk '{print $NF}' | sort -u | tr '\n' ' ')
printf 'module %s: %s bytes (unstripped %s), %s generated functions from %d files\n' "$OUT" "$(stat -c %s "$OUT")" \
  "$(stat -c %s "$UNSTRIPPED")" "$functions" "$((${#SOURCES[@]} - 1))"
seconds() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.1f", b - a }'; }
printf 'compile %s s, link+strip %s s (%s, %s jobs); warnings: %s (logs %s/log)\n' \
  "$(seconds "$start" "$compiled")" "$(seconds "$compiled" "$end")" "$OPT" "$JOBS" "$warnings" "$OBJ"
printf 'exports: %s\nundefined (libc/libm): %s\nSTACK_TSO=%s EXCLUDE=%s NOINLINE=%s\n' "$exports" "$undefined" "$STACK_TSO" \
  "${EXCLUDE:-}" "${NOINLINE:-}"
