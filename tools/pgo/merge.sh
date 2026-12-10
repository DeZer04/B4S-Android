#!/usr/bin/env bash
# B4S-Android (MIT): the testers' PGO counters -> the profile a use build reads (B4S, 2026-12-10, agent PGO;
# docs/research/pgo-thinlto-2026-12-10.md §4).
#
#   tools/pgo/merge.sh import <zip|.profraw|folder>...
#       Kirim Log zips of the PGO build (their pgo/<maker>-<device>-<session>.profraw), loose .profraw files, or folders
#       holding either -> build/pgo/raw/<maker>-<device>/<session>.profraw (already there: skipped).
#   tools/pgo/merge.sh merge [--roots <pgo-roots.txt>]... [--weights <file>] [--out <file.profdata>]
#       1. per phone: its sessions merged (summed) into build/pgo/phone/<phone>.profdata;
#       2. normalised: each phone's weight = its weight in --weights (default tools/pgo/weights.txt; phones not listed: 1)
#          x 1000 x (the smallest phone total) / (its total), the total being the sum of all its counters, so
#          a long session, a fast phone or a vendor with several testers does not outweigh the others;
#       3. one weighted llvm-profdata merge;
#       4. the source paths in the keys (a file-local function's key is "<source path>;<name>", the path as the
#          instrumented build's compiler saw it) become @B4S@, @SDL@, @PCPORT@, @BUILD@, from the generate builds'
#          pgo-roots.txt (default: every build/pgo/roots/*.txt; v8.2 and v8.0 builds have different BUILD trees), so
#          build_native_linux.sh PGO=use maps them into any tree;
#       5. the coverage table (functions run per phone, and the GPU-specific paths) in <out>.coverage.txt.
#       Output: build/pgo/libmain-<date>-<time>.profdata (not in git: keep it with the release's files).
#   tools/pgo/merge.sh coverage <.profdata>...    the coverage table of profiles already merged
#
# PROFDATA: NDK r28c's llvm-profdata (default: the NDK under F:/android-sdk or E:/Installers/andr_1, or ~/android-ndk-r28c).
set -uo pipefail
export MSYS_NO_PATHCONV=1
B=$(cd "$(dirname "$0")/../.." && { pwd -W 2> /dev/null || pwd; }) # the repository (F:/... in Git Bash)
P=$B/build/pgo
mkdir -p "$P/raw" "$P/phone" "$P/roots"

if [ -z "${PROFDATA:-}" ]; then
  for c in "${NDK:-/nonexistent}/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-profdata.exe" \
    "${NDK:-/nonexistent}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-profdata" \
    F:/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-profdata.exe \
    E:/Installers/andr_1/ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-profdata.exe \
    "$HOME/android-ndk-r28c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-profdata"; do
    [ -x "$c" ] && { PROFDATA=$c; break; }
  done
fi
profdata() {
  [ -n "${PROFDATA:-}" ] || { echo "no llvm-profdata (set PROFDATA= or NDK=)"; exit 1; }
  "$PROFDATA" "$@"
}
PY=$(command -v python3 || command -v python)

# GPU-specific paths in libmain (regular expressions over the function names, mangled): name|regex|what
PROBES=(
  "bc-transcode|Transcode|BC -> ETC2/EAC transcoding (texture_cache/tex_mem: Mali, Xclipse, PowerVR without BC)"
  "mali|kbase|MaliSurface|mali_surface|DenseArena|ReapRetiredDense|Mali kbase import hook, Mali surface, dense buffer arenas (no sparse binding)"
  "a6xx|A6xx|Adreno 6xx workarounds (vk_rasterizer A6xxSkipDraw)"
  "no-robustness2|NullImageBinding|NullResource|null descriptors' stand-ins (drivers without robustness2)"
  "frag-subgroup|FragSubgroup|WQM|fragment subgroup emulation (B4S_FRAG_SUBGROUP)"
)

# <profdata> -> "<name> <sum of its counters>" per function, from the text form (an IR profile's first counter need not
# be the entry's, so "ran" = any counter above 0, and a phone's size = the sum of all its counters).
functions() {
  profdata merge --text "$1" -o - | awk '
    /^#/ {if ($0 ~ /Func Hash/) wanth = 1; else if ($0 ~ /Num Counters/) wantn = 1; else if ($0 ~ /Counter Values/) {inc = 1; left = n}; next}
    /^:/ {next}
    /^$/ {name = ""; inc = 0; next}
    name == "" {name = $0; sum = 0; next}
    wanth {wanth = 0; next}
    wantn {n = $1; wantn = 0; if (n == 0) print name, 0; next}
    inc && left > 0 {sum += $1; if (--left == 0) {printf "%s %.0f\n", name, sum; inc = 0}; next}'
}

