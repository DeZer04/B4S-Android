# Save data: backup, import, reset (launcher, 0.1.3-dev36-save)

Pengaturan › Data game › **Save data** backs up, imports and resets the game's saves. The code is in the launcher
only (`SaveData.java`, `SaveImport.java`, `SaveManager.java`, rows in `SettingsPage.java`). **No runtime change** was
needed: `param.bin` is a plain struct that the launcher writes itself.

## 1. Where the saves are

`runtime/pcport/runtime_savedata.c` (the same file as krixsan's PC port, byte for byte) keeps libSceSaveData on host
folders under the game's user folder. The launcher passes `--user /storage/emulated/0/B4S/user` (`GameActivity`), so:

```
/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000/BSR4_SUMERAGI.DAT     the game's save (3.7 MB)
/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000.sce_sys/param.bin     OrbisSaveDataParam, 1328 bytes
/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000.sce_sys/icon0.png     the save's icon
/sdcard/B4S/user/savedata/1/CUSA01159.memory/memory.dat                   SaveDataMemory (unused by this game)
```

- **User id 1:** `runtime_services.c` `#define USER_ID 1`, returned by `sceUserServiceGetInitialUser`. The game mounts
  with that id (`[SaveData] sceSaveDataMount(user=1, title=(null), dir=CUSA011590000, ...)` in the phase-1 logs).
- **Title folder:** `runtime_savedata_configure()` gets the game's `param.sfo` `INSTALL_DIR_SAVEDATA`, else `TITLE_ID`
  (`runtime/b4s/loader.c`). CUSA01159 has no `INSTALL_DIR_SAVEDATA`, so the folder is `CUSA01159`. Without a readable
  `param.sfo` the runtime would fall back to `UNKNOWN`.
- **Save dir:** the game uses one dir, `CUSA011590000` (its title id + `0000`), holding `BSR4_SUMERAGI.DAT` (the PC
  save has only that file; `runtime_file.c` notes the game renames the old file to a backup name before it writes,
  so a dir may hold more, and every file in it is backed up and imported). At boot it mounts the dir read-only (the
  phase-1 logs). `SaveDataMemory` is never set up (no `sceSaveDataSetupSaveDataMemory` in the logs); the launcher
  still backs up `memory.dat` if one is there.
- **Writes:** the runtime writes a save file as `<file>.<n>.bbtmp` and renames it on close (`runtime_file.c`), and
  `param.bin` through `write_atomic`, so a killed game leaves the last whole save. The launcher skips `*.bbtmp`.

### param.bin and a PS4 param.sfo

On a PS4 the metadata sits inside the mounted save (`/savedata0/sce_sys/param.sfo`). The runtime keeps it beside the
dir instead, as `param.bin`, the `OrbisSaveDataParam` struct as it is in memory (little-endian):

| Offset | Size | Field | From param.sfo |
|---|---|---|---|
| 0 | 128 | title (UTF-8, ends with 0) | `MAINTITLE` |
| 128 | 128 | subtitle | `SUBTITLE` |
| 256 | 1024 | detail | `DETAIL` |
| 1280 | 4 | userParam | `SAVEDATA_LIST_PARAM` |
| 1284 | 4 | padding | |
| 1288 | 8 | mtime (s) | not stored in param.sfo; the runtime reads the file's own time |
| 1296 | 32 | reserved | |

The two formats differ, so an import of a PS4 save writes a new `param.bin` from these keys (the file's time set to
the save's date) and keeps the original `param.sfo`, `icon0.png` and `keystone` next to it in `<dir>.sce_sys/`. The
runtime ignores the extra files (it reads only `param.bin` and writes `icon0.png`), and they are what a later export
back to a PS4 would need. The PC save's `param.bin` says `戦国BASARA4 皇` / `セーブデータ`; the launcher uses those
words when it must make a `param.bin` for a bare `BSR4_SUMERAGI.DAT`.

`param.sfo` (PSF) itself: magic `\0PSF`, version, key-table offset, data-table offset, entry count; then 16-byte
entries (key offset u16, format u16, length u32, max length u32, data offset u32). Formats: `0x0204` UTF-8 text,
`0x0404` int32, `0x0004` raw bytes. A PS4 save's keys: `ACCOUNT_ID`, `ATTRIBUTE`, `CATEGORY` (`sd`), `DETAIL`,
`FORMAT` (`obs`), `MAINTITLE`, `PARAMS`, `SAVEDATA_BLOCKS`, `SAVEDATA_DIRECTORY`, `SAVEDATA_LIST_PARAM`, `SUBTITLE`,
`TITLE_ID`.

### Earlier save locations (none)

`git log` of `runtime_savedata.c`, `AppFiles.java` and `GameActivity.java`: since the first commit (`1d5c27f`) the app
has passed `--user /sdcard/B4S/user`, and `USER_ID` has always been 1. The read-from-.pkg mode has copied `param.sfo`
into its small-files folder since 0.1.0 (`c883540`), so the title folder has always been `CUSA01159`. Nothing to
migrate. The adb test scripts (`tools/phone/run_*.sh`) use `/data/local/tmp/b4s/gate/user`, which the app cannot
read; those are developer runs.

Because the runtime could fall back to `UNKNOWN` (or a future runtime could use another user id), Pengaturan lists any
other title folder under `savedata/` that holds a save as **"Save di lokasi lain"**; a tap imports it through the
normal import (with its backup and confirmation). It is not moved silently.

### krixsan's PC port

`F:/basara_work/Basara-4-Sumeragi-Native-PC`: `launcher.py` starts `basara_pc.exe --app0 ... --user <folder>/user`,
and its `src/runtime_savedata.c` is identical to ours, so a PC save is at
`<PC folder>/user/savedata/1/CUSA01159/CUSA011590000/BSR4_SUMERAGI.DAT` with the same `.sce_sys/param.bin` (seen in
`Basara4_PC_release_v2.1.2`). Its DLC tool (`launcher/basara4_dlc.py`) also installs "Save Data / Weapon Pack" zips
that hold only `BSR4_SUMERAGI.DAT`, and keeps the old file as `BSR4_SUMERAGI.DAT.bak_<date>` beside it.

## 2. What Impor Save accepts

The source is a zip or a single file (`ACTION_OPEN_DOCUMENT`, copied into the app's cache first), or a folder
(`ACTION_OPEN_DOCUMENT_TREE`; on the phone's own storage it is read as files, on an SD card or USB drive through the
documents provider). Zip names with `\` (Windows) work; `..` entries, `__MACOSX/`, `._*`, `Thumbs.db` are skipped.

| | Source | Recognised by | Result |
|---|---|---|---|
| a | **Backup Save zip** of this app | `b4s-save-manifest.json` | the whole title restored as it was (dirs not in the backup go, `memory.dat` too); every file's size and SHA-256 checked against the manifest |
| b | **Decrypted PS4 save**: Apollo Save Tool "copy to USB" folder `PS4/APOLLO/<user hex>_CUSA01159_CUSA011590000/`, Apollo's zip export `CUSA01159-CUSA011590000_<date>.zip`, a Save Wizard decrypted folder or zip, several in one folder | `<root>/sce_sys/param.sfo` | dir = `SAVEDATA_DIRECTORY` (else the Apollo folder or zip name, else the folder name); the files beside `sce_sys/` go into `<dir>/`; `param.sfo` → `param.bin` |
| c | **Runtime layout**: the PC port's folder (its root, `user/`, `user/savedata/`, `CUSA01159/`) or a zip of it; a copy of this app's `user/`; `savedata/1/UNKNOWN` | `<dir>.sce_sys/param.bin` (1328 bytes) | copied as is; the PC launcher's `.bak_` copies are left out; `CUSA01159.memory/memory.dat` beside it comes too |
| d | **`BSR4_SUMERAGI.DAT` alone** (Save Wizard "export decrypted", the PC "Weapon Pack" zips) | the file name | into `CUSA011590000/`; the current `param.bin` and `icon0.png` are kept, else a new `param.bin` |

Rules for (b)-(d): only the dirs the import brings are replaced; other dirs and `memory.dat` stay. Two saves for one
dir in one source: the newest wins (noted). A folder that holds `user/savedata` or `savedata` is read only there, so
picking the whole PC folder does not walk its game data (limit 20,000 entries, 512 MB per source).

**Title id.** `TITLE_ID` must be `CUSA01159` (the Asian "Japanese Ver." on PS Store, which the port runs). A save
from another release of the game is accepted when it holds `BSR4_SUMERAGI.DAT`; a dir named `<other id>0000` is then
installed as `CUSA011590000`, the name the game opens. A save without that file and with another title id is refused
("milik game lain"), and so is a `param.sfo` whose `CATEGORY` is not `sd` (a game or DLC folder, not a save).

**Encrypted PS4 saves are refused.** The PS4's own "copy to USB" and Save Wizard's encrypted form are
`PS4/SAVEDATA/<account id>/<title id>/sdimg_<dir>` (a sealed PFS image, version 1 and magic 20130315 at its start)
and `<dir>.bin` (the 96-byte sealed key). Only a PS4 can open them. Any `sdimg_*` file, a `PS4/SAVEDATA/` path or a
PFS header without a decrypted save gives "Save PS4 terenkripsi": decrypt on a PS4 first, e.g. Apollo Save Tool ›
copy the save to USB (decrypted, `PS4/APOLLO/…`), then import that folder or a zip of it.

Not checked: whether `BSR4_SUMERAGI.DAT` itself is tied to a PSN account (some games refuse a save from another
account; Apollo can strip the account id). The PC launcher installs shared "Weapon Pack" saves, which suggests it is
not, but no PS4 save has been tried here yet.

## 3. The Backup Save zip

`/sdcard/Download/B4S-save-<yyyyMMdd-HHmmss>.zip` (the media scanner is told, so file managers see it at once),
offered to the share sheet through `LogProvider` (a copy in the cache's `share/`, read with a one-off grant). Paths
are as under `/sdcard/B4S/user`: `savedata/<user id>/CUSA01159/...` and `savedata/<user id>/CUSA01159.memory/...` for
every user id there (normally only 1), then `b4s-save-manifest.json`:

```json
{"format": "b4s-savedata", "version": 1, "app": "B4S-Android", "appVersion": "0.1.3-dev36-save", "appVersionCode": 58,
 "created": "2026-12-07T14:03:11+0700", "reason": "manual", "device": "<maker> <model>", "titleId": "CUSA01159",
 "userIds": [1], "layout": "...",
 "files": [{"path": "savedata/1/CUSA01159/CUSA011590000/BSR4_SUMERAGI.DAT", "size": 3724612, "sha256": "...", "modified": 1764043620000}, ...],
 "saves": [{"user": 1, "dir": "CUSA011590000", "title": "戦国BASARA4 皇", "subtitle": "セーブデータ", "modified": ..., "bytes": ...}]}
```

`saves` also brings back an empty save dir (a zip has no entry for it). An import uses user 1's files, or the lowest
user id in the backup when it has no user 1, and installs them as user 1.

**Automatic backups** (same format, `reason` `sebelum-impor` / `sebelum-reset`):
`/sdcard/B4S/backup/B4S-save-auto-<yyyyMMdd-HHmmss>-<reason>.zip`, made before every import and reset that would
replace something; the newest 10 are kept. Impor Save › **Backup otomatis…** lists them.

## 4. Safety rules

1. **Never while the game runs.** Every operation first looks for the `:game` process (`ActivityManager`); if it
   runs, a sheet says so and offers **Tutup Game** (kills it, progress since the last in-game save is lost, waits
   800 ms) or Batal. The worker threads check again just before writing.
2. **What changes is shown first.** Import: the dirs coming in (date, size, files) and the current dirs that will be
   replaced or deleted (red box), plus notes (renamed dir, other release, skipped files). Reset: the dirs and
   `memory.dat` that will be deleted, with the path.
3. **Backup first.** Import and reset make the automatic backup before anything changes and name it in the result.
4. **Staging and rename.** The new title tree is built in `savedata/1/.b4s-import-<date>/` (same volume): first a copy
   of the current dirs the import keeps, then the new files, each written as `.tmp`, synced, size/SHA-256 checked and
   renamed. Only then are the current `CUSA01159` and `CUSA01159.memory` renamed into `savedata/1/.b4s-old-<date>/`
   and the staged ones renamed into place; a failed rename puts the old ones back. Any failure before that leaves the
   saves untouched and the staging folder is removed. Reset is the same swap with nothing staged.
5. **Recovery.** If the app dies between the renames, the next operation finds `.b4s-old-*`: when `CUSA01159` is
   missing it is renamed back, else the old copy is deleted (it is in the automatic backup).
6. **Log.** `/sdcard/B4S/logs/savedata.log` gets one line per backup, automatic backup, import (source, kind, dirs,
   backup), refusal, reset, recovery and failure, with the app version. Kirim Log includes it. Over 512 KB it moves
   to `savedata.log.1`.

## 5. UI flow (Pengaturan › Data game › Save data)

- **Backup Save** (accent when a save exists): its line shows the save now (dir, date, size). → zip → "Backup selesai"
  with the path, **Bagikan** (share sheet) and OK.
- **Impor Save** → sheet: **Pilih file (.zip)**, **Pilih folder**, **Backup otomatis…** (when any) → "Memeriksa…" →
  "Impor save?" (source, kind, incoming dirs, what is replaced, notes) → **Impor** → "Save diimpor" with the backup's
  path; or "Tidak bisa diimpor" / "Save PS4 terenkripsi" with the reason ("Save sekarang tidak diubah").
- **Reset Save** (only when a save exists) → "Hapus save?" with the list → **Hapus Save** → "Save dihapus" with the
  backup's path.
- **Save di lokasi lain** (only when one exists) → the same import.
- A note under them: the save folder, the backup folder (count, newest), `logs/savedata.log`.
- Without "All files access" the group only says to allow it.

## 6. Tester steps

Install `build/apk-test/b4s-0.1.3-dev36-save.apk` over the current app (same debug key; settings and saves stay).

1. **Backup:** play until the game has saved once, go back to the launcher (the game may stay in the background).
   Pengaturan › Data game › Backup Save → "Game masih berjalan" → Tutup Game → the backup runs again by itself → note
   the path in Download; Bagikan opens the share sheet. Open the zip on a PC: `savedata/1/CUSA01159/...` and
   `b4s-save-manifest.json`.
2. **Reset:** Reset Save → the sheet lists `CUSA011590000` with date and size → Hapus Save → "Save dihapus" names
   `/sdcard/B4S/backup/B4S-save-auto-…-sebelum-reset.zip`. Start the game: it starts as new (no save to load).
3. **Restore:** Impor Save › Backup otomatis… → pick the "sebelum reset" one → the sheet shows the dir coming back →
   Impor → start the game: the old progress is there.
4. **Import the step-1 zip** with Pilih file (.zip) from Download → kind "Backup Save B4S-Android 0.1.3-dev36-save…".
5. **PC save** (if you have the PC port): zip `<PC folder>/user/savedata` (or copy the folder to the phone) → Pilih
   file / Pilih folder → kind "Folder save port …"; `.bak_` files are noted as left out.
6. **PS4 save** (if you have one): Apollo Save Tool on the PS4 › the Sumeragi save › copy to USB → on the phone pick
   `PS4/APOLLO/<id>_CUSA01159_CUSA011590000` with Pilih folder (or a zip of it) → kind "Save PS4 yang sudah
   didekripsi (param.sfo: CUSA01159, CUSA011590000)". In-game the save list shows the PS4 save's title and date.
7. **Refusals:** pick an encrypted PS4 copy (`PS4/SAVEDATA/...`) → "Save PS4 terenkripsi"; pick any other zip →
   "Tidak bisa diimpor" with the list of what is accepted. In both cases the save is unchanged.
8. **Game running:** start the game, go back to the launcher, try Impor and Reset → "Game masih berjalan".
9. **Kirim Log** (Lanjutan) → the zip has `savedata.log` with one line per step above.

## 7. Checked on the PC (not on the phone)

`SaveData` and `SaveImport` were compiled on the host JVM against small stand-ins for the Android classes and run on
fixtures made from the PC release's real save (54 checks, all pass): the PC folder (root, `user/`, `.bak_` left
out), backup and its manifest (also re-checked with Python's `zipfile`/`hashlib`), an Apollo folder and an Apollo zip
(`param.sfo` → `param.bin`: title, subtitle, detail, list param), the own backup as a full restore, another release
(renamed dir), another game, a game `param.sfo`, encrypted `sdimg_` (folder and single file), a bare DAT (current
`param.bin` kept), a Weapon Pack zip, macOS junk, a zip-slip entry, a Windows backslash zip, a source that fails
mid-import (old save intact, no leftovers), the game running (nothing written), recovery after a cut-short swap,
reset and restore with `memory.dat`, merge keeping other dirs, the `UNKNOWN` folder, two backups in one second, and
pruning to the newest 10. Not run: the documents-provider walk (an SD card or USB folder) and the pickers, sheets and
share sheet on a phone.
