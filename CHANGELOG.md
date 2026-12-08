# Changelog

B4S-Android: Sengoku Basara 4 Sumeragi (PS4, Japan, CUSA01159, update 01.02) on Android arm64.

Figures come from the Poco X6 (Snapdragon 7s Gen 2, Adreno 710, bundled Turnip) and from testers' logs. Unless
noted they are for the Osaka free battle. The runs behind them are in
[docs/research/poco-runs-2026-12-07.md](docs/research/poco-runs-2026-12-07.md) and in the commit messages.

## 0.1.4 (versionCode 62), not released yet

Everything since the GitHub pre-release `dev-0.1.3-dev18` (2026-12-06). Testers had most of it in the builds
0.1.3, 0.1.3a and 0.1.3-dev24 to dev35. New since dev35:
- save data management;
- the reworked ADPF hint session;
- the fix for the Ringan and Super Ringan effect patch;
- the opt-in switches for CPU per draw and memory.

The APK carries the recompiled module all6c-sr (71 variants, `librecomp.so` md5 `676542ab…`). It adds the
variants for the menu size and for Super Ringan's 360p. The GitHub release asset `recomp-all6c` is older (see the
README's module note).

### Performance

- **Menus at the render size.** Every preset now draws the title, main menu and character select at its own
  size instead of 1920x1080 (`make_patches.py --menu-res`, with a native variant for the loader). Kualitas main
  menu: 19.0 → 30.0 fps. Ringan: 16-18 → 30.0 fps. Battle unchanged (26.4 fps).
- **Low-latency mode on by default.** At most one frame waits between the game's flip and the display.
  - Frame to screen: Kualitas 134-226 → 46-51 ms (27.4 → 26.4-26.7 fps); Ringan ~180 → ~60 ms (30.0 fps both).
  - `B4S_LOW_LATENCY=0` or the launcher's "Mode latensi rendah" turns it off.
- **Vulkan memory.** The BDA page table and fault buffer are made only when shaders read them: 1,298 → 779 MiB
  on the Poco X6 (`B4S_BDA_TABLE=full` restores them).
- **Game speed in heavy scenes.** The game's frame step limit is raised to 6 frames (`B4S_DELTA_LIMIT`). The
  game keeps real speed down to 10 fps (5 in its 30 fps scenes); before, battles that dipped to 10-14 fps ran in
  slow motion.
- **Short taps are no longer lost.** A press that starts and ends between two pad reads is held for one read
  (`B4S_PAD_BUFFERED=1`). dev23 lost 27-60 % of 40 ms taps below 30 fps; dev26 saw 9 of 9.
- **Package reader.** The `.pkg` blocks are inflated with libdeflate (inflate time halved; zlib with
  `B4S_PKG_INFLATE=zlib`). Read-ahead, a larger RAM cache and a disk cache exist but are off by default.
- **Thread placement.**
  - Fast cores are found from `cpu_capacity`. On a Helio G99 the in-order A55s were counted as fast cores.
  - With one or two fast cores, the frame threads stay on them and the helpers go to the other cores.
  - With a lone prime core next to a middle cluster (Snapdragon 8 Gen 1), the middle cluster is kept too
    (`B4S_KEEP_MIDDLE=1`). On dev27 that tester's four render threads all sat on one core: 21.5 fps in battle,
    the main thread waiting for a CPU 72-74 % of its busy time. Not measured since the change.
- **ADPF hint session reworked** (on by default, as before).
  - It reports the busiest frame thread's real work per frame, not the present interval.
  - It runs on every phone, drops dead threads and retries up to 3 times.
  - It reads the thermal headroom often enough to get a forecast.
  - The Poco X6 refuses hint sessions, so nothing changes there. Not yet measured on a phone that accepts them
    ([docs/research/adpf.md](docs/research/adpf.md)).

### Graphics presets

- **New presets** in Pengaturan › Grafis:
  - Tinggi (720p, 2048² shadows, for flagships);
  - Kualitas (540p, 512² shadows, the default);
  - Seimbang (adds no water reflection and a simple motion blur);
  - Ringan (480p; also no motion blur, DOF, bokeh, bloom or god rays);
  - Super Ringan (Ringan at 360p);
  - Kustom (the old resolution list).

  Installs with a saved non-default resolution become Kustom, so nobody's picture changes on update.
- **Measured at a 60 fps limit** (the GPU at full clock):
  - Seimbang 31.4 fps against Kualitas 26.5 (+18 %);
  - Super Ringan 38.7 against Ringan 33.5/34.8 (+13 %);
  - Super Ringan with Bayangan Mati 43.7 (+28 %).
- **Bayangan Aktif/Mati.** A data-only layer over any preset: no shadow map is drawn and surfaces take the game's
  own no-shadow path. It saves ~118 draws a frame in battle and 666 on the preparation screen. With Super Ringan
  and Bayangan Mati the preparation screen runs at 30 fps on the Poco X6.
