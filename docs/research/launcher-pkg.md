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

B4S, 2026-12-09: Tambah DLC (`pkg/DlcImport.java`) also takes a .zip of add-ons already unpacked (any folder in it
with `sce_sys/param.sfo`: CUSA01159, category `ac`, a content id), read in place through the zip's central directory
entry by entry and copied to `<dlcDir>/<content id>/` (temporary names, `param.sfo` last, `..`/absolute names never
written, an add-on with the same files skipped), and a picked DLC folder read by path ("Pilih Folder DLC"). In folder
mode it is offered too, a picked .pkg is unpacked at once (none is kept in GameSource), and the profile is written by
`prepareFolder` and again before every start. `PkgTest dlc-import|dlc-compare|dlc-same|dlc-selftest` run it on the PC:
the owner's two DLC zips (unpacked folders, and .pkg files) give the same 56 labels and the same content-dlc.bin, and
the folder zip's result is sha256-identical to the unpacked reference (670 files).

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
| `tools/app/pkgtest/` | `PkgTest index|check|prepare|synthetic|dlc-*` (`DlcTest.java`), `IndexCheck.java` (Java copy of pkgfs.c's decoding, synthetic packages), `pkgfs_test.c` |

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

Mulai 0.1.2:
- **Kunci 30 FPS** hanya membatasi tampilan, jadi kecepatan game tetap normal walau fps turun.
- **Lanjutan › Mode 30 fps bawaan game** membuat game jadi lambat (slow-mo) kalau HP tidak kuat 30 fps. Biarkan mati
  kecuali diminta.
- Kalau game masih berjalan di latar belakang, layar awal menampilkan **Lanjutkan Game** (kembali ke game yang sama)
  dan **Main Ulang** (tutup lalu mulai dari awal).

**Kalau ada masalah**
- Tekan **Kirim Log** (di layar awal, di tab Pengaturan, atau di pesan error) lalu kirim zip-nya ke
  pengembang lewat Telegram/WhatsApp/email. Isinya: game.log, log sebelumnya, info HP (device.txt), laporan
  crash terakhir, prepare.log. Ceritakan juga apa yang terjadi.
- Game langsung tertutup/crash? Coba **Pengaturan › Mode aman** (tanpa kode native, lebih lambat), lalu
  main lagi dan kirim log dari kedua percobaan.
- Versi aplikasi ada di layar awal dan tab **Tentang**; sebutkan saat melapor.
- Game macet, layar hitam, atau tertutup di GPU selain Adreno 6xx/7xx (misalnya Adreno 8xx)? Buka **Pengaturan › Driver
  GPU**: coba **Driver bawaan HP**, atau **Unduh driver…** lalu pilih build Turnip (untuk Adreno 8xx: "A8XX"/"gen8").
  Driver berlaku saat game dimulai lagi.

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

## 0.1.1 (2026-12-02 evening): the first testers' logs

Two logs from a Xiaomi 24129PN74G (SM8750, **Adreno 830**, Android 16) on 0.1.0 (`build/tester-logs/20261202-194528`,
`-195000`). The .pkg path worked: prepared in 767 ms, boot-linked verified, pkgfs read 7,885 files in 23 ms with ARMv8
AES, and the logos ran at 60 fps. Then:

| Log | What failed | 0.1.1 |
|---|---|---|
| bundled Turnip (Mesa 27.0-devel) | GPU label waits of 3.5-11.6 s, ~0 fps before the intro movie | (a) "Otomatis" uses Turnip only on Adreno 6xx/7xx; (c) stall detector; (h) downloadable a8xx Turnip builds |
| same run, app switch | `Failed to create swapchain: ErrorSurfaceLostKHR`, then STOP (exit 23) | (b) losing the surface is not fatal; (d) notice text |
| Qualcomm driver 512.800.71, 30 FPS | `vk_platform.h:73 Check ... ErrorOutOfHostMemory` at the first draw | (e) Check names its caller; (f) arena size probe; (g) the 30 FPS surface rate only where the panel has one |

- **(a) Driver "Otomatis"** (`AppFiles.effectiveDriver`, `DeviceInfo.turnipVerified`):
  - the bundled Turnip on Adreno 600-799 (the model is parsed from the GLES renderer name);
  - the phone's own driver on Adreno 8xx, on other GPUs and when the name is unknown. The game process queries the name
    itself when the launcher has not done it yet.
  - The Poco X6 (Adreno 710) is unchanged. The manual "Turnip bawaan" choice stays, and the setting's text says what
    Otomatis comes to on this phone.
- **(b) Surface loss** (`vk_swapchain.cpp`, `vk_platform.cpp`):
  - `Create` makes nothing while the app has no surface (`SurfaceUsable`), whatever the generation. Before, a Recreate
    after a 10 s stall ran with the surface already gone and the generation unchanged, and createSwapchainKHR's
    SurfaceLost stopped the game.
  - If the swapchain still cannot be made (the surface went between the check and the call, or the driver refuses it),
    the swapchain is left unpresentable instead of asserting, and the retired old one is destroyed.
  - `surface_lost` makes the next Create build a new VkSurfaceKHR. Acquire and present set it too when they get
    SurfaceLost.
  - Creating the Android surface and querying its formats no longer assert either.
  - The presenter already skips frames and waits at the flip on a condition variable while there is no surface
    (`WaitWhileBackground`, no busy wait). The new surface's generation brings it back.
- **(c) "GPU macet"** (`b4s/gpu_stall.c`):
  - What counts: a GPU label wait (`label_wait.c`) or a submission fence wait (`vk_semaphore.cpp`, whose first wait has a
    3 s timeout) of over 3 s, with the app in front the whole time. `window.cpp` keeps a count of background trips.
  - What it does: logs `GPU macet (GPU stall n): … driver: …` (the first 3, then every 10th) and `… went on after X s`,
    and writes `files/gpu_stall.txt` (pid, driver kind, seconds, count).
  - At its next start the launcher reads that file together with the exit (same pid). It shows "Game sempat macet", or
    the crash notice, with **Coba Driver bawaan HP** (or **Coba Driver Turnip** when an Adreno ran the phone's driver)
    next to **Coba Mode Aman**.
  - `gpu_stall.c` was unit-tested on Linux with a fake background counter.
- **(d) Crash texts** (`CrashReport.logHint`): the end of game.log decides the message (swapchain/SurfaceLost, device
  lost, Vulkan out of memory, unreadable .pkg, renderer assertion, guest exception). Exit codes 1, 21, 22 and 23 have
  their own texts.
- **(e) Check call sites** (`vk_platform.h`): both `Check` overloads take a defaulted `std::source_location`, and the
  assertion reads `vk::Result=… at file.cpp:line function`.
- **(f) Qualcomm out-of-host-memory: what was checked**
  - **Buffer arenas** (the most likely cause):
    - On Android the sparse arenas are 4 GiB pages (up to 8 GiB per arena). They are created lazily at the first draw
      through `Check(createBuffer)` (`buffer.cpp:180`), which is the ResultValue overload, i.e. `vk_platform.h:73`.
      Windows already clamped them to the driver's `maxBufferSize`.
    - Now, for every driver except Mesa Turnip: the same clamp, then a probe that creates (and destroys) one 2-page
      sparse buffer, halving down to 1 GiB pages. A driver that refuses even that gets the dense arenas (the Mali path:
      64 MiB pages, fully bound).
    - Turnip keeps 4 GiB pages, so the X6 is unchanged.
    - Caveat: the dense path was written for Mali and has never run. With it, the readback queue (made when the driver
      claims sparse support) still exists.
  - **A pipeline cache from another driver:** `vk_pipeline_cache.cpp` already retries with an empty cache when the
    driver rejects the data, and the second log shows "isn't compatible: rebuilding". The phone's own driver now gets
    its own cache folder anyway (`files/gpu-system`; Turnip keeps `files/gpu`).
  - **Descriptor pools:** 1024 sets per pool, asserted with their own message, not through this Check. Not the cause.
  - **Host memory import / dma-buf:** only with `BB_GUEST_IN_PLACE=1`, which is off by default. The Qualcomm driver
    lacks VK_EXT_external_memory_dma_buf, and the path is off.
  - **VMA allocations:** VMA keeps to `maxMemoryAllocationSize`; the stream buffer is 128 MiB.
  - **Swapchain formats:** B8G8R8A8/R8G8B8A8 UNORM with FIFO. Fine on that driver: it reached the first flip.
  - Either way, the next tester log names the failing call (e).
- **(g) 30 FPS:**
  - `B4S_FRAME_RATE=30` is set only when the display offers a refresh rate that 30 divides (within 0.5 Hz).
  - The native side ignores rates outside (0, 240].
  - A failed `ANativeWindow_setFrameRate` was never fatal: it only logs "refused".
- **(h) Driver manager** (`DriverManager.java`, Pengaturan > Driver GPU):
  - **Unduh driver…** lists every zip of `api.github.com/repos/whitebelyash/AdrenoToolsDrivers/releases` with release,
    date, size and a pre-release mark. The list is cached for an hour. Offline and rate-limit errors get their own
    messages, the rate limit with its reset time.
  - Downloads show progress and can be cancelled. The zip is checked: meta.json, `libraryName` present at the top,
    `minApi` ≤ the phone's API, at most 64 MB. Its top-level files are unpacked into
    `/sdcard/B4S/driver/<zip name>/`, with `source.txt`.
  - **Impor driver (.zip)** does the same for a picked file.
  - The list shows "name · driverVersion (zip, source)". **Hapus driver…** deletes one. Plain `.so` files in the
    folder still work.
  - The setting's value is `dir:<folder>`. `AppFiles.stageDriver` copies its library to
    `files/gpu_driver/custom_<folder>_<lib>`.
  - Changing the driver while the game still runs in the background asks to close the game.
  - device.txt and game.log's `B4S: device:` line name the driver: name, version, zip, source.
  - Checked against the real API (30 releases, two zips each) and `a8xx-turnip-gen8-V29.zip` (meta.json and
    libvulkan_freedreno.so at the top, minApi 28).

### Phone checklist for 0.1.1

1. Poco X6, upgrade over 0.1.0:
   - Pengaturan › Driver GPU says "Otomatis … Dipakai: Turnip bawaan (Adreno (TM) 710)";
   - game.log has `B4S: device: … GPU driver: bundled Turnip (libvulkan_freedreno.so)`;
   - boot, menu and a battle run as before: same fps, no `GPU macet` lines, `files/gpu` still used.
2. (b) Switch apps several times: mid-menu, mid-battle, during the intro movie and while loading. Also lock the screen
   and rotate.
   - In game.log: `B4S: Android surface gone`, `in the background, the game waits at its flip`, `Android surface ready
     (generation n+1)`, `New Android surface (generation n+1)`.
   - Play continues and there is no STOP.
   - Repeat once with env.txt `B4S_BACKGROUND_PAUSE=0` (the game runs on without a surface): no STOP either.
3. (c) Leave the game in the background for over 3 s: no `GPU macet` line. Seeing the notice needs a phone that stalls
   (the Adreno 830 tester with the bundled Turnip). After that run, the launcher shows "Game sempat macet … Turnip
   bawaan" with **Coba Driver bawaan HP**.
4. (d) A crash should no longer be reproducible on purpose after (b). Check the texts in a crash notice instead, e.g.
   `adb shell kill -SEGV <pid of :game>`: "Game crash (native…)" with the buttons Kirim Log / Coba Driver bawaan HP /
   Coba Mode Aman.
5. (h) Pengaturan › Driver GPU:
   - **Unduh driver…:** the list loads. Download `mainline-turnip-V32.zip` (progress shows, Batal works), then tap
     "Pakai Driver Ini".
   - game.log names it: `custom: Mainline Turnip v32 · Vulkan … (mainline-turnip-V32.zip, unduhan tu_v32)`. It either
     runs on the X6 or fails cleanly.
   - **Impor driver (.zip):** the same zip from Download.
   - **Hapus driver…:** removes it, and the setting falls back to Otomatis.
   - In airplane mode the list says "Tidak bisa terhubung ke GitHub".
6. (g) With 30 FPS on: `B4S: surface frame rate 30 fps` on the X6 (120 Hz panel with 60/30 modes), as before.
7. Adreno 830 tester:
   - Otomatis now picks the phone's driver.
   - If the OOM remains, the Check line names the failing call: send that log.
   - Then try Unduh driver › `a8xx-turnip-gen8-V29.zip`.

## 0.1.2 (2026-12-02 night): versionCode 3

APK `build/apk/b4s-0.1.2-android-arm64.apk`:
- 53.5 MB, sha256 `01abd04e552a0cbc9813d19a33db70184d7506922acfae057949ff850e156bc3`;
- libmain `ee3dca8a…c6f137` (rn4qsla);
- librecomp `b3ae278c…` (md5, unchanged).

| Report | 0.1.2 |
|---|---|
| Free Battle loads for ever when read from the .pkg (the same tester's extracted copy works) | (l) movie track fix + full byte-for-byte check of pkgfs, read logging |
| The game is gone after a trip to the background, or the phone reports it as not responding | (i) lifecycle logging, the UI-thread watchdog, a "destroyed by Android" notice, **Lanjutkan Game** / **Main Ulang** |
| "GPU macet" during loading screens | (j) a stall counts only when the GPU makes no progress |
| The phone's own driver on a phone with Vulkan below 1.3 | (k) marked unusable, never picked by Otomatis, crash notice offers **Pakai Turnip** |
| Slow motion with 30 FPS locked | (m) "Kunci 30 FPS" only caps presentation; the game's own 30 fps mode is a separate advanced setting |

### (l) The endless Free Battle loading (read mode)

- **What the logs show** (Xiaomi, Android 16):
  - from the .pkg: `[AvPlayer] … cs-bg_00.mp4 … 1 streams`, then `start, 0 video and 0 audio buffers`;
  - extracted, same tester: 2 streams and 8 video buffers.

  The character select's background movie lost its video track, so the game waits for a frame that never comes.
- **The file:** `cs-bg_00.mp4` has its `moov` at the end and two tracks, sound then video. The video track's last chunk
  ends at the end of the file (`build/launcher-tmp/mp4tracks.py`). All 153 movies of the game have 2 tracks.
- **The bytes are right:** `tools/app/pkgtest/pkgfs_verify.c` builds the native `pkgfs.c` on x86-64 (a new AES-NI path
  stands in for the ARMv8 one; both are checked against the portable AES at start). It compares every file of the index
  with the extracted folder and reports any file found only in the folder. Each file is read:
  - whole, with a chunk size that changes from file to file (4 MiB, 1 MiB + 17, 64 KiB, 100003, 7777, and 1 byte for
    tiny files);
  - around each 64 KiB block boundary of the first and last blocks;
  - at the last byte and the exact end;
  - with zero-length reads and reads past EOF (they must give 0);
  - plus random reads.

  Result (real base + v1.02 packages against the extracted `CUSA01159/uroot`, WSL, 4 threads, 48 min): **PASS — 7,885
  files, 30.02 GB byte for byte, 378,480 edge reads, 0 mismatches, 0 files only in the folder.** The rebuilt tool with
  0.1.2's logging read `cs-bg_00.mp4` again: PASS, plus the line `pkgfs: 17 reads in 11 s, 26.0 MB, errors 0, …`.
  A cut-short package copy (`build/launcher-tmp/err_test.c`, synthetic packages) gives -5 (EIO) at once, one
  `pkgfs: reading … failed` line per file, and no hang.
- **Cause (most likely, not proven on a phone):** packaged movies go through `AMediaExtractor_setDataSourceCustom`.
  Its `readAt` returned -1 at the end of the file (`n > 0 ? n : -1`). MediaExtractor's chunked reads treat a -1 after
  some bytes as an error, and the track that ends there was dropped.
- **Fix (two layers, `avplayer_android.cpp`):**
  1. `readAt` returns 0 at the end, like `pread`, and -1 only on a read error.
  2. If the custom source still finds fewer than 2 tracks (or none), the movie is copied once from the package into
     `files/movies/` and played through `setDataSourceFd`, the path extract mode uses. The log says
     `played from a copy`. The copies are kept for the next run, oldest removed first, under 768 MB in total. Since
     every movie has 2 tracks, a healthy custom source never copies anything.
- **Logging and robustness (`pkgfs.c`):**
  - The first failed read of each file is logged, up to 64 files: `pkgfs: reading <path> failed at <offset>, <n> bytes:
    <reason> (<code>)`.
  - Every 10 s while the game reads, one line: `pkgfs: N reads in 10 s, X MB, errors E, slowest S ms`.
  - Errors reach the game as a negative errno: `-EIO` for a package shorter than the index or a block that does not
    decompress, or pread's own error. `runtime_file.c` passes them on instead of returning short data.
  - No read loops for ever: `pread_full` retries only on EINTR, and a 0-byte pread inside the file is an error.

### (i) Background and return

- **Why the game was lost:** when Android destroys `GameActivity` (a configuration change the manifest does not take,
  or the system reclaiming it), SDL sends its quit event. `bb:window` then ends the process with exit 0, so it looked
  like a normal exit. Now:
  - the manifest takes the remaining configuration changes (`density`, `colorMode`, `touchscreen`, `mcc`, `mnc`,
    `fontWeightAdjustment`, `grammaticalGender`), so they no longer recreate the activity;
  - `onDestroy` without finishing writes `files/crash/destroyed` (pid and whether a configuration change caused it).
    The launcher's notice then says "Android membuat ulang layar game…" or "Android menutup layar game saat di latar
    belakang…";
  - the native side logs `B4S: SDL quit event (the window closed or the activity is being destroyed): the game ends`.
- **The UI thread never waits for the game:**
  - The surface goes to the renderer first in `surfaceChanged` and `surfaceDestroyed` (`b4sNativeSurface`: a short
    mutex, no wait for the render thread), before SDL's own calls.
  - SDL's JNI calls on the UI thread take `Android_ActivityMutex`. Any of them that takes over 200 ms is logged (`SDL …
    took N ms on the UI thread`).
  - A watchdog thread (`b4s:ui-watchdog`) logs the UI thread's Java stack after 3 s without an answer. Android declares
    an ANR at 5 s.
- **The lifecycle in game.log:** lines start with `B4S UI:` (`onCreate (new|recreated by Android)`, `onPause`,
  `onStop`, `onStart`, `onResume`, `onNewIntent`, window focus, configuration changes, `onTrimMemory`, the surface
  callbacks).
- **Launcher:** while the `:game` process runs, the start screen says "Game masih berjalan di latar belakang".
  - **Lanjutkan Game** brings back the same `GameActivity` (singleTask).
  - **Main Ulang** asks first, ends that process, waits 800 ms and starts a new game.
- **Not proven:** the Adreno 830 "not responding" report stalled inside the driver (`bb:Present` in an ioctl, Stable
  Turnip v2). The watchdog and the lifecycle lines will show where the UI thread waits the next time.

### (j) GPU stalls only without GPU progress

- `gpu_stall.c` keeps a progress counter, bumped by:
  - the command processor (`liverpool.cpp`, every 64 packets of graphics or compute);
  - a fence that advanced (`vk_semaphore.cpp`);
  - a written GPU label (`label_wait.c`).
- A wait (label or fence, `B4sStallWatch`) counts as a stall only after a full 3 s window with no progress at all and
  no trip to the background. Long loading frames with the GPU busy no longer count.
- The `… went on after X s` line stays.
- Tested on Linux (`build/launcher-tmp/st2/watch_test.c`): a progressing wait stays quiet, a stuck one is reported once,
  a background trip resets it.

### (k) The phone's own driver below Vulkan 1.3

- `DeviceInfo.systemVulkanUsable`: the system driver reports Vulkan 1.3 or newer.
- **Pengaturan › Driver GPU** lists it as "Driver bawaan HP (tidak bisa: hanya Vulkan X.Y, game butuh 1.3)". Picking it
  asks "Tetap Pakai?".
- **Otomatis** never picks it then: an Adreno gets Turnip.
- **The crash notice:** after `Vulkan 1.3 is required, but only X is supported`, it says (in Indonesian) that the driver
  in use has only Vulkan X and offers **Pakai Turnip** on an Adreno. **Coba Driver bawaan HP** is offered only when
  that driver has 1.3.

### (m) 30 FPS without slow motion

- **The report:** with "Kunci 30 FPS" the game ran slow. That setting also set `B4S_FPS30`, the game's own 30 fps mode,
  which steps a fixed 1/29.97 s per frame. The tester's battle step stayed at 1.00 at ~24.7 fps, i.e. 83 % speed.
  Unlocked, the step varied (1.39–1.57) and the speed was right.
- **Now:**
  - "Kunci 30 FPS" sets only `B4S_FRAME_CAP=30` (and `B4S_FRAME_RATE=30` where the panel has such a mode). The game keeps
    its variable time step.
  - The game's own mode is **Lanjutan › Mode 30 fps bawaan game** (pref `game_fps30`, off by default). It sets
    `B4S_FPS30=1` together with the cap, the 0.1.0–0.1.1 behaviour.
- **Migration:** the saved `fps=1` now means the cap only, so testers who had it on get the cap without slow motion.
- **Logs:** device.txt has `frame rate: …`, and game.log's `B4S: device:` line ends with `; frame rate: …`. The values:
  - "the game's own choice";
  - "30 fps cap only (B4S_FRAME_CAP=30; the game's variable time step)";
  - "the game's own 30 fps mode (B4S_FPS30: fixed time step) + 30 fps cap".

  With the game's mode on, the loader still prints `B4S: the game's 30 fps mode everywhere (B4S_FPS30)`.

### Phone checklist for 0.1.2

1. **(l) Read mode, tester's path:** Free Battle › character select › battle.
   - game.log: `cs-bg_00.mp4 … 2 streams` and video buffers > 0.
   - If the custom source fails anyway: `played from a copy (…/files/movies/cs-bg_00.mp4), 2 tracks`, and the screen
     goes on.
   - `pkgfs: N reads in 10 s …` lines appear while loading, with `errors 0` and no `pkgfs: reading … failed`.
   - Compare the Free Battle loading time with extract mode.
2. **(i)** In menu, battle, a movie and loading:
   - Home and back (recents), lock and unlock, rotate, toggle dark mode, change the font size in Settings.
   - Each time: the same game comes back. game.log has the `B4S UI:` lines and no `SDL quit event`.
   - With the game in the background, open the launcher: "Lanjutkan Game" returns to it; "Main Ulang" asks, then starts
     fresh.
   - If the game is lost anyway, the launcher's notice says which: Android recreated it, or the system closed it.
   - If a `UI thread stuck for … ms at:` stack appears, send that log.
3. **(j)** Long loads (Free Battle, story) with the stall detector: no `GPU macet` line on the X6. On the Adreno 830
   with Turnip, real stalls are still reported.
4. **(k)** On a phone whose own driver is Vulkan 1.1 (the Poco X6's Qualcomm driver):
   - Driver GPU shows "tidak bisa: hanya Vulkan 1.1", and picking it asks first.
   - Forcing it shows the Indonesian notice with **Pakai Turnip**.
   - Otomatis stays on Turnip.
5. **(m)** With "Kunci 30 FPS" on, a battle runs at normal speed even below 30 fps (compare a timed action or the
   in-game clock with unlocked). device.txt and the device line say `30 fps cap only`, and there is no `B4S_FPS30` line.
   With **Mode 30 fps bawaan game** on: the `B4S_FPS30` line appears, and below 30 fps the game slows (expected).
6. **Upgrade over 0.1.1:**
   - A saved "Kunci 30 FPS" stays selected and now means the cap only.
   - `app_test.sh` / `app_bench.sh` (`--ez autostart true`) work as before.
