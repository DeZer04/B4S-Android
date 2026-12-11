# Mixed game source: a .pkg with an extracted folder (2026-12-11)

Branch `mixed-source` (from `static-recomp` b81c098). The player's own dump only, as before; no game data in git.

## What was asked

Until now the game came from either **packages** (base `.pkg` + update 01.02 `.pkg`, read in place or unpacked once)
or a **folder** that must already be 01.02 (`BootLinker.checkGame`: "merge the 01.02 update into the game folder").
Two combinations players have were refused:

1. an extracted **base game folder** (param.sfo `APP_VER` 01.00, `CATEGORY gd`) with the **update 01.02 `.pkg`**;
2. the **base game `.pkg`** with an extracted **update folder** (`CUSA01159-patch`: sce_sys/param.sfo `CATEGORY gp`,
   `APP_VER 01.02`, eboot.bin, the changed files).

Both folders together (base folder + update folder) fall out of the same design and are supported too.

## Design: layered read, no copy (not the unpack fallback)

The native reader already lays the update over the base for two packages: the launcher writes an index of the merged
tree (`OverlayFs` → `PkgIndex`), and `runtime/b4s/pkgfs.c` serves `/app0` from it. The change makes a **folder a
layer of that index**, so the same merge rules hold and nothing is copied:

- **Java** (`app/.../pkg`): `DirFs` is an extracted folder as a `PkgFs` (one directory read and one attribute read
  per entry; read only). `OverlayFs` takes either side as a `DirFs`: the update's files win, folders are merged
  once; an update folder's `sce_sys` files are taken as its PKG entries (only its `param.sfo` goes over the base's,
  as with a package: `changeinfo/`, its icons and playgo data are left out); a base folder's own `param.sfo` is not
  kept as `param.base.sfo` (a folder file is read by its own path; nothing reads that copy).
- **Index version 2** (`PkgIndex`): the layer's u32 after "encrypted" (written 0 until now) is its kind, 1 for a
  folder; a folder layer has every other value 0 and a one-entry block table; its files have no block and no entry
  offset and are read from `<folder>/<path>`. Its checks (CRC-32 at each start): the layer's param.sfo and its
  smallest and largest file up to 1 MB. **An index of packages alone is still written as version 1, byte for byte as
  before** (checked: the synthetic `game.idx` is identical to the one `static-recomp` writes).
- **B4S_PKG_FDS**: a folder layer's source is its absolute path, `,` and `%` written `%2C` and `%25`
  (`GameSource.sourcePath`, `pkgfs.c unescape_path`). Package layers stay file descriptors.
- **pkgfs.c**: accepts version 1 or 2; a folder layer is opened as a directory (`O_DIRECTORY`), its files read with
  `openat` + `pread` (`b4s_pkgfs_read`: the index checks, `shader_prepare.c`); paths must stay inside the folder
  (no empty, `.` or `..` part). The disk cache skips folder layers (only packages are cached). New:
  `b4s_pkgfs_in_folder`, `b4s_pkgfs_host_path`. The start line names the layers
  (`pkgfs: the game is read from 1 package(s) and 1 folder(s), layered (folder + package) ...`).
- **runtime_file.c**: a game path the index places in a folder layer translates to that folder's file
  (`translate_mod`), and `pkg_node` leaves it to the host path: the game opens, stats and reads it as a game folder's
  file (FOLDER mode's path, host descriptors), AvPlayer plays it from the file (`runtime_file_translate`), a
  `BB_MODS_DIR` file still wins. Folders stay the index's: one merged listing, no name twice.

Why not the fallback (unpack only the update into an app-owned folder): it would still need the native side to lay
two sources (a folder over a package for combination 2, a folder over a folder for combination 1), so it saves no
native work, and it copies files for nothing. The folder layer covers all three combinations with one mechanism.

## Launcher (Java)

- `SourceLayout.kind` (plain Java, PC-tested) decides; `GameSource.Kind.MIXED` is new. A chosen `.pkg` wins over a
  folder for the same side; two packages stay PACKAGES (read or extract as before); a 01.02 folder stays FOLDER. A
  base game folder (param.sfo not 01.02) with no update chosen stays FOLDER but is now `State.NO_GAME` ("Folder game
  dasar versi 01.00 dipilih. Tambahkan update 01.02 ...", button **Tambah Update**) instead of failing at
  boot-linked.bin.
- **Pilih Folder Game** with a folder that is not 01.02: checked as a base game (`GamePreparer.checkFolder`,
  `ROLE_BASE`: title, CONTENT_ID, `gd` or an older merged update, eboot.bin); a chosen base `.pkg` is dropped (the
  update and DLC packages stay); then prepared, or **Tambah update 01.02** is offered: *Tambah Update .pkg* / *Pilih
  Folder Update*. A 01.02 folder goes the old way (and forgets a chosen update folder).
- **Pilih Folder Update** (new, `REQUEST_UPDATE_FOLDER`): the picked folder or its `CUSA01159-patch` / `CUSA01159`
  child with sce_sys/param.sfo, checked (`ROLE_UPDATE`: title, `gp`, exactly 01.02); it replaces an update `.pkg`
  (and an update `.pkg` picked later replaces it). Kept as the `update_folder` setting (kept by Reset setelan, as the
  chosen packages are; forgotten by Hapus Pilihan File and Lupakan Folder Update).
- **Pengaturan › Data game** (`GamePage`): the base and update rows show a folder side; with a base game but no
  update, *Tambah Update .pkg* and *Pilih Folder Update* side by side; *Pilih Folder Update Lain* / *Lupakan Folder
  Update*; "Cara memuat: Berlapis, dibaca langsung: folder game dasar + update .pkg". **First-run wizard**: the same
  rows and both update buttons; the prepare step shows the one layered way.
- **State line**: "Siap dimainkan (folder game dasar + update .pkg, berlapis)" / "... Siapkan sekali sebelum main".
- **Preparing** (`GamePreparer.prepareLayered`): the read mode's steps (boot-linked.bin from the merged eboot.bin and
  modules, checked against the tested SHA-256; the index; the small files next to it; DLC as always) with folder
  layers. Extract mode is not offered for a mixed source (a folder side is already a folder). `prepare()` (packages)
  is refactored into the same helpers with the same steps, texts and log lines.
- **Play**: a package side is checked as before; a folder side must still have sce_sys/param.sfo.
- **Logs**: one line naming the source layout, in every mode (`GameSource.layoutForLog`): prepare.log
  `game source: folder base 01.00 (<folder>) + update .pkg 01.02, layered` (packages: `base .pkg 01.00 + update .pkg
  01.02, read in place`; a folder: `folder 01.02 (<folder>)`), and the same in game.log as `B4S: game source: ...`
  (B4S_GAME_SOURCE, printed by `b4s_pkgfs_init_from_env`), plus the pkgfs layer lines. The preparation adds
  `layers: ...` (the sides as opened). device.txt: `mixed, layered (...)`.
- **DLC**: unchanged in every mode; a layered game keeps its DLC packages as the .pkg mode does (unpacked when it is
  prepared); `.zip` and folder imports as before.

Never written: the player's folders are only listed and read (Java `DirFs`, native `openat`/host opens with
`O_RDONLY`; `/app0` stays read-only, `EROFS`). "Hapus Folder Hasil Ekstrak" is still offered only in the packages'
read mode, so a base folder at `/sdcard/B4S/CUSA01159` used as a layer is never offered for deletion.

