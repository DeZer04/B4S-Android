<p align="center">
  <img src="app/src/main/res/drawable-xxxhdpi/b4s_emblem.webp" alt="Basara 4 Sumeragi logo" width="160">
</p>

<h1 align="center">Basara 4 Sumeragi</h1>

<p align="center">
  <b>Sengoku Basara 4 Sumeragi (PS4) on Android phones: an unofficial fan port for arm64.</b>
</p>

<p align="center">
  <a href="https://github.com/PotatoRecomp/B4S-Android/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/PotatoRecomp/B4S-Android?label=release"></a>
  <a href="https://github.com/PotatoRecomp/B4S-Android/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/PotatoRecomp/B4S-Android/total?label=downloads"></a>
  <a href="LICENSE"><img alt="License: GPL-2.0-or-later" src="https://img.shields.io/badge/license-GPL--2.0--or--later-blue"></a>
  <img alt="Android 11+, arm64" src="https://img.shields.io/badge/Android-11%2B%20%C2%B7%20arm64-3DDC84?logo=android&logoColor=white">
</p>

<p align="center">
  <a href="https://saweria.co/deozz"><img alt="Dukung di Saweria" src="https://img.shields.io/badge/%E2%98%95%20Saweria-Dukung%20DeZer04-f2a31a?style=for-the-badge"></a>
  <a href="https://paypal.me/dezerox"><img alt="Support via PayPal" src="https://img.shields.io/badge/PayPal-Support%20DeZer04-0070ba?style=for-the-badge&logo=paypal&logoColor=white"></a>
</p>

<p align="center">
  <b>English</b> · <a href="README.id.md">Bahasa Indonesia</a>
</p>

> [!IMPORTANT]
> **This is an unofficial fan port.** It is not affiliated with or endorsed by Capcom or Sony Interactive
> Entertainment. "Sengoku BASARA" is a trademark of Capcom.
>
> **No game files are included.** You need your own copy of the game (PS4, Japan, CUSA01159) and its 01.02 update.
> Never upload or share game files in issues, pull requests or anywhere else in this project.

