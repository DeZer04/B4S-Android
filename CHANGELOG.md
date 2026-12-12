# Changelog

**Basara 4 Sumeragi (formerly B4S-Android)**: an unofficial fan port of Sengoku Basara 4 Sumeragi (PS4, Japan,
CUSA01159, update 01.02) to Android arm64.

The launcher's own "What's new" page has every build in full, test builds included, in Bahasa Indonesia
([app/src/main/assets/teks/yang-baru.txt](app/src/main/assets/teks/yang-baru.txt)) and English
([app/src/main/assets/teks-en/yang-baru.txt](app/src/main/assets/teks-en/yang-baru.txt)). This file lists the
releases. Version names follow x.y.z since 1.1.0 (a hotfix is x.y.z.w, a test build -devN).

Figures come from the Poco X6 (Snapdragon 7s Gen 2, Adreno 710, bundled Turnip) and from testers' logs. Unless
noted they are for the Osaka free battle. The runs behind them are in
[docs/research/poco-runs-2026-12-07.md](docs/research/poco-runs-2026-12-07.md), the notes in
[docs/research/](docs/research/) and the commit messages.

## 1.2.1 (versionCode 132), not released yet

A crash fix for file reads, a floating left stick and moment marks for testers.

### Fixed

- **Code 139 while the game loads files** (thread sSound::LoadThread; an OPPO CPH2603 with Lite 1.2.0 and a vivo
  I2401 with a full dump): a read that asks for more bytes than the file has left no longer touches the memory past
  the game's buffer; .pkg and dedup reads fill only what the file has, as on the PS4, and a buffer that ends even
  earlier gets a short read or EFAULT (logged with the thread and mapping) instead of a crash. dedup_read and
  pkg_read read the descriptor's file once.
- **A failed start** ends with `_exit` after flushing the logs, so other threads no longer hit destroyed mutexes
  (FORTIFY lines on an Infinix X6885).

### Added

- **Floating left stick** (Settings › Controls and ≡ MENU › Controls; off by default).
- **Moment marks for testers** (Settings › Diagnostics; off by default): five buttons in ≡ MENU › General write
  numbered, timed marks into game.log ([next-features-2026-12-11.md](docs/research/next-features-2026-12-11.md)).

## 1.2.0 (versionCode 131), 2026-12-11

The release candidate is 1.1.1-dev18 (versionCode 130). A new launcher (also in English), USB/OTG gamepads, more
responsive controls, an Auto FPS limit and a lighter CPU load; the background music no longer disappears.

### Changed

- **The app is now called Basara 4 Sumeragi** (the Lite edition: Basara 4 Sumeragi Lite). The package, the folders
  (`/sdcard/B4S`, Lite: `/sdcard/B4S-Lite`), the saves and the settings stay the same, and it installs over 1.1.0.
- **ARMv8.0 APKs** (`b4s-<version>-android-armv8.0.apk`, and `b4slite-<version>-android-armv8.0.apk` for Lite), for
  CPUs without the ARMv8.1/8.2 instructions the normal APK needs: ARMv8.0 CPUs such as the Snapdragon
  460/662/665/680/685 and Helio G35/G37, and Samsung's Exynos 9820/9825/990 (Galaxy S10, Note10, S20), which lack
  LDAPR (see Faster). The launcher tells such phones to install it. Same package and key as the normal APK of the same
  edition, so either installs over the other
  ([armv80-2026-12-10.md](docs/research/armv80-2026-12-10.md)).
- **Download drivers (Adreno) lists only drivers tested in the testers' logs**, the recommendation table's downloads
  (Mainline Turnip v32 among them for the Adreno 618, 730 and 8xx), no longer every release of
  whitebelyash/AdrenoToolsDrivers from GitHub's API (no more loading, reload or rate-limit errors). Other versions can
  still be downloaded from that repo's GitHub page and added with Import driver (.zip).