coverage() { # <profdata>... (one column each)
  local f tmp
  tmp=$(mktemp -d)
  printf '%-34s %10s %10s %16s' "phone" "functions" "run" "counts"
  for p in "${PROBES[@]}"; do printf ' %16s' "${p%%|*}"; done
  echo
  for f in "$@"; do
    functions "$f" > "$tmp/f.txt"
    printf '%-34s %10d %10d %16.0f' "$(basename "$f" .profdata)" "$(wc -l < "$tmp/f.txt")" \
      "$(awk '$2 > 0' "$tmp/f.txt" | wc -l)" "$(awk '{s += $2} END {print s + 0}' "$tmp/f.txt")"
    for p in "${PROBES[@]}"; do
      re=${p#*|}; re=${re%|*}
      printf ' %16s' "$(awk -v re="$re" '$1 ~ re {n++; if ($2 > 0) r++} END {printf "%d/%d", r, n}' "$tmp/f.txt")"
    done
    echo
  done
  echo "(run = functions with a counter above 0; counts = the sum of all counters; a probe column: functions run / functions matching)"
  for p in "${PROBES[@]}"; do echo "  ${p%%|*}: ${p##*|}"; done
  rm -rf "$tmp"
}

case "${1:-}" in
import)
  shift
  [ $# -gt 0 ] || { echo "import what?"; exit 1; }
  "$PY" -I - "$P/raw" "$@" << 'PYEOF'
import os, re, shutil, sys, zipfile
out = sys.argv[1]
SESSION = re.compile(r'^(.+)-(\d{8}-\d{6}-\d+)\.profraw$')  # <maker>-<device>-<date>-<time>-<pid>.profraw
def put(name, data_or_path):
    m = SESSION.match(os.path.basename(name))
    phone, session = (m.group(1), m.group(2)) if m else ('unknown', os.path.basename(name)[:-8])
    dst = os.path.join(out, phone, session + '.profraw')
    if os.path.exists(dst):
        print(f'have {dst}')
        return
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if isinstance(data_or_path, bytes):
        open(dst, 'wb').write(data_or_path)
    else:
        shutil.copyfile(data_or_path, dst)
    print(f'{dst} ({os.path.getsize(dst)} bytes)')
def take(path):
    if os.path.isdir(path):
        for root, _, files in os.walk(path):
            for f in sorted(files):
                if f.endswith(('.zip', '.profraw')):
                    take(os.path.join(root, f))
    elif path.endswith('.zip'):
        with zipfile.ZipFile(path) as z:
            names = [n for n in z.namelist() if n.startswith('pgo/') and n.endswith('.profraw')]
            if not names:
                print(f'{path}: no pgo/*.profraw (not a PGO build\'s log, or nothing played)')
            for n in names:
                put(n, z.read(n))
    elif path.endswith('.profraw'):
        put(path, path)
for a in sys.argv[2:]:
    take(a)
PYEOF
  ;;
merge)
  shift
  roots=() weights=$B/tools/pgo/weights.txt out=$P/libmain-$(date +%Y%m%d-%H%M).profdata
  while [ $# -gt 0 ]; do
    case "$1" in
    --roots) roots+=("$2"); shift 2 ;;
    --weights) weights=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    *) echo "unknown option $1"; exit 1 ;;
    esac
  done
  [ ${#roots[@]} -gt 0 ] || for r in "$P"/roots/*.txt; do [ -f "$r" ] && roots+=("$r"); done
  [ ${#roots[@]} -gt 0 ] || { echo "no pgo-roots.txt (--roots, or copy the generate builds' into $P/roots/)"; exit 1; }
  phones=()
  for d in "$P"/raw/*/; do
    phone=$(basename "$d")
    ls "$d"*.profraw > /dev/null 2>&1 || continue
    profdata merge -o "$P/phone/$phone.profdata" "$d"*.profraw || { echo "$phone: merge failed"; exit 1; }
    phones+=("$phone")
  done
  [ ${#phones[@]} -gt 0 ] || { echo "nothing in $P/raw/<phone>/ (tools/pgo/merge.sh import first)"; exit 1; }
  declare -A total
  min=
  for phone in "${phones[@]}"; do
    total[$phone]=$(functions "$P/phone/$phone.profdata" | awk '{s += $2} END {printf "%.0f", s + 0}')
    t=${total[$phone]}
    [ "$t" != 0 ] && { [ -z "$min" ] || awk -v a="$t" -v b="$min" 'BEGIN {exit !(a < b)}'; } && min=$t
  done
  [ -n "$min" ] || { echo "every phone's profile is empty"; exit 1; }
  inputs=()
  for phone in "${phones[@]}"; do
    w=$(awk -v p="$phone" '!/^#/ && NF >= 2 && index(p, $1) == 1 {w = $2} END {print w ? w : 1}' "$weights" 2> /dev/null || echo 1)
    t=${total[$phone]}
    [ "$t" = 0 ] && { echo "  $phone: empty, left out"; continue; }
    final=$(awk -v w="$w" -v m="$min" -v t="$t" 'BEGIN {x = int(w * 1000 * m / t + 0.5); print x < 1 ? 1 : x}')
    echo "  $phone: $(ls "$P/raw/$phone"/*.profraw | wc -l) session(s), counts $t, weight $w -> $final"
    inputs+=("--weighted-input=$final,$P/phone/$phone.profdata")
  done
  profdata merge -o "$out.tmp" "${inputs[@]}" || exit 1
  profdata merge --text "$out.tmp" -o "$out.txt" || exit 1
  rm -f "$out.tmp"
  sedargs=()
  for r in "${roots[@]}"; do
    while IFS='=' read -r key path; do
      path=${path%$'\r'}
      [ -n "$key" ] && [ -n "$path" ] && sedargs+=(-e "s#$path/#@$key@/#g")
    done < <(awk -F= '{print length($2) "\t" $0}' "$r" | sort -rn | cut -f2-) # the longest path first
  done
  sed -i "${sedargs[@]}" "$out.txt"
  left=$(grep -c '^/' "$out.txt" || true)
  profdata merge -o "$out" "$out.txt" || exit 1
  rm -f "$out.txt"
  profdata show "$out" | grep -E "^Total functions|^Maximum function count"
  [ "$left" = 0 ] || echo "WARNING: $left keys hold a path outside the roots' trees (a generate build whose pgo-roots.txt is missing?)"
  coverage "$P"/phone/*.profdata "$out" | tee "$out.coverage.txt"
  sha256sum "$out"
  echo "$out"
  ;;
coverage)
  shift
  coverage "$@"
  ;;
*)
  sed -n 2,26p "$0"
  exit 1
  ;;
esac
