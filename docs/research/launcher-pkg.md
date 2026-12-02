# Launcher for testers: the game from the player's .pkg files (2026-12-02)

The app now works like the owner's Utage port: the game's code is in the APK (`librecomp.so`, recompiled
ahead of time; `libmain.so` with FEX for what it leaves out), and the player supplies the game data as their
own `.pkg` files, chosen in the app. Testers need no PC, no adb and no `env.txt`.

**Not run on a phone yet.** Everything below was checked on the PC (Java on the real packages, the native
reader on Linux x86-64 and under qemu-aarch64 with synthetic packages). The phone checklist is at the end.

## Decision: (B) play straight from the .pkg, (A) unpack once as the fallback

Both are built; the player picks one when the game is prepared ("Cara memuat game"). B is the default and
the recommendation.

| | (A) Ekstrak (unpack once) | (B) Baca langsung (read from the .pkg) |
|---|---|---|
| Storage | the .pkg (30 GB) **plus** the unpacked folder (30 GB), unless the player deletes the .pkg | the .pkg only |
| First preparation | ~30 GB written through FUSE: tens of minutes on a phone | ~3-4 s on the PC (boot-linked.bin + index); estimate 5-15 s on a phone |
| Reading during play | plain files | AES-XTS decrypt + zlib for the blocks read |
| Code | Java only (`PkgExtractor`) | Java index + a small native reader (`runtime/b4s/pkgfs.c`, ~600 lines) |

Why B is feasible and fast enough:

- **Layout.** In this game's fPKGs every file is one contiguous run of 64 KiB blocks in the inner PFS image,
  and 88 % of the base package's blocks are stored raw (435,913 raw, 58,749 zlib, 1 before an alignment gap;
  the update: 421 raw, 61 zlib). So most reads cost only the XTS decryption, which the ARMv8 crypto
  instructions do at well over 1 GB/s per core; zlib touches 12 % of the blocks.
