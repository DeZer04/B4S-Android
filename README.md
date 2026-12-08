# B4S-Android

Sengoku Basara 4 Sumeragi (PS4, Japan, CUSA01159, update 01.02) on Android arm64.

- **Game code:** the game's x86-64 code is recompiled ahead of time to arm64 (`librecomp.so`, `tools/recomp`).
  FEXCore runs whatever the module leaves out.
- **System libraries:** the PS4 system libraries are reimplemented per function (`runtime/pcport`, from krixsan's
  Basara-4-Sumeragi-Native-PC).
- **Renderer:** a shadPS4-derived renderer (`runtime/gpu`) translates the GPU commands to Vulkan. It runs on the
  bundled Turnip on Adreno and on a custom Vulkan 1.3 driver (Mesa PanVK) on Mali.
- **Launcher:** reads the game straight from your `.pkg` files or from an unpacked folder, and suggests settings
  per GPU.

**No game files are included.** You need your own dump of the game and its 01.02 update, either as fake-signed
`.pkg` files or as an unpacked folder. The launcher prepares everything else on the phone. Never commit or upload
game files.

## Status (2026-12-07, release 0.1.4)

Measured on testers' phones and on the Poco X6 with the test builds up to 0.1.3-dev35. 0.1.4 has the same
renderer and presets. It adds save data management, the reworked ADPF hint session, the fix for Ringan's and Super
Ringan's battle-start effect patch, and new opt-in switches ([CHANGELOG.md](CHANGELOG.md)). All figures are for
the Osaka free battle unless noted.

| GPU (phone) | Driver | Preset | Result |
|---|---|---|---|
| Adreno 710 (Snapdragon 7s Gen 2, Poco X6) | bundled Turnip | Ringan / Super Ringan | 30 fps in battle, menus 30 fps, ~60 ms from a frame to the screen |
| Adreno 730 (Snapdragon 8 Gen 1) | Turnip | Seimbang | plays; this chip throttles hard, so keep the 30 fps limit |
| Adreno 618 (Snapdragon 720G/732G, Android 12) | Turnip | Super Ringan, shadows off | 25-31 fps in battle since dev34. Earlier builds hung in the main menu |
| Mali-G57 MC2 (Helio G99/G100) | Mesa PanVK (custom) | Super Ringan, shadows off | ~26 fps mean since dev30, up from ~14. The stock Mali driver is Vulkan 1.1 and does not run the game |

Notes:

- The preparation screen before a battle is the heaviest screen. It runs at 16-20 fps with shadows on, and at
  30 fps on the Poco X6 with Bayangan Mati.
- Weaker phones are limited by the CPU: each draw's translation costs 15 µs on the Poco X6 and 33-50 µs on a
  Helio G99.
- 8 GB Mali phones were limited by memory before the low-memory texture mode.

Every measured run behind these figures, with the method, is in
[docs/research/poco-runs-2026-12-07.md](docs/research/poco-runs-2026-12-07.md).

## Graphics presets

| Preset | Render size | What it cuts |
|---|---|---|
| Tinggi | 720p | nothing, shadows 2048² (flagships only) |
| Kualitas | 540p | shadows 512² |
| Seimbang | 540p | + water reflection, motion-blur reconstruction. +18 % fps when the GPU is the limit |
| Ringan | 480p | + motion blur, DOF, bokeh, bloom, god rays, stage fog; medium effect tier; 4x anisotropy |
| Super Ringan | 360p | as Ringan with the low effect tier. For Snapdragon 7xx-class and Helio G99/G100 phones |
| Kustom | your choice | the older resolution list |

Every preset also has:

- Menus rendered at the preset's size.
- Bayangan Aktif/Mati (shadows on/off).
- Kualitas tekstur: Otomatis, which is low on drivers that store BC textures decompressed (PanVK on Mali).

Beranda's **Setelan disarankan** applies the preset suggested for the phone's GPU in one tap, together with:

- a 30 fps limit;
- the game's own 30 fps mode off;
- Mode aman off;
- low latency on.

## For testers

1. Install the APK, choose the game's `.pkg` files (base game and update 01.02), and let the launcher prepare
   them.