- **Ringan and Super Ringan** also turn off the stage fog, lower the effect tier (medium on Ringan, low on Super
  Ringan; cull distance 6000) and cap anisotropic filtering at 4x.
  - Fog off: ~47 fewer post-process pass begins and ~0.5 ms of GPU a frame.
  - The effect tier is not measured yet. In dev35 its values went to the wrong object (see Fixes), and the start
    gate spawns no effects anyway.
  - 4x anisotropy: about +2 %, within the noise.
- **Batas FPS.** 30 by default for every install; 60 only when picked, labelled experimental. The game still runs
  its preparation and 出陣 screens at 29.97.
- **Kualitas tekstur** (Otomatis / Rendah / Penuh, `B4S_TEX_MEM`). Otomatis lowers large BC textures by one or
  more mip levels (down to 1024 px) only on drivers that store BC textures decompressed (Mesa PanVK on Mali). On
  the Poco X6, Otomatis keeps full size.

### Compatibility per GPU

- **Mali-G57 MC2** (Helio G99/G100, Mesa PanVK, Super Ringan, shadows off), dev27 → dev30:
  - Vulkan images 1,126 → 286 MiB;
  - mean fps 14.0-17.6 → 26.1;
  - slow-motion time 27 % → 2 %;
  - allocation failures 193-1,094 → 0.
- **Adreno 618** (Snapdragon 720G/732G, Android 12): plays since dev34.
  - The renderer asks for a Vulkan 1.3 instance when Android's loader reports 1.1 (Android 12 and older).
  - Pixel shaders are built without subgroup operations when the GPU has none in fragment shaders. Before that,
    the device was lost on the main menu's first 3D draw with every driver and setting.
  - dev34: 6.7 minutes, 385 of 401 samples at 20-34 fps, game speed ~100 %.
- **Adreno 710** (Snapdragon 7s Gen 2): 30 fps in battle on Ringan or Super Ringan, menus 30 fps.
- **Adreno 730** (Snapdragon 8 Gen 1): the thread placement fix above; Seimbang suggested. This chip throttles
  hard; keep the 30 fps limit.
- **Adreno 740 and newer:** Kualitas suggested. Adreno 8xx runs on the phone's own driver: the bundled Turnip is
  not verified there.

### Launcher

- **New layout:** Beranda / Pengaturan / Tentang.
  - Beranda: the game's art read from the player's own files, the Main button, a status block (game files, GPU
    driver, preset, available RAM, version), Kirim Log.
  - Pengaturan: Grafis, Performa, Kontrol, Driver GPU, Data game, Lanjutan.
  - Tentang: version, credits, licences, the last crash report, the source link.
- **Setelan disarankan** on Beranda applies the preset suggested for the phone's GPU in one tap, with shadows,
  Kualitas tekstur Otomatis, a 30 fps limit, the game's own 30 fps mode off, Mode aman off, low latency on, the
  picture at the game's size, and no GSR or frame generation.
- **Low-memory notice** before Main when available memory is under 3 GB ("Memori HP hampir penuh"). It never
  blocks the game.
- **Crash notice.** When the system killed the game (SIGKILL, low memory), the notice gives a memory hint
  instead of offering Mode aman. Mode aman runs every function under FEX: a Helio G99 tester fell to 10-15 fps
  after taking it.
- **Kirim Log** also carries the shaders a GPU hang named (`hang_shader_*.bin`, the newest 4 from the last day)
  and `savedata.log`.
- **Cache data game** (Mati / 2 / 4 / 8 GB, off by default) and "Hapus Cache Data Game", for the package reader's
  disk cache.

### Save data

- Pengaturan › Data game › Save data: **Backup Save**, **Impor Save**, **Reset Save**. The save is
  `/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000`, the same layout as the PC port.
