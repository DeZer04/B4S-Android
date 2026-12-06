# B4S-Android

Sengoku Basara 4 Sumeragi (PS4, Japan, CUSA01159, update 01.02) on Android arm64.

- The game's x86-64 code is recompiled ahead of time to arm64 (`librecomp.so`, `tools/recomp`); FEXCore runs
  whatever the module leaves out.
- The PS4 system libraries are reimplemented per function (`runtime/pcport`, from krixsan's
  Basara-4-Sumeragi-Native-PC).
- The GPU commands are translated to Vulkan by a shadPS4-derived renderer (`runtime/gpu`) running on Turnip.
- A native Vulkan front end for the game's draws (nDraw) is in progress.

Status (2026-12-06, Poco X6 / Adreno 710): menus at ~30 fps, the Osaka free battle at ~26-27 fps. Development
builds are on the [releases page](https://github.com/DeZer04/B4S-Android/releases) (prereleases `dev-*`).

**No game files are included.** You need your own dump of the game and its 01.02 update (fake-signed `.pkg`
files or an unpacked folder); the launcher prepares everything else on the phone. Never commit or upload game
files.

## Documentation

- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): architecture, building (Windows and Linux), preparing the game
  files, testing on a phone, environment flags, contribution rules.
- [PLAN.md](PLAN.md): the port plan. [docs/research/](docs/research/): design notes and measurements.
- [NOTICE.md](NOTICE.md): credits and licenses. The runtime and renderer are GPL-2.0-or-later.

Quick start for a build:

```
git clone https://github.com/DeZer04/B4S-Android.git && cd B4S-Android
bash tools/deps/fetch_deps.sh            # FEX + patches, Vulkan headers, Boost, SDL, libadrenotools, Turnip
bash tools/deps/fetch_deps.sh recomp     # librecomp.so from the release recomp-all6c (needs gh)
bash tools/fex/build_fexcore.sh          # Windows, Git Bash
powershell -File tools\app\build_apk.ps1 -Mode all -Version 0.1.3-dev19 -Code 19 -Online
```

Sengoku Basara is a trademark of Capcom. This project is not affiliated with Capcom or Sony Interactive
Entertainment.