- **I/O.** The extracted game is read through the same `/sdcard` FUSE path today, so B adds no I/O, only the
  decryption and inflation. Random access is a positional read of the blocks needed (whole runs straight
  into the game's buffer, up to 32 blocks per `pread`; partial blocks through a 64-block cache).
- **Parsing once.** The packages are parsed in Java when the game is prepared (the existing, validated
  `PkgFileSystem`); the native side only gets an index (keys, the PFSC block tables, the merged tree), so no
  PKG/PFS parsing runs in the game process. Opening the 30 GB base package takes ~0.2 s on the PC.
- **Base + update.** The update is laid over the base exactly as the validated game folder
  (`F:\PS4\CUSA01159\uroot`, `OverlayFs`): the index holds the merged tree with each file's package.
- **Retail packages** are refused with a clear message: their keys don't decrypt with the published fPKG
  keysets (`PkgException.NOT_FAKE` → "PKG ini terenkripsi (PKG retail/asli PSN)…").

A is kept for phones where B turns out slow or for players who prefer it; it unpacks into
`/sdcard/B4S/CUSA01159`, the same folder the adb tests use (resumable: a cancelled run carries on).

DLC (`ac` packages) are always unpacked (small) into `/sdcard/B4S/dlc/<content id>/`, with
`boot/content-dlc.bin` declaring their labels; the loader gets `--dlc-dir`. Not tested with a real DLC
package (none on this PC).

## What runs where

```
Launcher (Java, app process)                          Game (:game process)
  pick .pkg files (SAF, read grants kept)               GameActivity: opens the picked files again,
  GamePreparer.check: header, fPKG keys, title,           B4S_PKG_FDS=<fd,fd>, B4S_PKG_INDEX=files/pkg/game.idx
    category gd/gp/ac, update APP_VER 01.02             loader.c → b4s_pkgfs_init: index, package sizes,
  "Siapkan game" (GamePreparer.prepare):                  CRC-32 of 3 sample files per package, AES self-test
    eboot.bin + modules → BootLinker →                  runtime_file.c: /app0, /hostapp from the packages
      boot-linked.bin, SHA-256 must be f905f2f1…          (open/read/pread/lseek/fstat/stat/getdents/access;
    read: PkgIndex → files/pkg/game.idx                    BB_MODS_DIR files still win)
          + files/pkg/app0/sce_sys/{param.sfo,           AvPlayer: movies through AMediaDataSource
            icon0.png,pic1.png}, the menu rtex
    extract: PkgExtractor → /sdcard/B4S/CUSA01159
    DLC: unpacked + content-dlc.bin
    bundled boot files (assets/boot) → /sdcard/B4S/boot
    marker: settings "prepared_sig" (files + mode + VERSION)
```

### Files

| File | What |
|---|---|
| `app/.../pkg/GamePreparer.java` | the preparation, without Android (also run by `tools/app/pkgtest`); Indonesian messages |
| `app/.../pkg/PkgIndex.java` | the index writer ("B4SPKIX1", format in its comment) |
| `app/.../pkg/PkgFileSystem.java` | `indexLayer()` added (keys, PFSC table) |
| `runtime/b4s/pkgfs.c`, `pkgfs.h` | the native reader: index, AES-XTS (ARMv8 instructions, checked at start against the portable AES; portable fallback), zlib, block cache, CRC self-check |
| `runtime/pcport/runtime_file.c` | `B4S:` hooks, `#ifdef B4S_ANDROID` |
| `runtime/gpu/compat/avplayer_android.cpp` | movies from the packages through `AMediaExtractor_setDataSourceCustom` |
| `runtime/b4s/loader.c` | `b4s_pkgfs_init_from_env()` after `runtime_file_configure` |
| `runtime/CMakeLists.txt` | `pkgfs.c` in `b4s_core`, `z` linked |
| `app/.../LauncherActivity.java`, `GamePage`, `SettingsPage`, `AboutPage`, `Ui`, `Sheet` | the Utage-style start screen and tabs |
| `GameSource`, `DeviceInfo`, `CrashReport`, `LogShare` | chosen files and the marker; device.txt and GPU checks; the last exit (ApplicationExitInfo); "Kirim log" zip |
| `GameActivity.java`, `AppFiles.java` | the env: B4S_PKG_*, Mode aman (`B4S_RECOMP=none`), stats, `--app0`, `--dlc-dir`; driver "auto" |
| `app/build.gradle` | `NOTICE.md` copied into the APK's assets (About › Lisensi) |
| `tools/app/pkgtest/` | `PkgTest index|check|prepare|synthetic`, `IndexCheck.java` (Java copy of pkgfs.c's decoding, synthetic packages), `pkgfs_test.c` |

### Checks the player sees (Indonesian)

| Case | Where | Message (start) |
|---|---|---|
| another game | pick | "Ini game lain: <ID> (<title>). Yang dibutuhkan Sengoku Basara 4 Sumeragi versi Jepang, CUSA01159." |
| update not 01.02 | pick | "Ini update versi X. Yang dibutuhkan update 01.02: kode native dan patch game dibuat untuk versi 01.02." |
| retail / encrypted | pick | "PKG ini terenkripsi (PKG retail/asli PSN), jadi tidak bisa dibaca. Pakai PKG fake-signed (fPKG)…" |
| PS3/Vita or not a pkg | pick | "ini .pkg PS3/PS Vita, bukan PS4." / "bukan file .pkg PS4." |
| truncated download | pick, prepare | "file rusak atau belum selesai diunduh/disalin…" |
| not enough space (extract) | mode choice, prepare | "Butuh X GB, tersedia Y GB…" shown **before** unpacking |
| boot-linked.bin not the tested file | prepare | "boot-linked.bin yang dibuat dari game ini tidak sama dengan file versi 01.02 yang sudah diuji…" |
| Vulkan missing / older than 1.3, non-Adreno GPU | Play (once per GPU) | "Vulkan di HP ini versi X; game butuh Vulkan 1.3…" / "GPU … belum pernah diuji…" |
| the game ended abnormally | next launcher start | "Game tertutup tiba-tiba" + reason + log tail, "Kirim Log", "Coba Mode Aman" |
| a picked file moved or changed | Play | "File .pkg tidak ditemukan…" |

## PC validation (2026-12-02)

- `PkgTest index` on the owner's base + update: 7,885 files (the game folder's count), index 4.7 MB written
  in 114 ms; its Java reader (`IndexCheck.Reader`, the same decoding as pkgfs.c) equals `PkgFileSystem` on 347
  files / 992 MB (all of the update, the check files, a sample of the base, odd pieces through partial blocks).
- `PkgTest prepare … read`: boot-linked.bin from the packages is the tested file
  (`f905f2f1…370f7e`), index identical to the above; 3.3 s on the PC. The "Mod.English" 01.02 update gives the
  same boot-linked.bin (its eboot.bin is the official one) and 7,927 files: it can be used.
- `PkgTest check`: base → base, update → update, Mod.English → update, the PS3 `BLJM61248` parts → "PS3/PS Vita".
- `PkgTest prepare … extract` on E: (30 GB, resumed after an interruption): see the report of the run.
- `pkgfs_test.c` (synthetic packages from `PkgTest synthetic`: encrypted and plain images, 64 KiB and 32 KiB
  blocks, raw/zlib blocks, both before alignment gaps, a short last block, PKG-entry files, an update over the
  base): FIPS-197 and IEEE 1619 vectors, CRCs of every file with 5 read sizes, case-insensitive and untidy
  paths, 8 reader threads; passes with gcc + ASan/UBSan, with TSan, and with the NDK for arm64 under
  qemu-aarch64 (the ARMv8 AES path).

## Later: shader prewarm (hook only)

`GamePreparer.prepare` has the hook after the index/DLC step ("Hook: a shader prewarm step goes here").
TODO: build the renderer's pipeline cache from a seed list (as Utage's `initial_pipeline_cache.db`) on the
phone, with progress in the same sheet; skip on later preparations unless the driver or app changed.

## Tester guide (Bahasa Indonesia)

**Yang dibutuhkan**
- HP Android 11 ke atas, arm64. Paling cocok: GPU Adreno 6xx/7xx (Snapdragon). GPU lain (Mali, PowerVR,
  Xclipse) belum diuji dan kemungkinan belum jalan.
