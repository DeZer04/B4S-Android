# Remote builds on the build host (rn4qsla)

The heavy builds (libmain.so, the recompiled module, the difftest runs) run on the owner's second Windows PC,
`rn4qsla`, inside WSL Ubuntu 24.04 (16 threads, 23 GB). The main PC only packages the APK. This folder has
templates of the two scripts used there. The copies on rn4qsla are the originals; the template takes the agent's
name as a parameter instead of one copy per agent. Nothing here holds credentials: `ssh rn4qsla` relies on your
own SSH config and key.

If you do not have access to rn4qsla, build on any Linux or WSL host with
`tools/app/build_native_linux.sh` directly (see docs/DEVELOPMENT.md).

## Layout on rn4qsla

| Path (WSL) | What |
|---|---|
| `~/ag/b4s-ps4` | the workspace (`WS`) |
| `~/ag/b4s-ps4/src/B4S-Android` | the shared source tree: `runtime`, `patches`, `tools`, `docs`, `third_party/{FEX,deps}` (not a git checkout) |
| `~/ag/b4s-ps4/src/pcport/third_party/LibAtrac9` | from krixsan's PC port (`PCPORT`) |
| `~/ag/b4s-ps4/src/u3wii/third_party/{deps/SDL,src/libadrenotools}` | SDL 3.4.4 and libadrenotools (`SDL`, `ADRENOTOOLS`) |
| `~/ag/b4s-ps4/build/{fex-android,app-android}` | build trees; logs `fex-*.log`, `app-*.log` |
| `~/ag/b4s-ps4/out/jniLibs/arm64-v8a/libmain.so` | the output (stripped), with the four libadrenotools hook libraries |
| `/home/worklabs/ag/b4s-ps4.buildlock` | the build lock: one change set at a time in the shared tree (`flock -x`) |
| `/home/worklabs/b4s/measure.lock` | builds take it shared (`flock -s`); a measurement on the host takes it exclusively |
| `~/ag/<agent>/` | per agent: `base_md5.txt`, `applied.txt`, `backup-*.tar.gz`, `build.log`, `out/libmain.so` |
| `/mnt/c/Users/user` (`C:/Users/user`) | the inbox: scp puts tarballs and scripts here |
| `~/android-ndk-r28c` | NDK r28c (28.2.13676358); CMake 3.28, Ninja 1.11, ccache 4.9 from Ubuntu |

Scripts are sent over stdin, so nothing has to be copied first except the build script the merge step calls:

```
ssh rn4qsla wsl -e bash -s < script.sh
ssh rn4qsla wsl -e bash -s <arguments> < script.sh
```

## First sync: the whole tree

`b4sps4-src.tar.gz` holds the layout above (paths start with `B4S-Android/`, `pcport/`, `u3wii/`), sources only,
no `build/`. With the fetched dependencies (tools/deps/fetch_deps.sh) it can be made from a clone, for example:

```
# from the repository's parent folder; third_party/ext is renamed into the layout the script expects
mkdir -p stage/pcport/third_party stage/u3wii/third_party/deps stage/u3wii/third_party/src
cp -r B4S-Android/third_party/ext/Basara-4-Sumeragi-Native-PC/third_party/LibAtrac9 stage/pcport/third_party/
cp -r B4S-Android/third_party/ext/SDL stage/u3wii/third_party/deps/
cp -r B4S-Android/third_party/ext/libadrenotools stage/u3wii/third_party/src/
tar -czf b4sps4-src.tar.gz --exclude=.git -C . B4S-Android/runtime B4S-Android/patches B4S-Android/tools \
    B4S-Android/docs B4S-Android/third_party/FEX B4S-Android/third_party/deps -C stage pcport u3wii
scp b4sps4-src.tar.gz B4S-Android/tools/remote/b4sps4_build.sh rn4qsla:C:/Users/user/
ssh rn4qsla wsl -e bash -s unpack < B4S-Android/tools/remote/b4sps4_build.sh
```

`unpack` replaces `~/ag/b4s-ps4/src` entirely: only do it when nobody else has changes in the shared tree.

## Daily use: a delta per agent

Each agent (a named line of work, e.g. `fast`, `m2`, `lift`) sends only the files it changed:

1. The delta: a tar.gz of the changed and added files, paths starting with `B4S-Android/`, made from the
   repository's parent folder:
   `tar -czf b4sps4-delta-<agent>.tar.gz B4S-Android/runtime/gpu/shim/bbport_ndraw.cpp ...`
2. The base list `b4sps4-<agent>-base_md5.txt`: one line `<md5> <path>` per file in the delta, the md5 of the
   version the change was made from (the shared tree's), or `NEW <path>` for an added file. From git, with the
   base commit checked out:
   ```
   for f in runtime/gpu/shim/bbport_ndraw.cpp runtime/gpu/shim/new_file.h; do
     if git cat-file -e HEAD:$f 2> /dev/null; then echo "$(git show HEAD:$f | md5sum | cut -d' ' -f1) B4S-Android/$f"
     else echo "NEW B4S-Android/$f"; fi
   done > b4sps4-<agent>-base_md5.txt
   ```
3. Upload both to the inbox and run the merge:
   ```
   scp b4sps4-delta-<agent>.tar.gz b4sps4-<agent>-base_md5.txt rn4qsla:C:/Users/user/
   ssh rn4qsla wsl -e bash -s <agent> < tools/remote/b4sps4_merge_build.sh
   ```
   The script waits for the build lock, refuses the delta if another agent changed one of its files since your
   base (`CHANGED by someone else`), extracts it with `tar -xzmf` (fresh mtimes, so Ninja rebuilds what it
   touches), builds, and on failure restores the previous files. On success it prints the sha256 and md5 of
   `~/ag/<agent>/out/libmain.so` and records the files in `~/ag/<agent>/applied.txt`, so the next round of the
   same agent may change them again.
4. Fetch the library and package it on Windows. scp reaches the Windows side of rn4qsla, so copy it out of
   WSL into the inbox first:
   ```
   echo 'cp ~/ag/<agent>/out/libmain.so /mnt/c/Users/user/libmain-<agent>.so' | ssh rn4qsla wsl -e bash -s
   scp rn4qsla:C:/Users/user/libmain-<agent>.so build/app-native/jniLibs/arm64-v8a/libmain.so
   powershell -File tools\app\build_apk.ps1 -Mode apk -Version 0.1.3-devN -Code N
   ```
   `-Mode apk` packages whatever is in `build\app-native` (the hooks, the driver and `librecomp.so` from an
   earlier `-Mode stage`).

The shared tree then holds every agent's applied changes: commit them to git from the main PC, not from rn4qsla.

## Rules on rn4qsla

- Builds only under the build lock, outputs only under `~/ag/<agent>/`.
- Game-derived files (the difftest's boot image, the lifter's generated C) stay on the host under `~/ag/recomp/`
  (tools/recomp/difftest/README.md), never in git.
- Compile the lifter's generated code with `-g0` and few jobs at a time: the host has 23 GB.