- **Driver recommendations rebuilt from every tester log** (about 560 sessions on 46 phones; table 3): malisx2 0.7.0
  first on the Mali-G57 to G720 (tested on the G57, G68 and G610; to try on the others, with JimVulkan r10 or faux123
  still listed as tested where the logs show it), Mainline Turnip v32 first on the Adreno 730 (its "sync" zip, which the
  launcher now recognises as v32 too), the bundled Turnip on the Adreno 642L with TurnipZ not advised (it lost the device
  there 2 of 2 times), JimVulkan r10 not advised on the Mali-G52/G76 (killed by Android for low memory) and the G610,
  Turnip Gen8 V39 last on the Adreno 8xx.
- **PanVK faux123 v1.1.9 is a download** (faux123's own release, the same file in his four driver repos) wherever the
  table lists it, no longer import-only; installs imported before keep matching. **The table reads the SoC** (table 4):
  on the Dimensity 8000/8100 (MT6895) and 9000/9000+ (MT6983) malisx2 cannot start (`vkCreateDevice` returns
  ErrorOutOfDeviceMemory on a Xiaomi 12T; bmdhacks/malisx2 #111, #106, #92: their Mali kernel driver is too old), so
  faux123 is first there, malisx2 is marked as not working and JimVulkan r10 stays not advised on the G610. The
  Dimensity 8200/8300 (MT6896/MT6897) are not affected. The download page knows these phones by model code only.

### Fixed

- **Code 139 after long play:** the two crash sites in the game's JobThread seen with 1.1.0 (a realme RMX3867 and a
  Xiaomi 2511FPC34G) now read as "no object", which the game handles (`B4S_JOB_GUARD=0` turns this off;
  [jobcrash-2026-12-10.md](docs/research/jobcrash-2026-12-10.md)).
- **Cheap USB/OTG gamepads** with numbered buttons now work, mapped like a PS pad by themselves (1 △, 2 ○, 3 ×, 4 □,
  5 L1, 6 R1, 7 L2, 8 R2, 9 TouchPad, 10 Options, 11 L3, 12 R3; changeable in Settings › Controls › Gamepad). The
  touch controls hide when a pad button is pressed, a notice shows when a pad connects or disconnects, and Player 1
  follows the pad that was pressed (`B4S_PAD_AUTOMAP=0` turns the mapping off;
  [gamepad-otg-2026-12-10.md](docs/research/gamepad-otg-2026-12-10.md)).
- **More responsive controls:** Low latency mode is on for every GPU (on a Mali older than the G720 MC6 without its
  swapchain part), and stick and touch moves reach the game at once
  ([input-latency-2026-12-10.md](docs/research/input-latency-2026-12-10.md)).
- **Controls respond sooner where the phone has time to spare at its FPS limit:** `B4S_INPUT_JIT` (a part of Low latency mode;
  off by default for now, `B4S_INPUT_JIT=1` turns it on, see below). The game's pad read waits until its frame can just make the cap's slot, so the ~2 frames
  that used to queue behind it (45-90 ms measured at a held 30 cap in the 1.1.1-dev13..dev16 tester logs) are gone:
  read -> shown 164 -> 82 ms at a 30 cap in the host model, 229 -> 149 ms at the heat governor's 20, the same fps; no
  change where the phone is below its cap. A guard rests it for 30 s when frames come late after its waits and turns
  it off for the session the third time; the GPU watch runs only while the cap binds. Gamepad sticks, triggers and the
  D-pad (hat) are no longer batched to the next display frame (up to 16.7 ms at 60 Hz). Frame generation's text says
  it adds about a frame of input lag. `B4S_INPUT_JIT=0`, `B4S_PAD_UNBUFFERED=0` give the old behaviour
  ([input-latency-2026-12-11.md](docs/research/input-latency-2026-12-11.md)). In 1.1.1-dev17 it never waited on a
  phone (POCO F4 at its 30 cap: "waited 0.0 ms a read" in 212 of 212 windows, read -> shown 144 ms as in dev14): its
  GPU watch was handed each frame at its present, after the cap released it, so the lead it measured held the very
  queue it was to drain (96-114 ms against a slot ~80 ms away). The watch now gets the frame at PrepareFrame, and the
  lead leaves out the game's wait for the GPU queue and the flip hold; model of that log: 139 -> 91 ms, the same fps
  ([input-latency-2026-12-11b.md](docs/research/input-latency-2026-12-11b.md)).
- **FPS no longer bounces 30 ↔ 20 on a warm phone** ("stuck at 20" on the POCO X3 NFC and others): the heat governor
  steps down only when the CPU is held back in 2 of 3 ten-second windows, and waits twice as long before stepping
  up again after a quick step back down.
- **FPS limit Automatic no longer stays at 20 where the screen keeps 60 Hz** (a POCO X3 NFC with MIUI, panel modes
  30/50/60/90/120, 1.1.1-dev14): the ladder 30 > 24 > 20 at 120 Hz tried 24 from 20, the display stayed at 60 Hz, the try
  failed (its back-off doubled) and, a step up being one rung, 30 was never tried again: 20 for the last ~14 minutes with
  the big cores free. The display's own refresh is now checked 5 s after each request; a mode the system does not grant
  is left out for the session (24 there), so the steps are 30 → 20 and back to 30 at a loading screen after a clean
  battle. Log: `fps auto: ... the system did not grant it ... ladder in use 30 > 20 fps`
  ([fps-rata-2026-12-10.md](docs/research/fps-rata-2026-12-10.md) §14).
- **"Lower FPS when the phone is hot" turned off is off on an Adreno 6xx:** the runtime has the heat governor on by
  default there (since 1.0), but the launcher only ever passed `B4S_THERMAL_GOV=1`, so the switch showed off while
  the cap still stepped 30 -> 24 -> 20 (a POCO F4, Adreno 650, 1.1.1-dev14), and turning it off did nothing. The switch
  now shows the runtime's default until the player touches it (on for an Adreno 600-699, off elsewhere), the launcher
  always passes `1` or `0` (env.txt still wins), and device.txt and game.log's device line say which and who decided.
- **Adreno 8xx with Turnip** (8 Elite, 8 Gen 5, 8s Gen 4): the GPU no longer stops (code 23) a few minutes in, for
  example on the POCO F7. Sparse buffers are off by default for Turnip on an Adreno 8xx; the POCO F7 then ran 35
  minutes without a stop (`B4S_NO_SPARSE=0` brings the old behaviour back;
  [turnip-gen8-sparse-2026-12-10.md](docs/research/turnip-gen8-sparse-2026-12-10.md)).
- **Background music (BGM) no longer disappears** after the track changes (a battle ends, back to the menu): a reused
  sound channel now starts from zero. Tried on the phone that had the problem (Infinix GT 20 Pro, Mali-G610, 1.1.1-dev14
  with `B4S_NGS2_LOG=1`): a 73-minute session, the reset fired 136 times, no music lost (`B4S_NGS2_SETUP_RESET=off`
  brings the old behaviour back;
  [bgm-restart-2026-12-09.md](docs/research/bgm-restart-2026-12-09.md)).
- **Display resolution "Same as game":** the picture is always centred, with black bars of equal width.
- **Widescreen:** the menus (title, main menu, character select, preparation, settings, results, gallery) are
  centred instead of stuck to the left; the battle HUD stays in the corners.
- **Widescreen, 2-player split screen:** enemy HP bars and name plates sit over their owners, no longer at half their
  x in each half (the HUD projection fitted to each viewport, `make_patches.py --hud-proj-viewport`, in the wide layer;
  modules v8.2 `16c8326d` and ARMv8.0 `29c84551` run it natively;
  [splitscreen-gauges-2026-12-11.md](docs/research/splitscreen-gauges-2026-12-11.md)).
- **Shadows at 512² and 1024²** (Shadow quality Low and Medium, and Automatic on the 540p and lower presets): the
  casters' depth and slope bias are scaled by 2048/size (x4 at 512², x2 at 1024²) in the app's shadow layer, now by
  default. The game's bias values are tuned for 2048-texel maps; on smaller maps lit surfaces shadowed themselves
  (acne: dark patches crawling on the ground and in the water reflection, and the black ground of a flooded story
  stage). No GPU cost, and the module already runs the patched function natively. `B4S_SHADOW_BIAS=off` brings the
  game's bias back. The renderer also stops asking for linear filtering on depth-comparison samplers where the driver
  does not offer it (NEAREST there; `B4S_SHADOW_PCF=0` keeps the game's filter)
  ([shadow-smooth-2026-12-11.md](docs/research/shadow-smooth-2026-12-11.md)).
- **No more "not responding" when the GPU stalls and the screen is touched** (a PowerVR BXM-8-256 and a Mali-G52 MC2,
  1.1.1-dev14: "GPU macet" 7-15 s, then `Input dispatching timed out ... MotionEvent(action=MOVE)`): a touch redrew the
  on-screen controls, and the UI thread waited in `syncAndDrawFrame` for HWUI's RenderThread, stuck behind the GPU.
  `FrameGate` holds the controls' redraw while the RenderThread has not finished their last frame (frame commit
  callback) or, while this window's FrameMetrics match the controls' frames, while the last one is not on screen 250 ms
  after its draw (at most 2 s), and does it once when they are; ≡ MENU, L3+R3 and Back open their window then, and the
  controls are not hidden or shown meanwhile. Input still reaches the game at once; normal play is unchanged (a frame is
  through in a few ms). game.log: `B4S UI: frame gate: ...` lines (on or off, whether the metrics match) and
  `B4S UI: overlay redraw held for N ms (... RenderThread ... | ... not on screen ...)` for a hold of 200 ms or more;
  `B4S_FRAME_GATE=0` turns it off.
- **On-screen controls frozen after switching apps (1.1.1-dev17, POCO X3 NFC, Android 12):** the first `FrameGate`
  trusted FrameMetrics once any had come; after an app switch the window had a new surface and Android 12 sent no more
  metrics for it, so every redraw after a pause waited for the 30 s give-up (`held for 30028 ms ... given up after
  30 s`, the menu with it) while the game ran at 29 fps. The on-screen rule now holds only while the metrics are seen to
  match the controls' own frames (counted again whenever the window is hidden or shown) and at most 2 s; the
  RenderThread rule, the one behind the PowerVR / Mali-G52 fix, is unchanged (host test:
  `python -I tools/app/check_frame_gate.py`). The read timing (`B4S_INPUT_JIT`, fixed in libmain above) is off by default until it is proven on phones: the launcher passes `B4S_INPUT_JIT=0` (env.txt wins; game.log's device line says which). On phones it
  never waited (0.0 ms a read all through the X3's session), and the tester saw the frozen controls only in the session
  with it on.
- The "damaged .pkg" message after the game closes points at Settings › Game data.
- **Galaxy S26 (radv-xclipse) at 1-2 fps** in the battle against Yukimura and Naotora (four episodes of ~780-ms frames
  in a 1.1.1-dev14 log), and likely the black 1-2 fps cutscenes that 1.1.0's level clamp did not fix: the image at a
  depth target's stencil address is linked to that target, and every texture binding of it sampled the depth-stencil
  image, also a 10-level (or 3-level) texture of the game, possibly in another format. Such a binding now keeps its own
  texture; only views that can be a stencil read (levels, layers and format fit) are redirected (`B4S_STENCIL_CHECK`,
  default `strict`; `levels`, or `off` for the old behaviour). The same views were seen on Adreno 710/730/825 and
  Mali-G720 without a slowdown. Not yet run on an Xclipse phone
  ([xclipse-depth-mips-2026-12-11.md](docs/research/xclipse-depth-mips-2026-12-11.md)).
- **The sound no longer stays ~0.5 s late after an app switch** (or after ≡ MENU), for the rest of the session:
  `sceAudioOutOutput` is paced by the clock, so while the device was paused the game's sound threads filled the port's
  ring up to its 500 ms cap, and production and playback then ran at the same rate. The resume now drops what was
  queued during the pause, keeping the normal ~95 ms, and logs `Runtime: audio queued at the pause / at the return /
  kept` per port group (`B4S_AUDIO_RESUME_FLUSH=0` keeps the backlog;
  [audio-resume-delay-2026-12-11.md](docs/research/audio-resume-delay-2026-12-11.md)).
- **The sound no longer drifts late during play without any pause** (a tester's video: hits heard ~0.65 s after the
  flash): every pull the device made short (a late start, an underflow, a stall, a slow device clock) stayed as delay up
  to the same 500 ms cap, and a fast device clock ran the ring dry now and then. A latency guard now watches each port's
  lowest queue level over 1.5 s: small drift and slips are paced away (the game's sound periods come up to 3 % slower or
  faster, nothing dropped, pitch unchanged), and only a jump of more than 250 ms is dropped at once with a 5 ms crossfade.
  Every port logs its queue's range and pace once a minute (`Runtime: audio queue port N`; `Runtime: audio latency
  guard: ...` names each drop and what came before it; `B4S_AUDIO_LATENCY_GUARD=0` turns it off, `=pace` or `=drop`
  keeps one half, `B4S_AUDIO_LATENCY_GUARD_MS` sets the drop's threshold;
  [audio-resume-delay-2026-12-11.md](docs/research/audio-resume-delay-2026-12-11.md) section 5).

### Added

- **Mixed game source** ([mixed-source-2026-12-11.md](docs/research/mixed-source-2026-12-11.md)): an extracted
  base game folder (any version) plus the update 01.02 .pkg, or the base game .pkg plus an extracted 01.02 update
  folder (Settings › Game data: Add Update .pkg / Choose Update Folder; both folders also work). The folder becomes a
  layer of the pkgfs index (index version 2; a packages-only index stays version 1 byte for byte), read in place with
  the update's files winning and merged listings; the player's folders are never written. Same checks as before
  (CUSA01159, update exactly 01.02, fPKG check on the .pkg side); mixed sources are always read in place.
- **A new launcher** ([launcher-ux-2026-12-10.md](docs/research/launcher-ux-2026-12-10.md)):
  - Home shows art from the player's own game files, taken when the game is prepared, never in the APK, deleted with
    the game source (Settings › Advanced › Pictures from the game turns it off).
  - A **Recommended for** card on Home: the driver and preset tested for this phone's GPU, applied with one tap.
  - Settings in two levels, Basic and Advanced, plus a Diagnostics page; the GPU driver page shows the driver in use,
    the one recommended for this GPU and the other choices with their notes.
  - A **first-run guide** for a new install: the language, then 7 steps (Phone check, File access, Game files,
    Prepare, GPU driver, Settings, Ready). An update over a working older version skips it.
  - The launcher works with a gamepad (D-pad or stick to move, A select, B back, Y apply the recommendation, L1/R1
    tabs, Start plays); in landscape, choices open as a panel on the right.
- **Launcher language:** Automatic, Bahasa Indonesia or English (the ID / EN button on Home). In English the presets
  have English names (Quality, Balanced, Light, Super Light, Ultra Light, Potato, High); logs and `env.txt` keep the
  Indonesian ones ([i18n-2026-12-10.md](docs/research/i18n-2026-12-10.md)).
- **FPS limit Auto (max 30) and Auto (max 60)**, in the launcher and in ≡ MENU › Performance: when a battle cannot
  hold the limit, the FPS steps down to a rate that stays even on the phone's screen (120 Hz: 30 → 24 → 20, or
  60 → 40 → 30 → 24 → 20; 90 Hz: 60 → 45 → 30; 60 Hz: 30 → 20), and steps up again only at a loading screen. The
  game speed stays normal ([fps-rata-2026-12-10.md](docs/research/fps-rata-2026-12-10.md)).
- **Custom FPS limit** (Settings › Performance): 20, 25, 30, 40, 45, 50, 60 or your own number (15-60), with the
  screen set to a matching refresh rate. The default stays 30.
- **Presets 1080p and 2K (experimental)** for flagship phones (1080p: Snapdragon 8 Gen 2 and up, Dimensity 9xxx,
  Exynos 2400 and up, 8 GB RAM; 2K: Snapdragon 8 Gen 3 / 8 Elite class, Dimensity 9300 and up, Exynos 2500 and up,
  12 GB RAM; on Mali only with the PanVK G925 driver). Not in Basara 4 Sumeragi Lite
  ([res-2k-2026-12-10.md](docs/research/res-2k-2026-12-10.md)).
- **The Potato (Kentang) preset**, below Ultra Light, for the weakest phones (Mali-G52, G57 MC2, G76, Adreno below
  the 630): 270p, distant effects (beyond 30 m) not drawn, less effect and stage detail, the stage's colour overlay
  layers off, shadows always off, and the pipeline-selection memo on. Recommended automatically for those GPUs
  ([lowend-2026-12-10.md](docs/research/lowend-2026-12-10.md)).
- On those phones, with a 120 Hz screen and a 30 limit, the launcher suggests an FPS limit of 24.
- **Shadow quality** (Settings › Graphics): Automatic / Low (512²) / Medium (1024²) / High (2048²).
- **Widescreen resolution:** Match preset (default) or Lighter, one step below the preset.
- **Screen fill:** Fit (black bars, default) or Stretch to fill a 20:9 screen.
- A **Support via PayPal** button ([paypal.me/dezerox](https://paypal.me/dezerox)) on Home and in About, next to
  Saweria: side by side, stacked on a narrow screen.
- **2 players: touch + gamepad** (Settings › Controls, and ≡ MENU › Controls while playing, at once): one player on the
  on-screen controls, the other on one gamepad, split screen. The touch controls play Player 1 (default) or Player 2 and
  stay on screen while the pad is used; one gamepad only (the one pressed first), no `port.N=` or auto-join in this
  mode. Player 2 joins in the game with TOUCHPAD (Back/Select on a gamepad) on character select or battle preparation.
  `B4S_TOUCH_PORT=0|1|2` in `env.txt` overrides it (`runtime/pcport/runtime_pad.c` `touch_port`; host test
  `tools/bench/pad_route_test.sh`).
- **The Invincible cheat (Kebal):** the players' HP (1P and 2P) does not go down in battle (≡ MENU › Cheats, or
  Settings › Advanced › Cheats at game start). Every cheat now acts only while a battle runs
  ([cheat-invincible-2026-12-11.md](docs/research/cheat-invincible-2026-12-11.md)).

### Faster

- **LDAPR:** the recompiled game code uses the lighter ARMv8.2 load-acquire instruction. POCO X6: 3-5 % less CPU on
  the game's main thread and 6-9 % less on its job threads, battle FPS up 2-5 %. The ARMv8.0 APK keeps the old code
  ([rcpc-2026-12-10.md](docs/research/rcpc-2026-12-10.md)).
- **ThinLTO and PGO:** `libmain.so` is built again with ThinLTO and a profile from seven testers' phones (Adreno 610,
  618 and 710, Mali-G57 and G76, PowerVR, Xclipse), so the code that runs most in battle is laid out for it
  ([pgo-thinlto-2026-12-10.md](docs/research/pgo-thinlto-2026-12-10.md)).

## 1.1.0 (versionCode 112), 2026-12-09

GitHub release `v1.1.0` with two APKs: `b4s-1.1.0-android-arm64.apk` and, new, `b4slite-1.1.0-android-arm64.apk`
for **B4S Lite** (now Basara 4 Sumeragi Lite): a separate, lighter app with its own data folder `/sdcard/B4S-Lite`,
the minimal HUD on and lighter recommended settings, installed next to the normal one. Installs over 1.0 (same key,
saves stay).

### Fixed

- **Mali:** no blue/magenta/white flood for a few seconds during special attacks: invalid colour values are made 0 as
  on PS4 ([effect-flood-2026-12-09.md](docs/research/effect-flood-2026-12-09.md)). Shaders are built again once after
  the update.
- **Xclipse with Samsung's driver** (Galaxy A56): dark or black 3D backgrounds; the BC4/BC5/BC7 textures it lacks are
  converted to EAC/ETC2 as on Mali ([xclipse-bc-2026-12-09.md](docs/research/xclipse-bc-2026-12-09.md)).
- **Xclipse with radv-xclipse** (Galaxy S26): the BC texture errors, and black 1-2 fps cutscenes (depth textures
  asked with more levels than they have).
- **Mali with JimVulkan r10:** the GPU no longer stops (code 23) with Display resolution "Phone screen resolution"
  (the screen size is capped at 1080 lines on Mali, not with PanVK G925), nor when the notification panel is pulled
  down (the screen buffers are imported with safe attributes)
  ([mali-0x88-root-cause-2026-12-09.md](docs/research/mali-0x88-root-cause-2026-12-09.md)).
- **Black opening movie** (the phone's video decoder gives no picture, e.g. POCO F4): another decoder is tried, then
  the movie is skipped.
- Everything from the 1.0.1 to 1.0.3 test builds below.

### Added

- **Add DLC** takes a `.zip` of extracted DLC folders as well as a `.zip` of DLC `.pkg` files, read without
  unpacking; **Choose DLC Folder** for folders already extracted; DLC also with a game loaded from a folder.
- **Minimal HUD** (Settings › Graphics; off by default, on in B4S Lite): dialogue boxes, battle reports and notices
  hidden in battle, voices kept; switchable in ≡ MENU › General.
- **Cheats:** the BASARA Gauge and Sengoku Drive have Off / Unlimited / Trigger (Trigger refills as you fight).
- A **Support on Saweria** button on Home and in About; **launcher orientation** (follow phone, landscape,
  portrait); About › Source Code opens the GitHub page.
- Frame generation's overlay shows the real and the shown fps (e.g. 30/60 FPS, FG x2).

### Changed

- GPU driver downloads for the Adreno 8xx: Turnip Gen8 V37 first on every 8xx (V39 stopped the GPU on a POCO F7,
  Adreno 825, and a Xiaomi 15, Adreno 830).

### Known problems

- Audio delay reported on a few phones (Snapdragon 8 Gen 5, Galaxy S26).
- Snapdragon 778G (Adreno 642L) can still lose the GPU when the phone is very hot.

## 1.0.1 to 1.0.3 (versionCodes 104 to 106), 2026-12-08 to 2026-12-09

Test builds for the testers, not GitHub releases; everything in them is in 1.1.0.

### 1.0.3 (versionCode 106)

- **No more permanent freeze** while a story briefing loads (Helio G99 and others): the wait for the frame on
  screen is released after 0.2 s ([permanent-freeze-2026-12-08.md](docs/research/permanent-freeze-2026-12-08.md)).
- **Mali-G925** (Dimensity 9500) no longer freezes on the title screen: the texture compression shaders are built
  in the background.
- **Mali with the phone's own driver** no longer closes at the first frame: before playing, the launcher offers a
  PanVK driver already on the phone or the recommended download.
- **A Turnip driver chosen on a GPU that is not an Adreno** is pointed out before playing (before, code 23 at once),
  with a button back to Automatic.
- **A damaged game `.pkg`** (an unfinished download or copy) behind a black screen is named after the game closes.
- Driver downloads: PanVK G925 v0.003 first for the Mali-G925; radv-xclipse v1.9.0 for Samsung Xclipse.

### 1.0.2

- **Choose Game Folder** (Settings › Game data): an extracted 01.02 game folder (`CUSA01159` with `eboot.bin`,
  `sce_sys` and `sce_module`) is used where it is, with no `.pkg` and nothing to copy.
- Send Log opens the share list again (WhatsApp, Telegram, Drive, email...); the developer's Telegram stays as a
  second option.

### 1.0.1 (versionCode 104)

- **Widescreen:** the three game functions it changes every frame run natively instead of under FEX: far fewer
  hitches ([widescreen-fex-2026-12-08.md](docs/research/widescreen-fex-2026-12-08.md)).
- **Frame generation** can no longer be turned on with an Adreno 6xx, a Bifrost Mali (G52, G76) or a Mali-G57
  (the GPU froze from the first frame on an Adreno 618; battle fps halved on a Mali-G76).
- The water reflection at ¼ of the screen and the Ultra Ringan preset: the functions run while a stage loads are
  native too.

## 1.0 (versionCode 103), 2026-12-08

The first release under the `v1.0` tag: every fix of the 0.1.3 test builds up to dev49.1 in one version.
**Signed with a new release key:** uninstall a 0.1.x test build first (the saves in `/sdcard/B4S` stay; the app's
settings and the shader cache are made again). Later updates install over 1.0.

### Fixed (since 0.1.3-dev45)

- No more crash after long sessions (30-50 minutes, mostly story mode; "2049 nested native activations").
- Story-mode character intros and cutscenes no longer squeak or cut out (the movies' 5.1 audio was read as 6
  channels).
- No more flashing of old frames after the game sat in the background (Adreno drivers with sparse buffers).
- No black water on water stages with Seimbang and lighter presets: the reflection is drawn at ¼ of the screen
  instead of turned off.
- Adreno 6xx (778G, 870, 732G): a newer Turnip by default, and the FPS limit drops from 30 to 25 when the phone is
  critically hot.
- Frame generation works: its library was missing from every earlier APK.

### Added

- Frame generation (Settings › Graphics, experimental, with your own `Lossless.dll`): 30 real fps shown as 60. It
  needs GPU headroom ([frame-generation.md](docs/research/frame-generation.md)).
- Mali with PanVK: BC textures transcoded to EAC/ETC2, which Mali GPUs sample directly (much less GPU memory;
  [mali-bc-transcode-2026-12-08.md](docs/research/mali-bc-transcode-2026-12-08.md)).
- Widescreen (experimental), in Settings › Graphics ([widescreen-2026-12-08.md](docs/research/widescreen-2026-12-08.md)).
- The Ultra Ringan preset (270p) for phones below the Helio G99.
- DLC: Settings › Game data › Add DLC takes `.pkg` files or one `.zip` of many `.pkg` files.
- Swipe the right side of the screen to turn the camera.
- Send Log straight to the developer's Telegram.
- From the 0.1.3-dev43 to dev45 builds: the in-game menu (≡ MENU, or L3+R3 on a gamepad) with the cheats; touch
  control opacity, size and vibration; the game stays alive in the background with a "Game running" notification;
  gamepad button mapping and a second player; Reset & Clean; an automatic save backup at every game start; app
  updates from inside the app (checked against the release's SHA-256 and signature).

### Changed

- Snapdragon 8 Elite / 8 Gen 3 / Dimensity 9400-9500: the game threads are no longer held on two cores (no longer
  stuck near 28 fps).
- Driver downloads: TurnipZ v0.5.0 for every Adreno 6xx/7xx (and the 810/829/830/840); Turnip Gen8 V37 first on the
  Adreno 825 (POCO F7).
- Mali G720/G925: low latency mode on.

### Known problems

- Snapdragon 778G (Adreno 642L) can still lose the GPU when the phone is very hot.
- Mali-G76/G52 (Galaxy S10+, Helio G88): battles stay under 10 fps.
- The game's own 30 fps mode slows the game down whenever the phone drops below 30 fps: use the normal 30 fps limit.

## 0.1.4 (versionCode 62), planned, not released under this number

Its changes reached the testers in the 0.1.3 test builds and are all in 1.0.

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