- **Backup Save:** a zip in Download with `b4s-save-manifest.json` (every file's size and SHA-256), shareable.
- **Impor Save**, from a zip, a file or a folder:
  - this app's backup (a full restore, checked against its manifest);
  - a decrypted PS4 save (Apollo Save Tool or Save Wizard; `param.sfo` becomes `param.bin`);
  - the PC port's user folder at any level, or a zip of it;
  - `BSR4_SUMERAGI.DAT` alone.

  Encrypted PS4 saves are refused with a hint to decrypt them on a PS4 first.
- **Reset Save** deletes the save, after a backup.
- **Safety:**
  - Every change makes an automatic backup first (`/sdcard/B4S/backup`, the newest 10 kept).
  - Changes are staged and swapped in with renames that undo themselves.
  - Nothing changes while the game runs.
- Checked on the PC against fixtures made from a real save (54 checks). Details:
  [docs/research/savedata-backup-import.md](docs/research/savedata-backup-import.md).

### Fixes

- **Crash in the event movie evm014_51 on 0.1.3** ("nested native activations ... 0xc332e0"). The font canary
  in every patch file jumps into a code cave. The recompiled text parser never returned from it, and after 2,048
  levels the bridge aborted. Such functions now run under FEX
  ([docs/research/crash-evm014.md](docs/research/crash-evm014.md)).
- **"Slow motion" in the perf line on fast phones.** It read 25-55 % while the game ran at real speed. The
  game-speed figure now comes from the game clock's running total.
- **Sound kept playing in the background.** The audio devices pause while the game waits in the background.
- **Adreno 618: device lost in the main menu,** and **Android 12: "Vulkan 1.3 is required"** (see Compatibility
  per GPU).
- **Ringan and Super Ringan: crash in battle with the effect patch (dev35).** The battle-start effect block
  dereferenced the `sEffect` pointer twice. Its values were written into another object, and a tester's phone
  crashed 4.5 minutes in. Fixed in `make_patches.py` (36df391); the two patch files are made again.
  <!-- Keep this line only once the two bundled *-mobile-max.bin files are regenerated (docs/release/CHECKLIST.md §1). -->

### Opt-in and experimental (off by default)

None of these changes anything unless it is set in `/sdcard/B4S/env.txt` (or, where named, in the launcher).
[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) §8 lists each switch.

- **`B4S_PM4_STREAM_REUSE=1`: off by default, under test.** It reuses a stream copy for later draws of the same
  submission. In the dev23 logs at the same clock, the GPU command thread went from 14.9 to 12.2 µs a draw
  (−18 % cycles), 17.7-18.8 → 13.7-14.9 ms a frame
  ([docs/research/cpu-per-draw-plan.md](docs/research/cpu-per-draw-plan.md)).
- **`B4S_STREAM_REUSE_SLOTS=N` and `B4S_CRUMB_EVERY=N`: off by default, under test.**
  - `B4S_STREAM_REUSE_SLOTS`: a larger reuse memo with a better slot hash.
  - `B4S_CRUMB_EVERY`: GPU breadcrumbs per group of N commands instead of two per draw.
- **`B4S_MEM_ADAPT=1` (memory governor) and `B4S_MEM_PROFILE=low|auto` (smaller fixed sizes on 8 GB phones): off
  by default, under test.**
  - The governor frees idle textures and trims the staging rings only when memory is short.
  - The profile is expected to save ~160-270 MiB of Vulkan memory.
  - Details: [docs/research/memory-adaptive.md](docs/research/memory-adaptive.md).
- **Stats lines** (on with `BB_FRAME_STATS=1`):
  - "CPU per frame" (`B4S_CPU_STATS`);
  - memory and CPU contention (`B4S_MEM_STATS`);
  - "PM4 draws";
  - "pkgfs stats" (`B4S_PKG_STATS`);
  - "Pad input".
- **Present path:**
  - frame generation (`B4S_FRAMEGEN`): Bloodframe with the player's own `Lossless.dll` (never bundled), only in
    an APK built with `libbloodframe.so`;
  - Snapdragon GSR sharpening (`B4S_UPSCALE=gsr`, "Penajam gambar");
  - vsync pacing (`B4S_PACE_VSYNC=1`).
- **CPU and threads:**
  - thread budget (`B4S_THREAD_BUDGET=1`);
  - lean audio mixing (`B4S_AUDIO_LEAN=1`, bit-exact on the host test, 101.5 → 59.7 µs a render);
  - early draw preparation for PM4 buffers (`B4S_PM4_PREP_EARLY=1`);
  - the native nDraw path (`B4S_NDRAW_NATIVE=mesh`), now with stored slot pipelines and adaptive prep lanes.
- **GPU time tools:**
  - per-pass profiler (`BB_GPU_PROFILE=2`);
  - Turnip render-pass trace (`BB_TU_TRACE=1`);
  - learned DONT_CARE depth stores (`BB_TBR_DISCARD=1`).
- **Package reader:** read-ahead (`B4S_PKG_THREADS`, `B4S_PKG_READAHEAD_KB`) and a larger RAM cache
  (`B4S_PKG_RAM_CACHE_MB`).
- **Patch switches** in `make_patches.py` for tests: `--no-stage-image-filter`, `--effect-lod-scale`, and the
  ones Ringan and Super Ringan now use.

### Tools and repository

- The repository moved to `PotatoRecomp/B4S-Android` on 2026-12-06.
- `tools/bbprobe/check_patches.py` checks patch files the way the loader takes them, and with `--module`
  against the recompiled module's variants.
- `fetch_deps.sh` gained `deflate` (libdeflate v1.25), `framegen` (Bloodframe sources) and the Snapdragon GSR
  shader in `deps`.

## 0.1.0 to 0.1.3 (2026-12-02 to 2026-12-06)

- **0.1.0** was the first tester launcher: it reads the game from the player's `.pkg` files and builds the boot
  files on the phone. The APK bundles the game's code recompiled ahead of time (`librecomp.so`, FEXCore for the
  rest).
- **0.1.1** added the driver choice, surface loss handling, the GPU stall notice and the driver manager.
- **0.1.2** added movies from the `.pkg`, returning to the game, and 30 fps without slow motion.
- **The 0.1.3 dev builds**, up to the GitHub pre-release `dev-0.1.3-dev18`:
  - the present fix (keep the swapchain on `VK_SUBOPTIMAL_KHR`, wait outside the submit lock): Poco X6 menu
    15.9 → ~30 fps, battle 21.6 → 26.2 fps;
  - small guest copies batched for the copy threads;
  - GCN NaN rules in the shader translator;
  - the depth-bias floor on shadow targets;
  - the first native nDraw paths (off).