- File game milikmu sendiri dalam bentuk **.pkg fake-signed (fPKG)**:
  - **game dasar** Sengoku Basara 4 Sumeragi Jepang, **CUSA01159** (kategori gd, ~30 GB);
  - **update 01.02** (wajib, ~29 MB; update 01.02 mod bahasa Inggris juga bisa);
  - **DLC** (opsional).
  PKG retail (terenkripsi PSN) tidak bisa dipakai.
- Simpan file .pkg di memori HP (misalnya folder Download). Mode "Baca langsung" tidak butuh ruang tambahan;
  mode "Ekstrak" butuh ~30 GB lagi.

**Pasang dan jalankan pertama kali**
1. Pasang APK, buka **B4S Sumeragi**.
2. Tekan **Izinkan Akses File** → nyalakan "Izinkan akses untuk mengelola semua file" → kembali.
3. Tekan **Pilih File Game** → pilih file game dasar dan update 01.02 (boleh sekaligus, ditambah DLC).
   Aplikasi langsung memeriksa: judul, versi, dan apakah PKG bisa dibaca.
4. Tekan **Siapkan Sekarang** → pilih **Baca langsung dari .pkg (disarankan)**. Tunggu sampai "Game siap
   dimainkan" (beberapa detik). Langkah ini hanya sekali; diulang otomatis kalau file .pkg diganti.
5. Tekan **Main**.

Selama main: tombol Back = keluar (ada konfirmasi). Pengaturan (resolusi, 30 FPS, tombol sentuh, dll.) ada
di tab **Pengaturan** dan berlaku di start berikutnya.

**Kalau ada masalah**
- Tekan **Kirim Log** (di layar awal, di tab Pengaturan, atau di pesan error) lalu kirim zip-nya ke
  pengembang lewat Telegram/WhatsApp/email. Isinya: game.log, log sebelumnya, info HP (device.txt), laporan
  crash terakhir, prepare.log. Ceritakan juga apa yang terjadi.
- Game langsung tertutup/crash? Coba **Pengaturan › Mode aman** (tanpa kode native, lebih lambat), lalu
  main lagi dan kirim log dari kedua percobaan.
- Versi aplikasi ada di layar awal dan tab **Tentang**; sebutkan saat melapor.

## Phone checklist (for the main session; not run)

APK `app/build/outputs/apk/release/app-release.apk` (see the report for its sha256), libmain `1f71a3a0…`,
librecomp `b3ae278c…` (md5).

1. **Upgrade install over the current app** (prefs kept). With `/sdcard/B4S/CUSA01159` + `boot/` present and no
   package chosen: the start screen says "Siap dimainkan (folder CUSA01159)"; `tools/phone/app_test.sh start`
   (`--ez autostart true`) starts the game as before; `app_bench.sh` unchanged. game.log: no `pkgfs` lines.
2. **Fresh tester path, read mode.** Clear the app's data (or a second phone). Copy the base and update
   .pkg to `/sdcard/Download` (or use the ones already on the phone). Grant access → Pilih File Game (both at
   once) → check the result sheet (✓ game dasar v01.00, ✓ update v01.02) → Siapkan Sekarang → Baca langsung.
   Time it; `/sdcard/B4S/logs/prepare.log` must say boot-linked `f905f2f1… (the tested v1.02 file)` and the
   index line. Start screen shows the game's icon.
3. **Play from the packages.** game.log must have `pkgfs: the game is read from 2 package(s): 7885 files …
   6 files checked; AES ARMv8 instructions; N ms` (note N), then the usual boot. Check: Capcom logo, intro
   movie (AvPlayer from the package: `Runtime: AvPlayer … streams`), title, menu, a battle. Compare loading
   times and battle fps with the folder build (step 1). If `AES portable` appears on the X6, report it.
4. **Mismatches.** Pick the Mod.English update (should be accepted, game in English text?), a PS3 part
   (`BLJM61248`: "PS3/PS Vita"), any non-pkg file ("bukan file .pkg PS4").
5. **Extract mode** (optional, ~30 GB): Game › Ganti Cara Memuat › Ekstrak: the sheet shows needed/free GB
   before starting; Batal mid-way keeps the files, Siapkan again resumes.
6. **Kirim Log**: the share sheet offers a zip with device.txt (GPU name, Vulkan, settings, native on/off),
   game.log, game-prev.log, prepare.log.
7. **Mode aman**: turn on, start: game.log `B4S_RECOMP=none` path (recomp bridge off), slower; turn off again.
8. **Crash notice**: kill the game process from adb (`adb shell am crash io.github.dezer04.b4s:game` or
   `kill -SEGV`): the launcher shows "Game tertutup tiba-tiba" once; a normal Keluar shows nothing.
9. **env.txt editor**: Pengaturan › Opsi Pengujian: existing lines shown; edit, save, `adb shell cat
   /sdcard/B4S/env.txt` matches.
10. Rotate the launcher (portrait/landscape layouts), About › Lisensi & Kredit Lengkap shows NOTICE.md.