## Tests (made-up data, no game data)

- `java -cp classes PkgTest mixed-selftest <dir>` (`tools/app/pkgtest/.../MixedTest.java`): `DirFs` reads; folder
  checks for both roles (right base and update; base as update and update as base: WRONG_TYPE; update 01.01:
  WRONG_VERSION; a folder merged with 01.01 as base: accepted; another title: WRONG_GAME; DLC: WRONG_TYPE; no
  param.sfo, no eboot.bin: MISSING; a broken param.sfo: CORRUPT); the `SourceLayout` table (the old modes unchanged,
  the three new ones); precedence and listings of base folder + update .pkg, base .pkg + update folder and two
  folders (`IndexCheck.SynPkg`: the synthetic packages as file systems); indexes version 2 read back by
  `IndexCheck.Reader` (now also reading folder layers) and compared with the merged view; the public writer refusing
  an unknown layer; `prepareLayered` stopping on swapped folders before anything is made, reaching boot-linked.bin
  with the right ones, naming the layout in its log; the folders' files unchanged (SHA-256, size, time). **PASS.**
- `tools/app/pkgtest/mixed_run.sh <dir>` (Linux/WSL, ASan + UBSan): `mixed_test.c` builds `pkgfs.c` and
  `runtime_file.c` (B4S_ANDROID) and checks, for `pkg` (the version 1 index), `fp`, `pf`, `ff` and `folder` (no
  index): every file's CRC through `b4s_pkgfs_read` (4 read sizes) and through `/app0` (open, fstat, read, lseek,
  stat, access), folder files served as host files and package files as package files, host paths, every folder's
  listing (index order, no name twice), `runtime_file_translate`, a path in another case, a missing file,
  writes refused; again with `BB_MODS_DIR` (the mod wins over a folder layer) and with the disk cache on (only the
  package layer cached); then the old `pkgfs_test.c` on the version 1 index. **All PASS** (WSL Ubuntu 24.04, gcc).
- Unchanged paths: `PkgTest synthetic` output byte-identical to `static-recomp`'s; `PkgTest dlc-selftest`,
  `selftest`; `tools/app/movietest/run.sh` and `tools/app/deduptest/run.sh` pass; `pkgfs_bench.c`, `pkgfs_verify.c`
  compile.
- Build checks: Gradle 9.1 `compileNormalReleaseJavaWithJavac compileLiteReleaseJavaWithJavac` (offline); NDK r28c
  clang (aarch64-linux-android30) on `pkgfs.c` (armv8.2-a, with and without libdeflate, armv8-a) and
  `runtime_file.c`; `check_strings.py --aapt2 none`.

## Left open

- A phone run on real dumps of each combination (the owner: `PkgTest prepare-mixed <out> <base.pkg|folder>
  <update.pkg|folder>` on the PC first; then the launcher).
- A folder changed after preparing is caught by the start checks (its param.sfo, smallest and largest small file)
  and the launcher's signature (the folders' param.sfo and eboot.bin size and time); a file changed elsewhere is not.
- Switching a game from packages to a mixed source leaves the base package's disk-cache file in "Cache data game"
  until it is emptied (it is no longer opened).
- Reset setelan still forgets the picked game folder ("game_folder" is not in its keep list, before this change too).
