#!/usr/bin/env bash
# Checks the app's boot file generator (app/src/main/java/io/github/dezer04/b4s/boot, BootLinker) against the
# PC tools (tools/bbprobe/build_boot.py: prepare.py + the PC port's scripts/link_modules.py) on this PC.
#
#   tools/app/boottest/boottest.sh [game dir] [test dir]
#
# 1. compiles the generator with the harness (javac --release 17, as the app), and BootFiles against android.jar
# 2. build_boot.py -> <test dir>/py; BootTest -> <test dir>/java; both must be byte-identical (boot.bin and
#    boot-linked.bin), the import tables equal, and the result the known v1.02 file (BootLinker.EXPECTED_SHA256)
# 3. the same for the v1.00 eboot and a plain-ELF eboot (make_cases.py), then the error cases
# Game data stays in the test dir (default F:/PS4/boottest), never in the repo.
set -euo pipefail
export MSYS_NO_PATHCONV=1
B=F:/basara_work/B4S-Android
GAME=${1:-F:/PS4/CUSA01159/uroot}
T=${2:-F:/PS4/boottest}
V100=${V100:-F:/PS4/CUSA01159-base-v1.00/eboot.bin}
PC=${PC_REPO:-F:/basara_work/Basara-4-Sumeragi-Native-PC}
JDK=${JDK:-E:/Installers/andr/jbr/bin}
ANDROID_JAR=${ANDROID_JAR:-F:/android-sdk/platforms/android-35/android.jar}
SRC=$B/app/src/main/java/io/github/dezer04/b4s/boot
EXPECTED=$(grep -o 'EXPECTED_SHA256 = "[0-9a-f]*"' "$SRC/BootLinker.java" | cut -d'"' -f2)

rm -rf "$T/classes" "$T/classes-android"
mkdir -p "$T/classes" "$T/classes-android" "$T/py" "$T/java"
"$JDK/javac.exe" --release 17 -Xlint:all -Werror -d "$T/classes" $(ls "$SRC"/*.java | grep -v BootFiles.java) \
    "$B/tools/app/boottest/BootTest.java"
"$JDK/javac.exe" --release 17 -Xlint:all -Werror -cp "$ANDROID_JAR" -d "$T/classes-android" "$SRC"/*.java
J() { "$JDK/java.exe" -cp "$T/classes" io.github.dezer04.b4s.boot.BootTest "$@"; }

# Python and Java on one game folder: identical outputs and import tables.
compare() {  # <game dir> <out dir> <expect verified: 1|0>
  local g=$1 o=$2
  mkdir -p "$o/py" "$o/java"
  local t0=$(date +%s%N)
  python -I "$B/tools/bbprobe/build_boot.py" "$g" "$PC" "$o/py"
  echo "python build_boot.py: $(( ($(date +%s%N) - t0) / 1000000 )) ms (with interpreter start)"
  J build "$g" "$o/java/boot-linked.bin" 3
  J bootbin "$g" "$o/java/boot.bin"
  cmp "$o/py/boot.bin" "$o/java/boot.bin"
  cmp "$o/py/boot-linked.bin" "$o/java/boot-linked.bin"
  python -I -c "import json,sys; a=json.load(open(sys.argv[1]))['unresolved_imports']; \
b=open(sys.argv[2]).read().split(); sys.exit(0 if a==b else 'unresolved imports differ')" \
      "$o/py/link.json" "$o/java/boot-linked.bin.unresolved.txt"
  local h=$(sha256sum "$o/java/boot-linked.bin" | cut -d' ' -f1)
  echo "IDENTICAL: $(stat -c %s "$o/java/boot-linked.bin") bytes, sha256 $h"
  if [ "$3" = 1 ] && [ "$h" != "$EXPECTED" ]; then echo "FAIL: not the expected v1.02 file"; exit 1; fi
  if [ "$3" = 0 ] && [ "$h" = "$EXPECTED" ]; then echo "FAIL: unexpectedly the v1.02 file"; exit 1; fi
}

echo "== v1.02 ($GAME)"
compare "$GAME" "$T" 1
J status "$GAME" "$T/java"

C="$T/cases"
python -I "$B/tools/app/boottest/make_cases.py" "$GAME" "$V100" "$C"
echo "== v1.00 eboot (no param.sfo)"
compare "$C/v100" "$C/v100/out" 0
echo "== plain ELF eboot"
compare "$C/elf" "$C/elf/out" 1
echo "== errors"
J expect-error MISSING_FILE "$C/nothere" "$C/err/boot-linked.bin"
J expect-error MISSING_FILE "$C/nomodule" "$C/err/boot-linked.bin"
J expect-error WRONG_VERSION "$C/wrongver" "$C/err/boot-linked.bin"
J expect-error WRONG_GAME "$C/wronggame" "$C/err/boot-linked.bin"
J expect-error ENCRYPTED "$C/encrypted" "$C/err/boot-linked.bin"
echo "boottest: all passed"