**Contents:** [Download](#download-and-install) · [What's new](#whats-new-in-120) · [Features](#features) ·
[Phones](#supported-phones-and-expected-performance) · [Presets](#graphics-presets) ·
[GPU drivers](#gpu-drivers) · [Quick start](#quick-start) · [FAQ](#troubleshooting-and-faq) · [Saves](#saves) ·
[How it works](#how-it-works) · [Building](#building-from-source) · [Documentation](#documentation) ·
[Credits](#credits-support-and-license)

## Download and install

The APKs are on the **[Releases page](https://github.com/PotatoRecomp/B4S-Android/releases/latest)**, each with its
SHA-256. The **download page, [dezer04.github.io/B4S-Android](https://dezer04.github.io/B4S-Android/)**, opened on the
phone you will play on, picks the right one of the four by itself (the edition from the phone's GPU, ARMv8.0 from its
CPU) and links it from the latest release.

| APK | What it is |
|---|---|
| `b4s-<version>-android-arm64.apk` | **Basara 4 Sumeragi**, the normal app. Pick this one unless one of the rows below fits your phone better. |
| `b4slite-<version>-android-arm64.apk` | **Basara 4 Sumeragi Lite**, a separate, lighter app for weak phones: its own data folder (`/sdcard/B4S-Lite`), the minimal HUD on, lighter suggested settings and only the light presets. It installs next to the normal app. |
| `b4s-<version>-android-armv8.0.apk` | **The ARMv8.0 edition** of the normal app (from 1.2.0), for CPUs without the newer instructions the normal APK uses: ARMv8.0 CPUs such as the Snapdragon 460/662/665/680/685 and Helio G35/G37, and Samsung's Exynos 9820/9825/990 (Galaxy S10, Note10, S20). The launcher tells you when your phone needs it. It installs over the normal app and the other way round. |
| `b4slite-<version>-android-armv8.0.apk` | **The ARMv8.0 edition of Lite** (from 1.2.0), for the same CPUs. It installs over Lite and the other way round. |

- **Requirements:** Android 11 or newer, an arm64 phone, and a GPU with a Vulkan 1.3 driver (the launcher can
  download one for most GPUs, see [GPU drivers](#gpu-drivers)).
- **Updates** install over the version you have, since 1.0, and keep your saves and settings. The app checks GitHub
  for a new release by itself (About › Check for Updates). Coming from a 0.1.x test build? Uninstall it first (1.0
  changed the signing key); the saves in `/sdcard/B4S` stay.
- **New name:** from 1.2.0 the app is called **Basara 4 Sumeragi** instead of B4S (Lite: Basara 4 Sumeragi Lite).
  The package, the data folders (`/sdcard/B4S`, `/sdcard/B4S-Lite`), the APK file names, the saves and the settings
  are unchanged.

## What's new in 1.2.0

1.2.0 (versionCode 131) is the release after 1.1.0; the 1.1.1-devN test builds led up to it, and 1.1.1-dev18 was its
release candidate. The full list is in [CHANGELOG.md](CHANGELOG.md) and on the launcher's "What's new" page.

- **New name and logo:** Basara 4 Sumeragi (Lite: Basara 4 Sumeragi Lite). The package, the folders and the saves
  are unchanged.
- **A new launcher**, in Bahasa Indonesia or English: art from your own game files on Home, a **Recommended for**
  card that sets the tested driver and preset for your GPU in one tap, Settings in Basic and Advanced levels, the GPU
  driver and Diagnostics pages, and a **7-step first-run guide**; it can be used with a gamepad.
- **USB/OTG gamepads** with numbered buttons now work, mapped like a PS pad by themselves, and **2 players** can play
  with touch + gamepad (split screen).
- **More responsive controls:** low latency mode on every GPU, stick and touch moves sent at once.
- **FPS limit Auto (max 30 / max 60)** and a custom FPS limit from 15 to 60; the presets **Potato**, **1080p** and
  **2K** (experimental); shadow quality, widescreen resolution and screen fill settings.
- **The Invincible cheat**; every cheat now works only in battle.
- **Faster:** the recompiled game code uses LDAPR (POCO X6: 2-5 % more battle FPS), and `libmain.so` is built with
  ThinLTO and PGO from testers' play.
- **Fixes:** code 139 after long play; background music that went silent after a track change; sound that stayed late
  after switching apps or opening ≡ MENU, or drifted late during long play; on-screen controls that froze after
  switching apps; code 23 with Turnip on the Adreno 8xx; "not responding" during GPU stalls (PowerVR, Mali-G52);
  1-2 fps in some battles on the Galaxy S26; shadows speckling at 512/1024.
- **Drivers:** the recommendations were rebuilt from about 560 tester sessions on 46 phones, per GPU and chip (see
  [GPU drivers](#gpu-drivers)).
- **ARMv8.0 APKs** for both editions, for older CPUs.

## Features

- **Launcher with a first-run guide.** A new install walks through 7 steps: Phone check, File access, Game files,
  Prepare, GPU driver, Settings, Ready. Steps already done move on by themselves.
- **Your own game files, read in place.** Pick the base game, update 01.02 and any DLC as `.pkg` files, or use an
  extracted `CUSA01159` folder. Nothing has to be copied or unpacked first (an Extract option exists).
- **Bahasa Indonesia or English** (the ID / EN button on Home). In English the presets have English names: Quality,
  Balanced, Light, Super Light, Ultra Light, Potato, High. Logs and `env.txt` keep the Indonesian names.
- **Graphics presets** from 270p to 2K, each with shadows on or off, shadow quality, widescreen (experimental) and
  screen fill. See [Graphics presets](#graphics-presets).
- **FPS limit:** 30 by default, **Auto (max 30)** and **Auto (max 60)**, or your own number from 15 to 60, with the
  screen's refresh rate set to match. Changeable while playing in ≡ MENU › Performance. The game speed stays normal.
- **Per-GPU recommendation.** The launcher knows the tested GPU driver, preset and shadows for your GPU family and
  applies them with one tap; the GPU driver page downloads the recommended driver.
- **Gamepads**, USB/OTG pads included, even cheap ones with numbered buttons (mapped automatically). Buttons can be
  remapped in Settings › Controls › Gamepad, a second pad gives a second player, and the launcher works with a pad too.
- **Touch controls** with adjustable opacity and size, a layout editor, vibration, and swipe-to-turn the camera.
- **In-game menu** (the ≡ MENU button, or L3+R3): performance, controls, the minimal HUD and the cheats, without
  leaving the game.
- **Saves:** backup, import (from this app, a decrypted PS4 save or the PC port) and reset, with automatic backups.
  See [Saves](#saves).
- **Logs:** Send Log packs the game logs, the phone and settings and the last crash into one zip to share.
- **Updates** from inside the app, checked against the release's SHA-256 and signature.
- **Frame generation** (experimental, not in Lite): 30 real fps shown as 60, using the `Lossless.dll` from your own
  copy of Lossless Scaling; it is never included or downloaded.

<!-- Screenshots, hidden until the files exist: the owner adds docs/img/home.png, settings.png, driver.png and
     wizard.png (launcher screenshots only, taken with Settings › Advanced › Pictures from the game turned off, so no
     game art is in them; tools/app/check_no_game_art.py needs an ALLOW entry for each), then takes this comment away
     and puts "[Screenshots](#screenshots) ·" back into the Contents line.

## Screenshots

| Home | Settings | GPU driver | First-run guide |
|:---:|:---:|:---:|:---:|
| <img src="docs/img/home.png" alt="Home" width="200"> | <img src="docs/img/settings.png" alt="Settings" width="200"> | <img src="docs/img/driver.png" alt="GPU driver page" width="200"> | <img src="docs/img/wizard.png" alt="First-run guide" width="200"> |
-->

## Supported phones and expected performance

Any arm64 phone with Android 11+ and a Vulkan 1.3 driver can try it. How well it plays depends mostly on the GPU and
the driver. Roughly, from the tables below: flagship and upper mid-range GPUs hold 30 fps in battle (some 60), the
Adreno 610/618 and the Mali-G57 MC2 reach about 20-25 fps on the lightest presets, and the Mali Bifrost GPUs (G52,
G76) and the PowerVR BXM-8-256 stay around or under 10 fps.

**Measured with the builds from 0.1.3-dev45 to 1.1.0 (up to 2026-12-09).** Battle frame rate from testers' logs and
our own runs, only sessions that reached a battle and did not crash. Battle = median fps over 45+ seconds of 600+
draws a frame; Low = the slowest 10 %. 30 fps limit unless noted.

| Phone (GPU) | Driver | Preset | Battle | Low |
|---|---|---|---|---|
| Galaxy S26 (Xclipse 960) | radv-xclipse v1.9.0 | High + shadows, 60 fps limit | 60 | 30 |
| Infinix GT 20 Pro (Mali-G610, Dimensity 8200) | PanVK faux123 | Light, 60 fps limit | 51 | 41 |
| Xiaomi 15 (Adreno 830, 8 Elite) | Mainline Turnip | Quality + shadows | 30 | 30 |
| POCO X7 Pro (Mali-G720, Dimensity 8400) | JimVulkan PanVK r10 | Balanced + shadows | 30 | 30 |
| POCO X6 (Adreno 710, 7s Gen 2) | bundled Turnip | Balanced + shadows | 30 | 22 |
| POCO F4 GT (Adreno 730, 8 Gen 1) | Mainline Turnip | Balanced + shadows | 28 | 23 |
| realme GT Master (Adreno 642L, 778G) | bundled Turnip | Balanced | 27 | 25 |
| POCO F4 (Adreno 650, 870) | TurnipZ v0.5.0 | Balanced | 27 | 24 |
| Infinix X6882 (Mali-G57, Helio G99) | PanVK faux123 | Super Light | 12-14 | 10 |
| Galaxy S10+ (Mali-G76, Exynos 9820) | PanVK faux123 | Ultra Light | 4.5 | 4 |

**Newer tester results (1.1.0 and the 1.1.1 test builds before the release candidate, up to 2026-12-10).** Battle median and the slowest 10 % (Low)
where the log has it, from [lowend-2026-12-10.md](docs/research/lowend-2026-12-10.md) and
[turnip-gen8-sparse-2026-12-10.md](docs/research/turnip-gen8-sparse-2026-12-10.md).

| Phone (GPU) | Driver | Preset | Battle | Low | Note |
|---|---|---|---|---|---|
| POCO F7 (Adreno 825, 8s Gen 4) | Turnip Gen8 V37, sparse buffers off | High + shadows, 60 fps limit | 42 | 34 | 35.7 min without a GPU stop (sparse off is the default from 1.2.0) |
| OPPO CPH2631 (Adreno 610, Snapdragon 680) | TurnipZ v0.5.0 | Super Light | 24.9 | 19 | with the selection memo, now part of Potato |
| realme RMX3999 (Mali-G57 MC2, Dimensity 6300) | PanVK faux123 | Ultra Light (Lite) | 21 | 16 | |
| Infinix X6853 (Mali-G57 MC2, Helio G99) | malisx2 0.7.0 | Super Light | 20.6 | | 8.9 fps with PanVK faux123, same settings |
| POCO X3 NFC (Adreno 618, 732G) | TurnipZ v0.5.0 | Super Light + widescreen | 20 | | the CPU's fast cores capped at 1209 MHz |
| Xiaomi, Helio G81 Ultra (Mali-G52 MC2) | PanVK faux123 | Ultra Light (Lite) | 8 | 2 | too weak for battles |
| Xiaomi, MT6855 (PowerVR BXM-8-256) | the phone's driver | Super Light + shadows | 11 | 5 | GPU stalls, "not responding" |

**Known problems (1.2.0):**

- Mali Bifrost (G52, G76) and PowerVR GPUs are too slow for battles, even on Potato.
- The Snapdragon 778G (Adreno 642L) can still lose the GPU in some scenes, mostly when hot: no driver is clean there
  yet, and the bundled Turnip (the recommendation) is the least bad.
- PowerVR GPUs have no alternative driver yet; the phone's own driver can stall.
- The Snapdragon 8 Gen 1 (Adreno 730) heats up fast and drops to about 1 GHz: when the fps falls, let the phone cool.
- The timed button read (`B4S_INPUT_JIT`) is off by default until it is proven on more phones; the line
  `B4S_INPUT_JIT=1` in `env.txt` turns it on.
- The first session after a driver change stutters for 1-2 minutes while the shaders are built again.
- The game's own 30 fps mode slows the game down whenever the phone drops below 30 fps: use the normal FPS limit.

## Graphics presets

The launcher shows the English names when it is in English; logs and `env.txt` (`B4S_PRESET=`) use the Indonesian
ones.

| Preset (Indonesian name) | Render size | What it cuts |
|---|---|---|
| 2K (experimental) (2K (eksperimen)) | 1440p | nothing, shadows 2048²; the menu's 3D background at 1080p. Very heavy. For the Snapdragon 8 Gen 3 / 8 Elite class, Dimensity 9300 and up, Exynos 2500 and up, with 12 GB RAM; on a Mali only with the PanVK G925 driver. Not in Lite |
| 1080p | 1080p | nothing, shadows 2048². For the Snapdragon 8 Gen 2 and up, Dimensity 9xxx, Exynos 2400 and up, with 8 GB RAM. Not in Lite |
| High (Tinggi) | 720p | nothing, shadows 2048² (flagships only) |
| Quality (Kualitas) | 540p | shadows 512² |
| Balanced (Seimbang) | 540p | + simpler motion blur, water reflection at a quarter of the screen |
| Light (Ringan) | 480p | + motion blur, DOF, bokeh, bloom, god rays, stage fog; medium effect tier; 4x anisotropy |
| Super Light (Super Ringan) | 360p | as Light with the low effect tier |
| Ultra Light (Ultra Ringan) | 270p | as Super Light at 270p, for phones below the Helio G99 |
| Potato (Kentang) | 270p | + effects beyond 30 m, the stage overlay layers and shadows off, less effect and stage detail, the pipeline-selection memo on (for the Mali-G52, G57 MC2, G76 and Adreno below the 630) |
| Custom (Kustom) | your choice | the older resolution list |

Lite shows Balanced, Light, Super Light, Ultra Light and Potato. Every preset also has:

- **Shadows** on or off, and **Shadow quality**: Automatic, Low (512²), Medium (1024²) or High (2048²).
- **Widescreen** (experimental): the picture fills 20:9 screens without stretching, with a Lighter resolution
  option; or **Screen fill** › Stretch to fill the screen.
- **Frame generation** (experimental, with your own `Lossless.dll`): not available on the Adreno 6xx, Mali Bifrost
  and Mali-G57, where it made things worse.
- On Mali with PanVK, BC textures are recompressed for the GPU (about 550-800 MB less GPU memory).

## GPU drivers

The launcher's recommendation table (`Recommendation.java`, table 4, 2026-12-11) picks the driver for your GPU, and
for your chip where a driver fails on some chips with the same GPU; the first driver in each row is the recommended
one. Settings › GPU driver downloads it, or imports a driver `.zip` you have. Status words are the launcher's:
*tested* on testers' phones, *worth trying*, *fallback*, *not advised*, *won't work*. The preset is the normal app's
suggestion; Lite suggests one step lighter and no shadows. The FPS limit suggestion is 30 everywhere.

**Adreno (Qualcomm)**

| GPU | Recommended driver | Other choices | Preset |
|---|---|---|---|
| Adreno 8xx (8 Elite, 8 Gen 5, 8s Gen 4) | Turnip Gen8 V37 (tested) | Mainline Turnip v32 (worth trying); the phone's own Qualcomm driver (worth trying); TurnipZ v0.5.0 on the 810/829/830/840 (worth trying); Turnip Gen8 V39 (not advised: lost the GPU on the 825 and 830) | Quality, shadows on |
| Adreno 740 and up (7xx) | bundled Turnip, "Automatic" (tested) | TurnipZ v0.5.0 (worth trying) | Quality, shadows on |
| Adreno 730-739 (8 Gen 1, 8s Gen 3) | Mainline Turnip v32 (tested on the 730, worth trying on the 735) | bundled Turnip (worth trying); TurnipZ v0.5.0 (worth trying) | Balanced, shadows on; warns that the chip heats up fast |
| Adreno 650 | TurnipZ v0.5.0 (tested) | bundled Turnip (fallback) | Light, shadows on |
| Adreno 642L (778G) | bundled Turnip, "Automatic" (worth trying: no driver is clean there, this one is the least bad) | TurnipZ v0.5.0 (not advised: lost the GPU twice within a minute) | Light, shadows on; warns about heat |
| Adreno 630-729, other models (710, 720, ...) | bundled Turnip (tested) | TurnipZ v0.5.0 where it lists the GPU (worth trying) | Light, shadows on |
| Adreno 620-629 | bundled Turnip (tested) | TurnipZ v0.5.0 (worth trying) | Potato |
| Adreno 610-619 (Snapdragon 680, 720G, 732G) | TurnipZ v0.5.0 (tested) | Mainline Turnip v32 on the 618 (tested); bundled Turnip (fallback) | Potato |
| Adreno below the 600 | | no Vulkan 1.3 driver: won't work | |

**Mali (Arm).** The phone's own Mali driver *won't work* on any Mali: it crashes at the first frame. Turnip is for
Adreno only.

| GPU | Recommended driver | Other choices | Preset |
|---|---|---|---|
| Mali-G925 (Dimensity 9500) | PanVK G925 v0.003 (tested) | JimVulkan mali-panvk r10 (not advised: lost the GPU within seconds) | Balanced, shadows on |
| Mali-G57, G68, G77, G78 | malisx2 0.7.0 (tested on the G57 and G68, worth trying on the G77 and G78) | PanVK faux123 v1.1.9 (fallback) | G57 MC1/MC2: Potato; 3 cores or fewer: Super Light; otherwise Light; shadows off |
| Mali-G610 | malisx2 0.7.0 (tested) | PanVK faux123 v1.1.9 (tested); JimVulkan r10 (not advised: it could not start) | Light, shadows off |
| Mali-G615, G720 | malisx2 0.7.0 (worth trying) | JimVulkan mali-panvk r10 (tested on the G720 and the G615 MC2, worth trying on the G615 MC6); G615: PanVK faux123 v1.1.9 (fallback) | G720 with 6+ cores: Balanced, shadows on; otherwise Light (Super Light with 2 cores), shadows off |
| Mali-G310, G510, G620, G710, G715 | malisx2 0.7.0 (worth trying) | JimVulkan r10 (worth trying) | Light (Super Light with 2 cores), shadows off |
| Mali-G610 / G710 of the Dimensity 8000, 8100 and 9000 | PanVK faux123 v1.1.9 (worth trying) | malisx2 (won't work: the chip's Mali kernel driver is too old for it); JimVulkan r10 (G610: not advised; G710: worth trying) | Light, shadows off |
| Other Mali-G6xx/G7xx (G725, ...) | JimVulkan r10 (worth trying) | | Light, shadows off (Balanced with shadows with 6+ cores) |
| Mali Bifrost (G31, G51, G52, G71, G72, G76) | PanVK faux123 v1.1.9 (tested) | JimVulkan r10 (not advised: Android closed the game for low memory); malisx2 (won't work: only Vulkan 1.1 there) | Potato; warns that the GPU is too weak for battles (3-8 fps) |
| Other Mali | PanVK faux123 v1.1.9 (worth trying) | | warns that no tester has run this GPU yet |

PanVK faux123 v1.1.9 is downloaded from faux123's own release; a `.zip` you already have can still be imported in
Settings › GPU driver.

**Xclipse (Samsung) and others**

| GPU | Recommended driver | Other choices | Preset |
|---|---|---|---|
| Xclipse 950, 960 | radv-xclipse v1.9.0 (tested; Galaxy S26: High at 60 fps) | Samsung's own driver (not advised: no BC textures, dark backgrounds) | none applied yet |
| Other Xclipse | radv-xclipse v1.9.0 (worth trying) | Samsung's own driver (not advised) | none applied yet; asks for a log |
| PowerVR | the phone's own driver (worth trying; there is no alternative yet) | | none; warns that the game is very heavy there (9 fps on a tester's phone) |
| Unknown GPU | bundled Turnip, "Automatic" (worth trying) | | none; asks for a log |

## Quick start

1. **Install** the APK that fits your phone (see [Download and install](#download-and-install)) and open it.
2. **Follow the first-run guide:** choose the language, then
   1. *Phone check*: the GPU, RAM, Android version and free space, and whether the phone needs the ARMv8.0 APK;
   2. *File access*: allow access to all files (saves, logs and drivers live in `/sdcard/B4S`);
   3. *Game files*: pick the base game and update 01.02 `.pkg` files from your own copy (DLC optional), or a
      complete extracted `CUSA01159` folder;
   4. *Prepare*: "Read in place" (recommended) or Extract; optionally check the `.pkg` for a damaged file;
   5. *GPU driver*: the driver recommended for your GPU, downloaded and selected right there;
   6. *Settings*: apply the recommended settings, or set them yourself;
   7. *Ready*: allow notifications (the "Game running" notification keeps the game alive while you switch apps).
3. **On Home**, the **Recommended for &lt;your GPU&gt;** card shows the tested driver and preset and anything you
   changed from them; **Apply** sets them again in one tap.
4. **Close other apps** before you play: battles stutter when memory runs short.
5. **Something wrong?** Tap **Having problems? Send Log** on Home (also in Settings › Advanced › Diagnostics and in
   About). The zip holds the game logs, the phone and its settings, the last crash report and, after a GPU hang, the
   shaders involved. Share it to any app, send it to the developer's Telegram
   ([t.me/deoexp](https://t.me/deoexp)), or attach it to a
   [GitHub issue](https://github.com/PotatoRecomp/B4S-Android/issues/new/choose). For a frame-rate report, turn on
   *Performance stats in the log* in Diagnostics first.

## Troubleshooting and FAQ

**"The renderer or the game stopped because of an error (code 23)"**: the GPU stopped responding (Vulkan device
lost) or the driver refused something. Use the driver recommended for your GPU (Settings › GPU driver) and let a hot
phone cool down. Turnip is for Adreno only: picked on a Mali or Xclipse it stops at once. Safe mode does not help
here. Fixed causes: Turnip on the Adreno 8xx (1.2.0), JimVulkan r10 on Mali when the notification panel is pulled
down (1.1.0).

**The game closes by itself after a long session (code 139)**: a crash in the game's code. 1.2.0 fixes the two
JobThread crash sites seen with 1.1.0. If it still happens, send the log.

**"The system force-stopped the game (signal 9)" or "Android closed the game because the phone's memory was
full"**: Android killed the game, usually for memory or because of a cleaner or battery-saver app. Close other apps
(Recents › Clear all) or restart the phone, use a lighter preset, and allow the "Game running" notification. On
phones with 8 GB of RAM Android can still close the game in the background.

**Black screen, then "The game file (.pkg) is damaged"**: part of a `.pkg` cannot be read, usually an unfinished
download or copy. Copy the base game `.pkg` again (compare its hash if you have one) and choose it again in
Settings › Game data. The first-run guide's Prepare step can check the whole `.pkg` before you play.

**Stutter in the first session after changing the driver (or after an update)**: the shaders are built again for
the new driver; the first 1-2 minutes stutter, then it is normal. Do not close the game during the first loading. If
the game crashes at start or the picture looks broken after an update, Settings › Game data › Reset & Clean deletes
the shader cache.

**"This phone's CPU needs the ARMv8.0 APK"**: install `b4s-<version>-android-armv8.0.apk` from the Releases page
(for Lite: `b4slite-<version>-android-armv8.0.apk`). It installs over the app you have; saves and settings stay.

## Saves

The save is in `/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000` (`BSR4_SUMERAGI.DAT`, with `param.bin` and the
icon in `CUSA011590000.sce_sys`), the same layout as the PC port; Lite keeps its own under `/sdcard/B4S-Lite`.
Uninstalling the app does not remove it.

Settings › Game data › Save data has three actions:

- **Back Up Save:** a zip in Download with a manifest (every file's size and SHA-256), ready to share.
- **Import Save:** from a zip, a file or a folder. It accepts:
  - a Back Up Save zip of this app (a full restore);
  - a **decrypted** PS4 save: Apollo Save Tool's "copy to USB" folder `PS4/APOLLO/…` or its zip, or a Save Wizard
    decrypted folder or zip;
  - the PC port's `user` folder at any level, or a zip of it;
  - `BSR4_SUMERAGI.DAT` alone.

  Encrypted PS4 saves (`PS4/SAVEDATA/…`) are refused: decrypt them on a PS4 first, for example with Apollo Save Tool.
- **Reset Save:** deletes the save.

The app backs the save up by itself at every game start (when it changed) and before an import or reset
(`/sdcard/B4S/backup`, the newest 10 of each kind kept); Import Save › Automatic backups puts one back. Nothing changes
while the game runs. Each action writes a line to `/sdcard/B4S/logs/savedata.log`, which Send Log includes. Details:
[savedata-backup-import.md](docs/research/savedata-backup-import.md).

## How it works

- **Game code:** the game's x86-64 code is recompiled ahead of time to arm64 (`librecomp.so`, `tools/recomp`). From
  1.2.0 its memory reads use the lighter ARMv8.2 LDAPR instruction (the ARMv8.0 APK keeps the older module).
  **FEXCore** (FEX-Emu) runs whatever the module leaves out, and everything in Safe mode.
- **System libraries:** the PS4 system libraries are re-implemented per function (`runtime/pcport`, from krixsan's
  Basara-4-Sumeragi-Native-PC).
- **Renderer:** a shadPS4-derived renderer (`runtime/gpu`) translates the game's GPU commands and shaders to Vulkan
  1.3: Turnip on Adreno, Mesa PanVK or malisx2 on Mali, radv-xclipse or Samsung's driver on Xclipse.
- **Build:** `libmain.so` (runtime and renderer) is built with **ThinLTO and PGO**, its code laid out from profiles
  that testers' phones collected while playing.
- **Launcher** (Java): reads the game straight from your `.pkg` files or an extracted folder, builds the boot files
  on the phone, recommends settings and drivers per GPU, and sends logs.

## Building from source

Full guide: [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) (prerequisites, Windows and Linux/WSL builds, ARMv8.0 and
PGO builds, testing on a phone, environment flags). On Windows, with the Android NDK r28c, CMake, Ninja, JDK 17+,
Gradle 9.1, Android SDK 35, Python 3 and `gh`:

```
git clone https://github.com/PotatoRecomp/B4S-Android.git
cd B4S-Android
bash tools/deps/fetch_deps.sh            # FEX + patches, deps, ext, the bundled Turnip, libdeflate
bash tools/deps/fetch_deps.sh recomp     # librecomp.so from the release recomp-all6c (gh auth login first)
bash tools/fex/build_fexcore.sh          # FEXCore for Android (Git Bash)
powershell -File tools\app\build_apk.ps1 -Mode all -Version <version> -Code <versionCode> -Edition both -Online
```

- `-Edition both` builds the normal and the Lite APK into `build\apk\`; `-Online` lets Gradle download what it needs
  the first time. Without `-Signing <file>` the APKs are signed with your debug key.
- On Linux or WSL, `tools/app/build_native_linux.sh` builds the native libraries (also `CPU=v80` for the ARMv8.0 APK,
  `LTO=thin` and `PGO=...`); see DEVELOPMENT.md §5 for packaging.
- The `recomp-all6c` release asset is older than the module in the release APKs: the functions it lacks run under
  FEXCore (correct, only slower).
- **Never commit game files** or anything made from them (DEVELOPMENT.md §6 and §11). Changes to files taken from
  other projects are marked `B4S:` with the date.

## Documentation

- **Start here:** [CHANGELOG.md](CHANGELOG.md) · [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) ·
  [NOTICE.md](NOTICE.md) · [docs/PLAN.md](docs/PLAN.md) (the original port plan) ·
  [release checklist](docs/release/CHECKLIST.md) · [in-app updater](docs/release/UPDATER.md)
- **Game code and CPU:** [static recompilation plan](docs/research/static-recomp-plan.md) ·
  [progress (Indonesian)](docs/research/static-recomp-progress.md) · [runtime bridge](docs/research/recomp-bridge.md) ·
  [LDAPR](docs/research/rcpc-2026-12-10.md) · [ARMv8.0 build (Indonesian)](docs/research/armv80-2026-12-10.md) ·
  [ThinLTO and PGO](docs/research/pgo-thinlto-2026-12-10.md) · [JobThread crash](docs/research/jobcrash-2026-12-10.md)
- **Renderer and GPU drivers:** [the renderer on Android](docs/research/phase3-renderer.md) ·
  [renderer vs shadPS4](docs/renderer-vs-shadps4.md) · [native renderer plan](docs/research/native-engine-2026-12-10.md) ·
  [render passes on a tiled GPU](docs/research/adreno-tbr-audit.md) ·
  [Turnip on the Adreno 8xx](docs/research/turnip-gen8-sparse-2026-12-10.md) ·
  [stock Vulkan drivers](docs/research/stock-vulkan-drivers.md) ·
  [BC textures on Mali](docs/research/mali-bc-transcode-2026-12-08.md) ·
  [BC textures on Xclipse](docs/research/xclipse-bc-2026-12-09.md) ·
  [shader compile hitches (Indonesian)](docs/research/compile-hitch-2026-12-10.md)
- **Performance and presets:** [performance plan](docs/research/performance-plan.md) ·
  [graphics presets](docs/research/graphics-presets.md) · [low-end phones and Potato](docs/research/lowend-2026-12-10.md) ·
  [1080p and 2K](docs/research/res-2k-2026-12-10.md) · [Auto FPS (Indonesian)](docs/research/fps-rata-2026-12-10.md) ·
  [input latency](docs/research/input-latency-2026-12-10.md) · [memory](docs/research/memory-adaptive.md) ·
  [ADPF and heat](docs/research/adpf.md) · [thermal limits](docs/research/thermal-hyperos.md) ·
  [phone runs](docs/research/poco-runs-2026-12-07.md)
- **Launcher and player features:** [launcher design](docs/research/launcher-ux-2026-12-10.md) ·
  [English launcher](docs/research/i18n-2026-12-10.md) · [USB/OTG gamepads](docs/research/gamepad-otg-2026-12-10.md) ·
  [save data](docs/research/savedata-backup-import.md) · [the game from .pkg files](docs/research/launcher-pkg.md) ·
  [boot files on the phone](docs/research/boot-on-device.md) ·
  [widescreen (Indonesian)](docs/research/widescreen-2026-12-08.md) ·
  [frame generation](docs/research/frame-generation.md)
- Everything else is in [docs/research/](docs/research/).

## Credits, support and license

Basara 4 Sumeragi (formerly B4S-Android) is made by **DeZer04**. It is built on:

- **Basara-4-Sumeragi-Native-PC** by krixsan (the runtime, the renderer and the game patches), and the PC ports it
  descends from: SpartanPort (Felipe Prado), bloodborne_pc for Windows (Supermedo) and bloodborne_pc (deadinside28);
- the **shadPS4** video core, with rendering fixes by cuesta4; code from **Razz**'s Basara 4 PC;
- **FEX-Emu** (FEXCore), **SDL3**, **libadrenotools**, Mesa **Turnip** and **PanVK** and the driver builds the
  launcher offers, **Bloodframe** / lsfg-vk for frame generation, and more.

Every project, author and license is listed in [NOTICE.md](NOTICE.md). Thanks to every tester who sent logs.

**Support:** if you enjoy the project, support its development on **[Saweria](https://saweria.co/deozz)** or
**[PayPal](https://paypal.me/dezerox)**.

**License:** [GPL-2.0-or-later](LICENSE) for the project as a whole; files with their own license header or license
file (third-party code, fonts, icons) keep theirs ([NOTICE.md](NOTICE.md)).

Sengoku BASARA is a trademark of Capcom. This project is not affiliated with or endorsed by Capcom or Sony
Interactive Entertainment.
