#!/usr/bin/env bash
# Build host (rn4qsla): one agent's delta extracted into the shared tree and built, under the build lock (taken
# exclusively: one change set at a time in the shared tree). Template of the per-agent scripts
# (b4sps4_merge_build_<agent>.sh on rn4qsla); the agent's name is the parameter.
#   scp b4sps4-delta-<agent>.tar.gz b4sps4-<agent>-base_md5.txt rn4qsla:C:/Users/user/
#   ssh rn4qsla wsl -e bash -s <agent> < tools/remote/b4sps4_merge_build.sh
# The delta holds paths under B4S-Android/ (relative to the shared tree's src/). Before extracting, every file it
# holds must be the version it was made from (the base list: "<md5> <path>", md5 NEW for a file the delta adds) or
# this agent's own from an earlier round (~/ag/<agent>/applied.txt); otherwise another agent changed it since and
# nothing is extracted. The files are extracted with fresh mtimes (tar -m) so the build recompiles what they touch.
# A failed build puts the previous files back (and removes the added ones) before the lock is released.
# libmain.so goes to ~/ag/<agent>/out with its sha256 and md5; the log is ~/ag/<agent>/build.log.
# Environment: INBOX, WS as in b4sps4_build.sh; BUILD_LOCK (~/ag/b4s-ps4.buildlock); BUILD_SCRIPT (the inbox's
# b4sps4_build.sh).
set -euo pipefail
AGENT=${1:?usage: b4sps4_merge_build.sh <agent name>}
case "$AGENT" in
  *[!a-z0-9_-]*) echo "agent name: lowercase letters, digits, - and _ only"; exit 2 ;;
esac
INBOX=${INBOX:-/mnt/c/Users/user}
WS=${WS:-$HOME/ag/b4s-ps4}
BUILD_LOCK=${BUILD_LOCK:-$HOME/ag/b4s-ps4.buildlock}
BUILD_SCRIPT=${BUILD_SCRIPT:-$INBOX/b4sps4_build.sh}
mkdir -p "$HOME/ag/$AGENT/out"
cp "$INBOX/b4sps4-$AGENT-base_md5.txt" "$HOME/ag/$AGENT/base_md5.txt"
export AGENT INBOX WS BUILD_SCRIPT
exec flock -x "$BUILD_LOCK" bash -c '
set -uo pipefail
F=$HOME/ag/$AGENT
SRC=$WS/src
DELTA=$INBOX/b4sps4-delta-$AGENT.tar.gz
cd "$SRC"
rm -rf "$F/delta" && mkdir -p "$F/delta" && tar -xzf "$DELTA" -C "$F/delta"
bad=0
while read -r sum file; do
  [ -z "$file" ] && continue
  mine=$(md5sum < "$F/delta/$file" | cut -d" " -f1)
  if [ ! -e "$file" ]; then
    [ "$sum" = NEW ] || { echo "MISSING in the tree: $file"; bad=1; }
    continue
  fi
  now=$(md5sum < "$file" | cut -d" " -f1)
  if [ "$now" != "$sum" ] && [ "$now" != "$mine" ] && ! grep -q "^$now $file\$" "$F/applied.txt" 2>/dev/null; then
    echo "CHANGED by someone else since the base: $file"
    bad=1
  fi
done < "$F/base_md5.txt"
[ $bad = 0 ] || { echo "nothing extracted"; exit 1; }
stamp=$(date +%H%M%S)
existing=""
added=""
for f in $(cut -d" " -f2 "$F/base_md5.txt"); do
  if [ -e "$f" ]; then existing="$existing $f"; else added="$added $f"; fi
done
tar -czf "$F/backup-$stamp.tar.gz" $existing
tar -xzmf "$DELTA" -C "$SRC"
if bash "$BUILD_SCRIPT" > "$F/build.log" 2>&1; then
  for f in $(cut -d" " -f2 "$F/base_md5.txt"); do echo "$(md5sum < "$f" | cut -d" " -f1) $f"; done >> "$F/applied.txt"
  tail -5 "$F/build.log"
  cp -p "$WS/out/jniLibs/arm64-v8a/libmain.so" "$F/out/libmain.so"
  cd "$F/out" && sha256sum libmain.so | tee libmain.so.sha256 && md5sum libmain.so | tee libmain.so.md5
else
  echo "BUILD FAILED: the previous files are put back"
  tar -xzmf "$F/backup-$stamp.tar.gz" -C "$SRC"
  for f in $added; do rm -f "$f"; done
  grep -E "error:|FAILED" "$F/build.log" | head -40
  tail -15 "$F/build.log"
  exit 1
fi
'