2. Beranda → **Setelan disarankan** → Terapkan.
3. Close other apps (or restart the phone) before playing.
4. After a session: Pengaturan › Lanjutan › **Kirim Log**.

   The zip carries:

   - the game logs;
   - the phone and settings;
   - the last crash;
   - the shaders behind a GPU hang, if there was one.

Adreno phones use the bundled Turnip. Mali phones need a custom Vulkan 1.3 driver, imported in Pengaturan ›
Driver GPU.

## Save data

The save is in `/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000` (`BSR4_SUMERAGI.DAT`, with `param.bin` and
the icon in `CUSA011590000.sce_sys`), the same layout as the PC port. Uninstalling the app does not remove it.

Pengaturan › Data game › Save data has three actions:

- **Backup Save:** a zip in Download with a manifest (every file's size and SHA-256), ready to share.
- **Impor Save:** from a zip, a file or a folder. It accepts:
  - a Backup Save zip of this app (a full restore);
  - a **decrypted** PS4 save: Apollo Save Tool's "copy to USB" folder `PS4/APOLLO/…` or its zip, or a Save
    Wizard decrypted folder or zip;
  - the PC port's `user` folder at any level, or a zip of it;
  - `BSR4_SUMERAGI.DAT` alone.

  Encrypted PS4 saves (`PS4/SAVEDATA/…`) are refused: decrypt them on a PS4 first, for example with Apollo Save
  Tool.
- **Reset Save:** deletes the save.

Import and reset make an automatic backup first (`/sdcard/B4S/backup`, the newest 10 kept), and nothing changes
while the game runs. Each action writes a line to `/sdcard/B4S/logs/savedata.log`, which Kirim Log includes.
Details: [docs/research/savedata-backup-import.md](docs/research/savedata-backup-import.md).

## Documentation

- [CHANGELOG.md](CHANGELOG.md): what changed in each release.
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): architecture, building (Windows and Linux), preparing the game
  files, testing on a phone, environment flags, contribution rules.
- [PLAN.md](PLAN.md) is the port plan, and [docs/research/](docs/research/) has the design notes and
  measurements. The recent ones:
  - [savedata-backup-import.md](docs/research/savedata-backup-import.md)
  - [memory-adaptive.md](docs/research/memory-adaptive.md)
  - [cpu-per-draw-plan.md](docs/research/cpu-per-draw-plan.md)
  - [adpf.md](docs/research/adpf.md)
  - [graphics-presets.md](docs/research/graphics-presets.md)
  - [map-effects-cost.md](docs/research/map-effects-cost.md), [map-effects-patches.md](docs/research/map-effects-patches.md)
  - [menu-resolution.md](docs/research/menu-resolution.md)
  - [mali-texture-memory.md](docs/research/mali-texture-memory.md)
  - [adreno6xx-menu-hang.md](docs/research/adreno6xx-menu-hang.md)
  - [thread-budget.md](docs/research/thread-budget.md)
  - [input-path.md](docs/research/input-path.md)
  - [pkg-fast-read.md](docs/research/pkg-fast-read.md)
  - [present-gsr2-pacing.md](docs/research/present-gsr2-pacing.md)
- [NOTICE.md](NOTICE.md): credits and licenses. The runtime and renderer are GPL-2.0-or-later.

Quick start for a build:

```
git clone https://github.com/PotatoRecomp/B4S-Android.git && cd B4S-Android
bash tools/deps/fetch_deps.sh            # FEX + patches, Vulkan headers, Boost, SDL, libadrenotools, Turnip
bash tools/deps/fetch_deps.sh recomp     # librecomp.so from the release recomp-all6c (needs gh)
bash tools/fex/build_fexcore.sh          # Windows, Git Bash
powershell -File tools\app\build_apk.ps1 -Mode all -Version 0.1.4 -Code 62 -Online
```

**Module note:** the release asset `recomp-all6c` predates the variants for `--menu-res`, Super Ringan's 360p
and the map-effect switches (module all6c-sr, 71 variants). With it those few functions run under FEX: correct,
only slower, and only at load time or battle start.

Sengoku Basara is a trademark of Capcom. This project is not affiliated with Capcom or Sony Interactive
Entertainment.
