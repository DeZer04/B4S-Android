# B4S-Android

Sengoku Basara 4 Sumeragi (PS4, Japan, CUSA01159, update 01.02) on Android arm64.

[![Dukung di Saweria](https://img.shields.io/badge/%E2%98%95%20Saweria-Dukung%20DeZer04-f2a31a?style=for-the-badge)](https://saweria.co/deozz)

**☕ Suka project ini? Dukung pengembangannya di [Saweria](https://saweria.co/deozz).**

**Download:** the latest APKs are on the [Releases](../../releases/latest) page, each with its SHA-256:
`b4s-<version>-android-arm64.apk`, and `b4slite-<version>-android-arm64.apk` for **B4S Lite** (a lighter, separate app
with its own data folder `/sdcard/B4S-Lite`, the minimal HUD on and lighter suggested settings; it installs next to
the normal one). Android 11 or later, arm64. Since 1.0 the releases are signed with a new key: uninstall a 0.1.x test build
first (your saves in `/sdcard/B4S` stay). The app checks for updates itself.

- **Game code:** the game's x86-64 code is recompiled ahead of time to arm64 (`librecomp.so`, `tools/recomp`).
  FEXCore runs whatever the module leaves out.
- **System libraries:** the PS4 system libraries are reimplemented per function (`runtime/pcport`, from krixsan's
  Basara-4-Sumeragi-Native-PC).
- **Renderer:** a shadPS4-derived renderer (`runtime/gpu`) translates the GPU commands to Vulkan: Turnip on Adreno,
  Mesa PanVK on Mali, RADV (radv-xclipse) or Samsung's driver on Xclipse.
- **Launcher:** reads the game straight from your `.pkg` files or from an unpacked folder anywhere on the phone,
  suggests settings per GPU, downloads GPU drivers, and sends logs.

**No game files are included.** You need your own dump of the game and its 01.02 update, either as fake-signed
`.pkg` files or as an unpacked `CUSA01159` folder (for example a `.zip` you extracted). Never commit or upload game
files.

## Status (2026-12-09, release 1.1.0)

Battle frame rate from testers' logs and our own runs: only builds from 0.1.3-dev45 on, only sessions that reached a
battle and did not crash. Battle = median fps over 45+ seconds of 600+ draws a frame; Low = the slowest 10 %.
30 fps limit unless noted.

| Phone (GPU) | Driver | Preset | Battle | Low |
|---|---|---|---|---|
| Galaxy S26 (Xclipse 960) | radv-xclipse v1.9.0 | Tinggi + shadows, 60 fps limit | 60 | 30 |
| Infinix GT 20 Pro (Mali-G610, Dimensity 8200) | PanVK faux123 | Ringan, 60 fps limit | 51 | 41 |
| Xiaomi 15 (Adreno 830, 8 Elite) | Mainline Turnip | Kualitas + shadows | 30 | 30 |
| POCO X7 Pro (Mali-G720, Dimensity 8400) | JimVulkan PanVK r10 | Seimbang + shadows | 30 | 30 |
| POCO X6 (Adreno 710, 7s Gen 2) | bundled Turnip | Seimbang + shadows | 30 | 22 |
| POCO F4 GT (Adreno 730, 8 Gen 1) | Mainline Turnip | Seimbang + shadows | 28 | 23 |
| realme GT Master (Adreno 642L, 778G) | bundled Turnip | Seimbang | 27 | 25 |
| POCO F4 (Adreno 650, 870) | TurnipZ v0.5.0 | Seimbang | 27 | 24 |
| Infinix X6882 (Mali-G57, Helio G99) | PanVK faux123 | Super Ringan | 12-14 | 10 |
| Galaxy S10+ (Mali-G76, Exynos 9820) | PanVK faux123 | Ultra Ringan | 4.5 | 4 |

Known problems (1.1.0):

- Audio delay reported on a few phones (Snapdragon 8 Gen 5, Galaxy S26); being looked into.
- Xclipse with Samsung's own driver: BC textures are converted since 1.1.0, not yet confirmed on a phone.
- Adreno 642L and Adreno 8xx on Turnip Gen8 V39 can still lose the GPU when the phone is very hot; on the POCO F7
  (Adreno 825) use Turnip Gen8 V37.
- Mali Bifrost (G52, G76) and the G57 are too slow for battles (under 15 fps).
- The game's own 30 fps mode slows the game down whenever the phone drops below 30 fps: use the normal 30 fps limit.

## Graphics presets

| Preset | Render size | What it cuts |
|---|---|---|
| 2K (eksperimen) | 1440p | nothing, shadows 2048²; menu 3D background at 1080p; very heavy, presented at the game's size (Snapdragon 8 Gen 3 / 8 Elite class with 12 GB RAM; on a Mali only with the PanVK G925 driver; not in B4S Lite) |
| 1080p | 1080p | nothing, shadows 2048² (flagship GPUs from the Adreno 740, 8 GB RAM; not in B4S Lite) |
| Tinggi | 720p | nothing, shadows 2048² (flagships only) |
| Kualitas | 540p | shadows 512² |
| Seimbang | 540p | + simpler motion blur, water reflection at a quarter of the screen |
| Ringan | 480p | + motion blur, DOF, bokeh, bloom, god rays, stage fog; medium effect tier; 4x anisotropy |
| Super Ringan | 360p | as Ringan with the low effect tier, for Snapdragon 7xx-class and Helio G99/G100 phones |
| Ultra Ringan | 270p | for phones below the Helio G99 (Mali-G52, G76) |
| Kentang | 270p | + effects beyond 30 m, the stage overlay planes and shadows off, lower effect and stage detail; fewer render pass begins, the pipeline-selection memo (suggested for Mali-G52, G57 MC2, G76 and Adreno below 630) |
| Kustom | your choice | the older resolution list |

Every preset also has:

- Bayangan Aktif/Mati (shadows on/off), a 30 or 60 fps limit, and menus rendered at the preset's size.
- **Layar lebar** (widescreen, experimental): the picture fills 20:9 screens without stretching.
- **Frame generation** (experimental, with your own Lossless.dll): 30 real fps shown as 60. Not available on the
  Adreno 6xx, Mali Bifrost and Mali-G57, where it made things worse.
- Mali on PanVK: BC textures are recompressed for Mali (about 550-800 MB less GPU memory).

Beranda's **Setelan disarankan** applies the preset suggested for the phone's GPU in one tap, with a 30 fps limit,
the game's own 30 fps mode off and low latency on.

## For testers

1. Install the APK and allow **All files access**.
2. Pengaturan › Data game: choose the game's `.pkg` files (base game and update 01.02), or **Pilih Folder Game** for
   an unpacked `CUSA01159` folder, and let the launcher prepare them.
3. Pengaturan › Driver GPU (Unduh driver lists the right ones for your GPU):
   - **Adreno:** the bundled Turnip; TurnipZ v0.5.0 on the 6xx/7xx; Turnip Gen8 V37 on the 8xx.
   - **Mali:** a PanVK driver is required (JimVulkan r10 on the G6xx/G7xx, PanVK G925 v0.003 on the G925, faux123
     v1.1.9 on the G57/G52). The phone's own Mali driver crashes at the first frame.
   - **Xclipse:** radv-xclipse v1.9.0. Turnip is for Adreno only.
4. Beranda → **Setelan disarankan** → Terapkan. Close other apps before playing.
5. After a session: Pengaturan › Lanjutan › **Kirim Log** (share the zip to any app, or to the developer's
   Telegram). For frame-rate reports, turn on Pengaturan › Lanjutan › Statistik performa di log first.

   The zip carries the game logs, the phone and settings, the last crash, and the shaders behind a GPU hang, if
   there was one.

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
- [docs/PLAN.md](docs/PLAN.md) is the port plan, and [docs/research/](docs/research/) has the design notes and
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

## Support

B4S-Android is made by **DeZer04**. Support it on [Saweria](https://saweria.co/deozz). Thanks to every tester who
sent logs, and to the projects in [NOTICE.md](NOTICE.md).

Sengoku Basara is a trademark of Capcom. This project is not affiliated with Capcom or Sony Interactive
Entertainment.
