#!/usr/bin/env bash
# Build host (rn4qsla, WSL Ubuntu): the app's native libraries built from the shared source tree with
# tools/app/build_native_linux.sh, under the shared measure lock. With "unpack", $WS/src is first replaced by
# the full source tarball in the inbox (b4sps4-src.tar.gz; layout in tools/remote/README.md).
#   ssh rn4qsla wsl -e bash -s [unpack] < tools/remote/b4sps4_build.sh
# The merge scripts (b4sps4_merge_build.sh) run the copy kept in the inbox (C:/Users/user/b4sps4_build.sh).
# Environment, defaults as on rn4qsla:
#   WS            workspace (~/ag/b4s-ps4): src/ the shared tree, build/ the build trees and logs, out/ the .so files
#   INBOX         where scp puts files (/mnt/c/Users/user, i.e. C:/Users/user on the Windows side)
#   MEASURE_LOCK  ~/b4s/measure.lock, taken shared: builds run side by side, a job that takes it exclusively
#                 (a measurement on the host) waits for them and they wait for it
#   JOBS          parallel compiles (8); NDK goes through to build_native_linux.sh (~/android-ndk-r28c)
# Output: $WS/out/jniLibs/arm64-v8a/{libmain,libhook_impl,libmain_hook,libfile_redirect_hook,libgsl_alloc_hook}.so
set -euo pipefail
WS=${WS:-$HOME/ag/b4s-ps4}
INBOX=${INBOX:-/mnt/c/Users/user}
MEASURE_LOCK=${MEASURE_LOCK:-$HOME/b4s/measure.lock}
mkdir -p "$WS/build" "$(dirname "$MEASURE_LOCK")"
if [ "${1:-}" = unpack ]; then
  rm -rf "$WS/src.new"
  mkdir -p "$WS/src.new"
  tar -xzf "$INBOX/b4sps4-src.tar.gz" -C "$WS/src.new"
  rm -rf "$WS/src"
  mv "$WS/src.new" "$WS/src"
  echo "unpacked: $(du -sh "$WS/src" | cut -f1)"
fi
free -m | head -2
echo "waiting for the shared measure lock"
exec flock -s "$MEASURE_LOCK" env WS="$WS" JOBS="${JOBS:-8}" bash "$WS/src/B4S-Android/tools/app/build_native_linux.sh"
