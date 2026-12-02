# Heavy games on mid/low Android phones: what ports and emulators do, and what it means for B4S

Research agent, 2026-12-01. Reading and web research only: no phone, no rn4qsla, no builds.
The question (user, in Indonesian): *how do Android ports cope with heavy games on mid/low-end phones?*
It is answered here for our two Sengoku Basara 4 Sumeragi ports on the Poco X6 (Snapdragon 7s Gen 2: 4x A78 @ 2.4 GHz + 4x A55,
Adreno 710, 12 GB, 2712x1220 120 Hz panel, HyperOS 3 / Android 16).

**Labels.**
- **[M-ours]**: measured in our repos (file named).
- **[M-src]**: measured by the cited source (not by us, usually not on our hardware).
- **[V]**: vendor or partner claim.
- **[S]**: seen only in search-result text or a mirror; the page itself did not load.
- **[C]**: community anecdote.
- **[E]**: my estimate (reasoning given).
- **[code]**: read in our source tree today.

Every external claim has its URL next to it. Nothing here was copied from GPL code; GPL projects are cited for facts only.

---

## Summary

### The top findings

1. **Commercial ports scale down for weak phones mostly with three levers**, plus hand-tuned per-device presets:
   - lock 30 fps;
   - lower the internal resolution and upscale it;
   - cut effects last.

   Feral gives most phones one fixed preset. Its "Performance" preset is only for Adreno 650/660-class GPUs
   ([Alien FAQ](https://www.feralinteractive.com/en/faqs/alienisolation/latest/android/)), and the Adreno 710 is on none of its lists.
   iPhone ports of console games run at ~360-400p internal and 30 fps
   ([RE4 [S]](https://m.gsmarena.com/resident_evil_4_for_iphone_review-news-61067.php),
   [Death Stranding [S]](https://www.eurogamer.net/digitalfoundry-2024-death-strandings-ios-and-macos-ports-are-a-mixed-bag)).
2. **Thermal control beats peak tuning.**
   - Netmarble found that resolution was the largest thermal lever, and shadows and textures minor. It moves the target fps from 60
     down to a floor of 30 as heat rises
     ([story](https://developer.android.com/stories/games/netmarble-got-adpf)).
   - Lineage W with its own settings driven by ADPF held 60 fps where it had fallen to 32 fps by minute 4
     ([story](https://developer.android.com/stories/games/lineagew-adpf)).
   - For us: the X6 big cores run at **1.9 GHz max under HyperOS power policy even when cool**, **1.5 GHz when warm**, and **1.19 GHz**
     in the PS3 APK's character-select test [M-ours].
   - Back-to-back PS4-port battle runs spread **12.6-19 fps** for one build [M-ours].
   - So sustained clocks are worth as much as any single optimisation.
3. **Emulators on phones win mostly in their own runtime, not with "hacks" that lower accuracy.** The measured big wins:
   - thread placement: ARMSX3 Killzone 3 **+22 %** with the audio SPU thread isolated, and audio underruns 100-280 per 10 s → 0
     ([ARMSX3 #281](https://github.com/ARMSX2/ARMSX3/issues/281));
   - a zero-timeout fence poll on Turnip/KGSL that slept until the fence signalled: **+26 %** once fixed (same issue);
   - stopping idle threads from spinning (ARMSX3 1.6.5);
   - yuzu's native code execution (NCE): **+20-100 %**
     ([yuzu](https://yuzu-mirror.github.io/entry/yuzu-progress-report-nov-2023));
   - persistent pipeline caches: Killzone 3's cached pipelines load in **31 s → 0.08 s**.

   RPCS3's own tooltip says a resolution scale below 100 % "will usually not improve performance". Its developer says this game's
   framebuffer DMA copy defeats resolution scaling anyway
   ([tooltips.h](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/rpcs3qt/tooltips.h),
   [#6023](https://github.com/RPCS3/rpcs3/issues/6023)).
4. **Console audio DSP that is too heavy has always been solved by replacing the DSP with native code.** Low-level emulation of the DSP
   (LLE) is kept for accuracy, and the gap is large:
   - Citra: "LLE audio makes every game run at around 5FPS or less"
     ([Citra](https://citra.azahar-emu.org/entry/accurate-audio-emulation/));
   - Dolphin: "LLE recompiler (slow)";
   - N64: native high-level audio (HLE) gave +6-10 fps.

   **RPCS3 has no HLE for MultiStream**: it runs the game's own SPU DSP, and only codec decoding goes native.
   - cellAtracXdec runs through FFmpeg ([#15538](https://github.com/RPCS3/rpcs3/pull/15538)).
   - MultiStream itself has no HLE ([#948](https://github.com/RPCS3/rpcs3/issues/948)).

   What else exists:
   - Reverb has shipped *missing* in emulators (Citra 2016, Vita3K NGS), and XAudio2 documents hosting I3DL2 reverb at 24 kHz.
   - MultiStream's own API has DSP-bypass and voice-priority-limit calls (#948).
   - RPCS3 time-stretching is off by default because of "a huge reduction in audio quality"
     ([#5456](https://github.com/RPCS3/rpcs3/pull/5456)).
   - Buffering only absorbs jitter. Per #5456, the CPU must still "drive a full audio buffer every 5.(3)ms on average": exactly our
     187.5 blocks/s.
5. **Android gives an app without root more than it seems, but HyperOS support has to be checked on the device:**
   - thermal headroom: at most one call every 10 s;
   - ADPF hint sessions: on Snapdragon they map to Qualcomm's performance engine (QAPE) `hint_low_latency` for the listed threads;
   - `setFrameRate`, Swappy;
   - affinity and nice down to -20 for its own threads;
   - Game Mode;
   - `getExclusiveCores`.

   It cannot get SCHED_FIFO, raise uclamp or write cpufreq. Both apps already:
   - declare `appCategory="game"`;
   - ship a `game_mode_config` that opts out of OEM downscaling and fps override [code];
   - (PS4 port only) pin the renderer's critical threads to the A78s [code].

   Neither app uses ADPF, the thermal API, `setFrameRate` or Swappy [code].
6. **Two findings from our own code matter more than anything external:**
   - **PS3 port:** the APK does not set `VK_DRAW_BATCH=1` [code].
     - Without it, the RSX Vulkan backend submits and **waits for the GPU after every guest draw**.
     - With it, it still waits at every 512-draw flush. Every draw is its own render pass with LOAD/STORE.
     - It creates pipelines without a `VkPipelineCache`, so the driver recompiles them on every boot.
     - This is the first suspect for the 5-9 fps menus. The CPU clock is the second: cpu4 was at 1.19 GHz.
   - **PS4 port:** in battle at ~1600 draws a frame, **480p was no faster than 540p** [M-ours].
     - Dynamic resolution, the commercial ports' main lever, buys little there.
     - Per-draw cost, CPU-GPU overlap, the present pass (4.3 ms), frame pacing and sustained clocks are the levers.

### Top 5 per port (detail and the full lists in §5)

**PS4 base (FEX + shadPS4 renderer; ~28 fps in battle with 512² shadows):**
1. **A cheaper present path.**
   - The presenter costs 4.3 ms a frame [M-ours]. Give the surface the internal size, so the hardware compositor (HWC) scales it for
     free, or make the presenter one Snapdragon GSR 1 (SGSR) pass.
   - SGSR costs 0.30-0.48 ms on flagships ([SGSR](https://github.com/SnapdragonStudios/snapdragon-gsr/blob/main/sgsr/v1/README.md)).
   - First split the 4.3 ms into scaling and required work.
   - Estimate: **+1-2.5 fps** in battle [E].
2. **A 30 fps lock with real pacing.**
   - The game's own 30 fps mode plus the existing delta-limit fix.
   - `ANativeWindow_setFrameRate(60)` so the 120 Hz panel drops to 60.
   - Present timestamps through Swappy or `VK_GOOGLE_display_timing`.
   - Even 33 ms frames and less heat; average fps unchanged [E].
3. **Sustained clocks.**
   - A/B test Game Turbo, Game Mode Performance and an ADPF hint session for the four pinned threads, against the measured 1.9 GHz
     policy cap and 1.5 GHz when warm.
   - A thermal-headroom governor that steps shadows and the frame cap down before throttling.
   - Worth up to **+25 % CPU clock** if the cap lifts [E].
4. **The menu's 1080p data target.** The `RenderTargetTexture_ps4.rtex` 960x540 mod is ready. 36 ms of the menu's ~66 ms GPU frame
   is 1080p passes [M-ours]. Estimate: menu 13-15 → ~20-25 fps [E].
5. **Per-draw and sync cost:**
   - `B4S_FAST_COPY` A/B (ready);
   - Turnip `TU_AUTOTUNE_ALGO` A/B;
   - a check for zero-timeout fence polls on KGSL (+26 % in ARMSX3);
   - one shadow cascade instead of two;
   - fewer far draws (LOD, crowd).

**PS3 base (ps3recomp; CPU-only battle 14-15 fps; audio must fit in one core):**
1. **Shorten the serial audio chain.**
   - Profile the split between the MultiStream core, flashATRAC and I3DL2 (PC, cheap).
   - Try reverb bypass (MultiStream's own bypass, or a pass-through I3DL2 plug-in).
   - Move ATRAC decoding off the chain onto native FFmpeg (LGPL) decoders that run ahead on another core, as RPCS3 did for its
     ATRAC decoder.
   - Without this, the projected approximate-float load of **1.07-1.31 A78-s/s** [E, engine-optimal §11] cannot keep real time on
     one A78.
   - Changes the sound only if reverb is cut.
2. **The renderer.**
   - `VK_DRAW_BATCH=1` in the APK now (A/B).
   - Then one render pass per run of same-target draws, two frames in flight instead of waiting per flush, and a persistent
     `VkPipelineCache`.
   - Menus at 5-9 fps are the target [E: large].
3. **The X6 session as planned** (slots + placement + approximate audio floats). Reserve **one A78 for the audio chain**: the audio
   cannot run on an A55, because its real-time load is ≥ 1 A78.
4. **Clocks.** The same Game Mode / Game Turbo / ADPF A/B as the PS4 port, against the 1.19 GHz seen in the APK.
   - This is a CPU-bound port, so clock ≈ fps.
5. **Game speed and pacing.** Check whether the PS3 build has MT Framework's 2-frame step clamp (slow motion below 30 fps, as found
   on the PS4 build). If so, raise it, and use the game's own 30 fps mode as the target.

---

## 0. The two ports in one table

| | PS4 base (`F:\basara_work\B4S-Android`) | PS3 base (`F:\basara_work\B4S-PS3`) |
|---|---|---|
| CPU | game x86-64 code under FEX: ~24 % of user CPU, half a core; renderer threads native (command processor 22 %, Vulkan recorder 21 %, draw prep 14 %) [M-ours, phase3-renderer.md] | PPU+SPU lifted to C. CPU-only battle 13.9-14.9 fps; SPURS pool 61 % of CPU (47 % kernel); audio thread 32 ms/frame [M-ours, engine-optimal §1.1] |
| GPU | Turnip on Adreno 710; ~1600 draws/frame; 480p = 540p in battle; ~38.5 ms GPU + ~13 ms idle per frame (11-25 profile) [M-ours] | Vulkan RSX backend on Turnip; menus 5-9 fps (character select 5.3 flips/s at cpu4 1.19 GHz) [M-ours, APK3 via engine-optimal §11] |
| Battle | ~28 fps with 540p + scene views + 512² shadows (caller's figure) | projected ~12-35 CPU-only, ~8-27 with an A78 kept for RSX [E, §11] |
| Audio | NGS2 HLE (native); SDL3/AAudio; queue fixed to 2176 frames [M-ours, phase3 §Choppy sound] | game's MultiStream SPU DSP (core + flashATRAC + I3DL2), 187.5 blocks/s, serial; approximate floats −42 % on PC; needs ~1.07-1.31 A78-s/s on the X6 [E] |
| Known fixes in place | 540p and scene-view patches, `BB_FRAMES_AHEAD=2`, event-flag condvars, delta limit 4, big-core pinning, persistent pipeline cache + warm-up + opt-in async pipelines [code] | slots v2, approximate audio floats, `GCM_PARK_GRACE_MS=5000` |

---

## 1. Commercial ports: how they scale down

### 1.1 Per-device presets and whitelists (Feral)

- **Fixed presets, tuned per device.**
  - Alien: Isolation: "Graphics settings are tuned per-device for a balance between performance, visuals and battery life."
  - Players choose only Graphics (the default), Battery Saver, or Performance.
  - Performance is "only available on devices with a Mali-G78, Adreno 650 or Adreno 660 GPU".
  - [Alien FAQ](https://www.feralinteractive.com/en/faqs/alienisolation/latest/android/)
- **Other titles** enable their better presets only on listed GPUs:
  - GRID Autosport: Adreno 630-660/730 and Mali-G72 MP18 and up
    ([GRID FAQ](https://www.feralinteractive.com/en/faqs/gridautosport/1.6/android/));
  - XCOM 2: "Performance and Graphics presets are only available on high-end devices"; voices and SFX are optional downloads
    ([XCOM 2 FAQ](https://www.feralinteractive.com/en/faqs/xcom2collection/1.5/android/));
  - Medieval II: a battery-saver mode, and a *gameplay* knob (unit size) with a performance warning
    ([Medieval II FAQ](https://feralinteractive.com/en/faqs/medieval2/latest/android)).
- **Feral blocks devices** that cannot run a game from buying it (same Medieval II URL). The 7s Gen 2 is not on its lists.
- **Frame rate.** Feral's FAQs give no number. Alien's default preset targets 30 fps per a Feral AMA relayed by TouchArcade
  ([TouchArcade [S]](https://toucharcade.com/2021/12/16/alien-isolation-mobile-review-frame-rate-resolution-performance-battery-saver-ipad-pro-iphone-11-settings/)).
- **Bandwidth.** XCOM 2 is Vulkan-only. Samsung recommended R11G11B10 intermediates (32 instead of 64 bpp), which "halves the
  bandwidth" and allows framebuffer compression (AFBC/UBWC)
  ([Samsung [V]](https://developer.samsung.com/galaxy-gamedev/gamedev-blog/xcom-2.html)).

### 1.2 Big mobile-first games

- **Call of Duty: Mobile** with Samsung Adaptive Performance [V]
  ([Samsung](https://developer.samsung.com/galaxy-gamedev/gamedev-blog/cod.html)):
  - shadow distance 80 → 50, foliage LOD 1 → 0.8, animation LOD 0 → 2, target fps 60 → 57 when heating fast;
  - **+7 % average fps, −2 °C average** over 3 matches.
- **Warzone Mobile** uses GSR 1 at 1.5x ([Qualcomm [V]](https://www.qualcomm.com/news/onq/2023/04/introducing-snapdragon-game-super-resolution)).
  Google's case study mentions [S] ([story](https://developer.android.com/stories/games/codwzm-vulkan)):
  - Vulkan as a hardware filter;
  - specialization constants to dodge driver compiler bugs;
  - non-bindless fallback shaders;
  - render-target aliasing.
- **Genshin Impact** has a separate mobile rendering pipeline [S]
  ([Unite slides](https://www.docswell.com/s/UnityJapan/KWRPQ5-210617-unity-dojo20211mihoyozhenzhongyi)).
  Its minimum is a Snapdragon 660 with 4 GB ([HoYoLAB](https://www.hoyolab.com/article/45786393)). I found no official source for
  its 30/45/60 tiers.
- **Fortnite / PUBG / Unreal Engine device profiles.** Android_Low/Mid/High tiers, matched on GPU family, model, Android and Vulkan
  version. The lowest shadow quality is a 512 map with one cascade
  ([Epic](https://dev.epicgames.com/documentation/en-us/unreal-engine/customizing-device-profiles-and-scalability-in-unreal-engine-projects-for-android)).
- **Textures.** Google Play serves the first texture format the device supports. ASTC is on >80 % and ETC2 on >95 % of Play devices
  ([Play](https://developer.android.com/guide/playcore/asset-delivery/texture-compression)).

### 1.3 Console games on iPhone, and GTA on Netflix

- **Resident Evil 4:** 30 fps, ~360p internal, MetalFX to 720p
  ([GSMArena [S]](https://m.gsmarena.com/resident_evil_4_for_iphone_review-news-61067.php)).
- **RE Village:** "close to or below 30fps" even at the lowest settings
  ([GSMArena [S]](https://www.gsmarena.com/resident_evil_village_for_iphone_review-news-60519.php)).
- **Death Stranding:** dynamic resolution averaging ~400p, 30 fps target, no settings
  ([DF [S]](https://www.eurogamer.net/digitalfoundry-2024-death-strandings-ios-and-macos-ports-are-a-mixed-bag)).
- **AC Mirage:** 30 fps cap even on M4; "MetalFX upscaling are core technologies"
  ([TouchArcade [S]](https://toucharcade.com/2024/06/24/assassins-creed-mirage-iphone-interview-ubisoft-sofia-producer-controller-support-touch-controls-uncapped-frame-rate-ipad-m1-metalfx/)).
- **GTA Trilogy on Netflix** does ship on Android. Netflix asks for "high-performance CPUs and GPUs"; no frame data
  ([Rockstar FAQ [S]](https://support.rockstargames.com/articles/55vguzFWeMshS8q26VLM7t/grand-theft-auto-trilogy-the-definitive-edition-on-netflix-games-faq)).
- No evidence that RE4, Village, Death Stranding or Mirage shipped on Android.

### 1.4 Techniques and their published numbers

| Technique | Published number | Source |
|---|---|---|
| **GSR 1** (one pass, 12-tap Lanczos-like + adaptive sharpening, BSD-3) | 1240x576 input: SD888 0.476 ms (bilinear 0.248), 8 Gen 1 0.356 (0.196), 8 Gen 2 0.295 (0.156), at max GPU clock [V] | [SGSR README](https://github.com/SnapdragonStudios/snapdragon-gsr/blob/main/sgsr/v1/README.md) |
| GSR 1, game example | Farming Simulator 23: native 1080p 17 fps vs 1.7x upscale 30 fps [V] | [Qualcomm](https://www.qualcomm.com/news/onq/2023/04/introducing-snapdragon-game-super-resolution) |
| **GSR 2** (temporal; needs depth + motion vectors) | 0.9-2.4 ms to 1260x2800; "up to 8ms at the lowest GPU frequency" (8 Gen 3) [V] | [Qualcomm](https://www.qualcomm.com/developer/blog/2024/10/introducing-snapdragon-game-super-resolution-2) |
| Arm ASR (temporal, from FSR2) | Immortalis-G720, 2800x1260: 19 fps native → +17 % (1.5x), +33 % (1.7x), +87 % (2x) [V] | [Arm](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/join-the-upscaling-revolution-with-arm-asr) |
| Qualcomm upscale order | "prefer ANF, then SGSR, and finally frame buffer blits"; SurfaceFlinger rescales the final image "with efficiency" [V] | [Adreno best practices](https://docs.qualcomm.com/bundle/publicresource/80-78185-2/topics/mobile_best_practices.md) |
| 30 fps "battery mode" | Asphalt 9: power "up to 70 %" lower, 35 % longer play [V] | [Gameloft story](https://developer.android.com/stories/games/gameloft-gamemode) |
| Refresh rate = target fps | higher refresh only adds power; use Swappy or the frame-rate API | [Android power](https://developer.android.com/games/optimize/power) |
| WindowManager downscale (Game Mode intervention) | "up to 30% of GPU and 10% of overall system power" | [interventions](https://developer.android.com/games/optimize/adpf/gamemode/gamemode-interventions) |
| Thermal-driven resolution + fps (60 → floor 30) | headroom 1.04 → 0.92; fps 40-56 swings → 50-60 [M-src] | [Netmarble](https://developer.android.com/stories/games/netmarble-got-adpf) |
| ADPF + the game's own quality settings | Pixel 6: 60 → 32 fps by min 4 without; stable 60 with [M-src] | [Lineage W](https://developer.android.com/stories/games/lineagew-adpf) |
| Six-step fidelity ladder (resolution, texture, shadow, effect) | fps stability 75 → 96 %, throttling at 22 min instead of 16 [M-src] | [Kakao](https://developer.android.com/stories/games/kakaogames-adaptability) |
| Pipeline cache | Mali-G76: re-creation 24.4 ms with a cache vs 50.4 without [M-src]; validate the blob and write it atomically | [Khronos sample](https://docs.vulkan.org/samples/latest/samples/performance/pipeline_cache/README.html), [Roblox](https://about.roblox.com/newsroom/2021/02/creating-a-robust-pipeline-cache-with-vulkan) |
| Create all pipelines at init; use `LINK_TIME_OPTIMIZATION` in shipping builds; FIFO + `minImageCount=3`; MAILBOX "can cost significant battery … for no benefit" | [V] | [Adreno best practices](https://docs.qualcomm.com/bundle/publicresource/80-78185-2/topics/mobile_best_practices.md) |
| Tiler hygiene | minimise render passes; CLEAR/DONT_CARE load ops; subpass merging ">10 % frametime"; "MSAAx2 is likely to be practically free"; FP16 "an easy performance win" [V] | same |
| Animation LOD / budget | Unreal's Animation Budget Allocator throttles skeletal ticking by importance [S] | [Epic](https://dev.epicgames.com/documentation/en-us/unreal-engine/animation-budget-allocator-in-unreal-engine) |

**Reading [E].**
- GSR 1 on an Adreno 710 should cost several times its flagship numbers: still ~1-2 ms for a 540p → 720p/1080p pass. That is
  about half our current 4.3 ms presenter, with better quality than bilinear.
- GSR 2 (temporal) would need motion vectors from a translated renderer we do not control, and costs 4-8x more at low clocks. It is
  not a candidate.

---

## 2. Android platform tools for sustained performance (what an app can do, no root)

### 2.1 ADPF: thermal API, performance hints, Game Mode, sustained/fixed performance

- **Thermal API** ([guide](https://developer.android.com/games/optimize/adpf/thermal)):
  - Java API 30, NDK API 31.
  - `getThermalHeadroom(forecastSeconds)`: 0.0 means no throttling, 1.0 means `THERMAL_STATUS_SEVERE`.
  - **Do not call it more than once every 10 s, or it returns NaN.** A first value of NaN or 0 means unsupported.
  - Some devices always report `THERMAL_STATUS_NONE`; Google's heuristics then read headroom >0.85 as light, >0.95 as moderate and
    >1.0 as severe.
  - Suggested responses: "shift to smaller cores, reduce the frame rate, or lower fidelity".
- **Performance Hint API**
  ([guide](https://developer.android.com/games/optimize/adpf/performance-hint-api),
  [AOSP](https://source.android.com/docs/core/perf/performance-hint-api)):
  - Java API 31, NDK API 33.
  - A session holds the thread ids of one workload and a target duration. Report the actual duration every cycle (every frame for
    render threads). `setThreads` adds threads later.
  - Purpose: the system can "ramp up more aggressively … and lower the clocks quickly"; the default governor "can take ~200ms to
    ramp".
  - Google says apps should not set affinity: "PerformanceHint API knows how to make that decision on your behalf".
  - **On Snapdragon**, `createHintSession` maps to Qualcomm's QAPE: `set_desired_content_rate()` from the target, and
    `hint_low_latency` for the listed threads
    ([Qualcomm](https://docs.qualcomm.com/bundle/publicresource/80-PK177-134/topics/google_adpf_and_qape.md)).
  - Support depends on the vendor's power HAL; without it the session is null or unsupported. **Whether HyperOS on the 7s Gen 2
    implements it is unknown.** Check at run time: session != NULL and a preferred update rate > 0.
  - ARMSX3 ships ADPF hints ([release 0.7](https://github.com/ARMSX2/ARMSX3/releases/tag/0.7)), with no published A/B number.
  - Lineage W made ADPF an opt-in setting because "ADPF is not fully supported by all Android-powered device manufacturers"
    ([story](https://developer.android.com/stories/games/lineagew-adpf)).
- **Game Mode / Game State** ([about](https://developer.android.com/games/optimize/adpf/gamemode/about-API-and-interventions)):
  - Android 13+, or selected Android 12 devices.
  - The API *tells the game* the user's mode (Standard, Performance, Battery).
  - OEMs may also apply interventions (backbuffer downscale, fps throttling) unless the game opts out.
  - **Both our apps opt out of downscaling and fps override and declare Performance/Battery support [code]**
    (`app/src/main/res/xml/game_mode_config.xml` in both repos).
  - Their comment says Performance mode lets the system "give the game higher clocks". Android's docs do not promise that: it is OEM
    behaviour, so measure it on HyperOS. Neither app reads the mode or sets a game state yet [code].
- **Sustained performance mode** (`Window.setSustainedPerformanceMode`, API 24):
  - A device that reports support through `PowerManager.isSustainedPerformanceModeSupported()` must keep consistent performance for
    30 min, usually by capping clocks ([AOSP](https://source.android.com/docs/core/power/performance)).
  - It is optional for OEMs; check on the X6. If supported, it trades peak for flat performance, which suits our A/B tests and long
    battles.
- **Fixed performance mode:** `adb shell cmd power set-fixed-performance-mode-enabled true`. For benchmarking only; it fixes CPU and
  GPU at a device-chosen operating point ([guide](https://developer.android.com/games/optimize/adpf/fixed-performance-mode)). If
  HyperOS honours it, our X6 A/B runs could use it instead of waiting for cool-down (untested).

### 2.2 Frame pacing and refresh rate

- **Swappy** (Android Frame Pacing, AGDK) ([guide](https://developer.android.com/games/sdk/frame-pacing)):
  - Uses Choreographer plus presentation timestamps (`VK_GOOGLE_display_timing`) and fences.
  - Fixes the 30-fps-on-60-Hz pattern "49 ms, 16 ms, 33 ms" and queue stuffing.
  - Offers 120/60/40/30 fps on 60+120 Hz panels.
  - Recommended start: auto swap interval off, auto pipeline off, swap interval = 1e9/fps.
  - Mir 2 cut its slow-session rate from 40 % to 10 % with it.
- **`setFrameRate`** (API 30; `ANativeWindow_setFrameRate`)
  ([guide](https://developer.android.com/media/optimize/performance/frame-rate)):
  - "a game that intends to not run higher than 60Hz … can call `setFrameRate(60, FRAME_RATE_COMPATIBILITY_DEFAULT)`" so a
    high-refresh device runs at 60.
  - When the display runs at a multiple of the game's rate, set presentation timestamps.
  - [E] On the X6's 120 Hz panel, a ~28 fps game presented with FIFO lands on 4 or 5 vsyncs (33.3 / 41.7 ms): visible judder and
    extra compositor power. We have never recorded the X6's refresh rate during a run (`dumpsys SurfaceFlinger` would show it).
- Qualcomm's swapchain advice: FIFO, 3 images; MAILBOX costs power for no benefit (§1.4).
  - Our PS4 port: MAILBOX gave the same fps as FIFO [M-ours, memory note 2026-11-30], and the swapchain uses `minImageCount + 1`
    [code, `vk_swapchain.cpp`].

### 2.3 Threads on big.LITTLE without root

| Mechanism | Allowed for an app? | Notes |
|---|---|---|
| `sched_setaffinity` on own threads | yes, within the app's cpuset | Android discourages it ([AGI](https://developer.android.com/agi/sys-trace/threads-scheduling); perf-hint guide). Moving between cpusets (background ↔ top-app) resets the mask, so **re-apply on resume**: the `getExclusiveCores` doc says the OS resets affinity when the app leaves the foreground ([Process](https://developer.android.com/reference/android/os/Process)). Measured wins elsewhere: ARMSX3 Killzone 3 +22 % ([#281](https://github.com/ARMSX2/ARMSX3/issues/281)); but ARMSX3's older "six SPU threads [on] four cores" pinning was worse than the OS ([0.5](https://github.com/ARMSX2/ARMSX3/releases/tag/0.5)). PS4 port: `runtime/b4s/thread_placement.c` pins GpuComm, VkRecorder, main and rendering to the A78s [code] |
| `getExclusiveCores()` | yes (API 24) | "On some devices, the foreground process may have one or more CPU cores exclusively reserved"; Oboe's MegaDrone uses it ([sample](https://github.com/google/oboe/blob/main/samples/MegaDrone/README.md)). Unknown on the X6: query it |
| nice (`setThreadPriority`, `setpriority`) | yes, down to −20 | Android's init sets `RLIMIT_NICE` 40 ([init.rc](https://android.googlesource.com/platform/system/core/+/fd96db1/rootdir/init.rc)); the docs say apps "should not normally" use the AUDIO (−16) and URGENT_AUDIO (−19) levels. PS4 port: `B4S_BIG_NICE=-8` gave no gain [M-ours] |
| SCHED_FIFO | no (needs CAP_SYS_NICE / RLIMIT_RTPRIO) | AAudio/Oboe callback threads get a "high-priority thread" from the system ([Oboe guide](https://github.com/google/oboe/blob/main/docs/FullGuide.md)) |
| uclamp (`sched_setattr` util clamp) | no raising | Android kernels return EPERM for unprivileged clamp changes ([patch](https://android.googlesource.com/kernel/common-patches/+/18dcf7a0b55ecc7e289cee22751367969b8dafcb/android-mainline/ANDROID-sched-Make-uclamp-changes-depend-on-CAP_SYS_NICE.patch); upstream allows lowering only, [LKML](https://lkml.org/lkml/2021/6/9/1130)). ADPF is the sanctioned way to get a boost |
| cpufreq / thermal sysfs writes | no | read-only for apps; `scaling_max_freq` is readable (our harnesses log it) |
| Game Turbo (HyperOS) | user action | Xiaomi's own booster. Third-party guides say Performance mode raises CPU/GPU limits ([guide [C]](https://drfone.wondershare.com/android-xiaomi/how-to-use-game-turbo-on-xiaomi-redmi-poco-for-better-gaming.html)); a HyperOS user reports no effect ([xiaomi.eu [C]](https://www.xiaomi.eu/community/threads/nezha-os3-0-309-0-game-turbo-performance-mode-fps-boost-touch-optimization-not-working.76656/)). HyperOS 3 emulation slowdowns on some models, with a Turnip build as the workaround ([Notebookcheck [C]](https://www.notebookcheck.net/HyperOS-3-update-reportedly-hurts-game-emulation-performance-on-some-Xiaomi-devices.1185752.0.html)). No official Xiaomi documentation found |

Our own HyperOS facts [M-ours, memory notes and phase3-renderer.md]:
- the big cores capped at **1.9 of 2.4 GHz** at 44 °C, by power policy, not heat;
- **1.5 GHz** when warm;
- the shell gets `perf_event` without `kernel` (simpleperf `-e cpu-clock:u` only);
- the PS3 APK's menu test saw cpu4 at **1.19 GHz**.

### 2.4 Audio: AAudio / Oboe

- The Oboe data callback "runs in a high-priority thread" and must not block
  ([Oboe guide](https://github.com/google/oboe/blob/main/docs/FullGuide.md)).
- Oboe's glitch notes ([notes](https://android.googlesource.com/platform/external/oboe/+/7d25f15f%5E/docs/notes/glitches.md)):
  - the CPU frequency ramp "can take about 100 msec";
  - core migration makes the scheduler "lose its knowledge of the audio task workload";
  - pinning "can prevent this. But that can get in the way of the CPU scheduler".
- Oboe has `setPerformanceHintEnabled()` and `reportWorkload()` (ADPF for the callback thread)
  ([AudioStream.h](https://github.com/google/oboe/blob/main/include/oboe/AudioStream.h)).
- Unity: "On Android, apps cannot create high-priority threads, so our mixer thread is at the mercy of each device's" scheduler.
  Fixed with AAudio callbacks
  ([Unity issue](https://issuetracker.unity.com/issues/316/when-dsp-buffer-size-is-set-to-best-latency-the-audio-plays-significantly-slower-and-is-crackling-on-oneplus-7-pro)).
- **What this means for us [E].** The device side is not our problem: the PS4 port's queue fix already keeps two pulls plus a period
  queued. The PS3 port's problem is the **producer**, the game's SPU DSP chain, which no buffer size can fix (§4). The callback should
  stay a ring-buffer copy; heavy DSP belongs on its own non-FIFO thread on an A78.

---

## 3. Emulators and translation layers on mid phones

### 3.1 PS3: RPCS3, ARMSX3, aPS3e

Settings, their semantics, and what is measured (RPCS3's wiki and forum return 403; the GUI tooltips, PRs and the official config API
were used):

| Setting | What it does | Measured / documented effect |
|---|---|---|
| SPU decoder | LLVM: "fastest"; ASMJIT is x86-only, so arm64 has only LLVM ([settings_dialog.cpp](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/rpcs3qt/settings_dialog.cpp)) | - |
| SPU block size | Mega/Giga tie units together "may improve performance"; Safe for compatibility ([tooltips.h](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/rpcs3qt/tooltips.h)) | Mega became the default 2025-11-29, then was reverted 2025-12-14 after four games broke ([#17769](https://github.com/RPCS3/rpcs3/pull/17769), [#17866](https://github.com/RPCS3/rpcs3/pull/17866)). No fps figure found. **On the X6, ARMSX3 crashed loading battle with multithreaded RSX + Mega** [M-ours] |
| SPU loop detection | inserts a host yield at a decrementer read in polling loops ([commit](https://github.com/RPCS3/rpcs3/commit/cbd1b28d0d)) | off by default since 2021: it "harms performance and/or causes audio issues in most games" ([#10928](https://github.com/RPCS3/rpcs3/pull/10928)). The real spin fix is GETLLAR spin detection, on by default; it fixed audio stutter in Demon's Souls on low-thread CPUs ([#12523](https://github.com/RPCS3/rpcs3/pull/12523)). Our ARMSX3 X6 run had it on; not A/B'd [M-ours] |
| SPU XFloat accuracy | Accurate: doubles with clamp/flush/truncate; **Approximate (default)**: native floats with clamps, no denormals ([#6894](https://github.com/RPCS3/rpcs3/pull/6894)); Relaxed: approximate also for FCGT/FNMS/FREST/FRSQEST ([types](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/Emu/system_config_types.h)) | Approximate vs Accurate: GoW3 9 → 15 / 14 → 32 fps, Sly 39 → 50 ([GamingOnLinux, relaying RPCS3 [S]](https://www.gamingonlinux.com/2019/02/playstation-3-emulator-rpcs3-shows-off-more-great-progress-in-their-latest-report)). Relaxed: ~+10 % in GoW3/Wipeout ([#11461](https://github.com/RPCS3/rpcs3/pull/11461)), but white streaks in GoW3 on ARMSX3 iOS ([ios-0.0.3](https://github.com/ARMSX2/ARMSX3/releases/tag/ios-0.0.3)). Katamari's music needed Accurate ([#8963](https://github.com/RPCS3/rpcs3/issues/8963)). No MT Framework title forces any SPU setting in RPCS3's config DB ([API](https://api.rpcs3.net/config/?api=v1)) |
| Preferred SPU threads / Max SPURS threads | limits racing SPU stages / now limits active SPURS *tasks* ([#16109](https://github.com/RPCS3/rpcs3/pull/16109)) | Yakuza Dead Souls 58.3 → 68.1, Sonic Unleashed 28.7 → 44.1 fps (#16109); Yakuza 53.7 → 57.0 "& improved audio" ([#16185](https://github.com/RPCS3/rpcs3/pull/16185)). ARMSX3 Killzone 3: Max SPURS 4 no effect ([#281](https://github.com/ARMSX2/ARMSX3/issues/281)). **This is the emulator analogue of our slots** |
| Thread scheduler | OS / RPCS3 / Alternative; "not supported on CPUs with less than 12 threads"; no big.LITTLE logic upstream ([Thread.cpp](https://github.com/RPCS3/rpcs3/blob/master/Utilities/Thread.cpp)) | Intel-hybrid PR: SPU threads on E-cores only "too slow, the audio stuttered" ([#19934 [C]](https://github.com/RPCS3/rpcs3/pull/19934)) |
| Max power-saving CPU preemptions | sleeps only while the fps target is met; ≤ 50 recommended ([#12614](https://github.com/RPCS3/rpcs3/pull/12614)) | high values cause audio problems |
| Accurate SPU reservations off | "can greatly improve performance" | ARMSX3 Killzone 3 +17.6 % (#281) |
| Audio buffering / time stretching | buffer 34 ms default ([#18189](https://github.com/RPCS3/rpcs3/pull/18189)); dynamic period; stretching off (quality) | see §4 |
| Resolution scale | "Values below 100% will usually not improve performance" (tooltips.h) | **This game:** kd-11: the game "copied over stuff using DMA from where we rendered to where it wanted to output", which breaks scaling ([#6023](https://github.com/RPCS3/rpcs3/issues/6023)). ARMSX3 on the X6 used 75 % in the ~20 fps settings; not isolated [M-ours] |
| ZCULL | Precise / Approximate ("much faster") / Relaxed ("can greatly improve performance in some games") | DB: Relaxed for Sanada Yukimura-Den (the closest sibling) and Dragon's Dogma; none for Sumeragi. Our ARMSX3 X6 run used Relaxed [M-ours] |
| Write color buffers, strict mode | correctness; "might degrade performance" | RE5/RE6/Lost Planet 2 need WCB |
| Multithreaded RSX | helps many-core CPUs; "may cause slowdown in weaker CPUs" | ARMSX3: GTA IV 16-18 → 25-30 fps after a stall fix ([1.1.2](https://github.com/ARMSX2/ARMSX3/releases/tag/1.1.2)); Killzone 3 slightly better *off* (#281) |
| Shaders | Async (+ interpreter on desktop; the interpreter does not compile on Adreno, #281) | Mesa's disk shader cache is off on Android; with it, cached pipelines load in 0.08 s instead of 31 s (#281) |

**ARMSX3 specifically** ([repo](https://github.com/ARMSX2/ARMSX3)):
- **Stated requirements:** minimum Snapdragon 865/Adreno 650 "intended primarily for lighter games"; "heavier SPU/CPU demanding
  games are not" playable even at 8 Gen 2 ([1.0](https://github.com/ARMSX2/ARMSX3/releases/tag/1.0)).
- The maintainer told an Adreno 710 user "you are below the minimum requirements"
  ([#129](https://github.com/ARMSX2/ARMSX3/issues/129)). Our X6 reached ~20 fps in Osaka anyway [M-ours].
- **Measured on Android:**
  - the zero-timeout `vkWaitForFences` on Turnip/KGSL slept until the fence signalled: fixing it gave **+26 %**;
  - audio + decompression SPU thread on the little cluster and the main SPU threads on the middle cores: **+22 %**, underruns → 0;
  - a blocking frame-done check on Adreno cost 14.6 ms/frame ([0.5](https://github.com/ARMSX2/ARMSX3/releases/tag/0.5));
  - idle SPU threads stopped burning CPU: CPU 70-80 % → 30-50 % ([1.6.5](https://github.com/ARMSX2/ARMSX3/releases/tag/1.6.5));
  - WFE instead of spinning; ADPF hints; GPU Turbo (0.7).
  - Caveat for #281: measured on an 8 Gen 2, whose prime core is free for the main thread once the audio moves off it. The X6 has no
    prime core and its A55s are much slower than the A78s.
- **aPS3e:** Android hardware "is not good enough to run the big games smoothly"; a custom driver is recommended
  ([FAQ](https://github.com/aenu1/aps3e/wiki/FAQ-for-aPS3e_EN)).
- **RPCS3 itself** has "no interest in supporting phones" (Aug 2026,
  [Notebookcheck [S]](https://www.notebookcheck.net/RPCS3-team-comments-on-bringing-PS3-emulator-to-phones-and-making-more-emulators.1371489.0.html)).
- **This game in RPCS3:**
  - BLJM61248 is "Ingame" and NPJB00688 "Playable" ([compat API](https://rpcs3.net/compatibility?api=v1&g=NPJB00688)).
  - Siblings report music and dialogue cutting out, after which stage events stopped firing
    ([#10025](https://github.com/RPCS3/rpcs3/issues/10025), [#10610](https://github.com/RPCS3/rpcs3/issues/10610)).
  - [E] That suggests **game logic waits on audio events**, so audio that falls behind may stall progress, not just crackle.

### 3.2 PS2: PCSX2, AetherSX2, NetherSX2

- **EE cycle rate:** lower values reduce CPU load, "allowing lightweight games to run full speed on weaker CPUs".
- **EE cycle skip** "Helps a small subset of games like SOTC. Most of the time it's harmful to performance".
- **MTVU** (VU1 on its own thread): "Generally a speedup on CPUs with 4 or more cores".
- **Instant VU1:** a "modest speed improvement".
- **Wait-loop and INTC spin detection:** "Huge speedup for some games".
- Sources: [EmulationSettingsWidget.cpp](https://github.com/PCSX2/pcsx2/blob/master/pcsx2-qt/Settings/EmulationSettingsWidget.cpp),
  [AdvancedSettingsWidget.cpp](https://github.com/PCSX2/pcsx2/blob/master/pcsx2-qt/Settings/AdvancedSettingsWidget.cpp).
- **PCSX2's GPU cost ranking**, worst first: readbacks, uploads, copies, barriers, render passes, draws
  ([performance](https://pcsx2.net/docs/troubleshooting/performance)).
- **AetherSX2's developer:** needs 4 big cores (A75+); MTVU needs ≥ 3 big cores, otherwise it is slower; on weak phones lower the EE
  rate and raise cycle skip; per-game settings ([Android Authority [S]](https://www.androidauthority.com/aethersx2-ps2-emulator-3088419/)).
- **NetherSX2:** Vulkan with "Disable Readbacks" ([patch repo](https://github.com/Trixarian/NetherSX2-patch)).

### 3.3 Switch: yuzu forks

- **NCE (native code execution of arm64 guest code):** +20-100 % fps, and lower CPU load allowed multithreaded pipeline compiles
  again ([progress report](https://yuzu-mirror.github.io/entry/yuzu-progress-report-nov-2023)).
- Thermal throttling "can result in a 30-50% performance loss over time"; some drivers misbehave below 1x resolution
  ([yuzu Android](https://yuzu-mirror.github.io/entry/yuzu-android)).
- ASTC is native on Android GPUs, so recompression "won't do anything"
  ([May 2023](https://yuzu-mirror.github.io/entry/yuzu-progress-report-may-2023)).
- **Eden** has Fast/Accurate GPU, GPU ASTC decode, async shaders, a disk shader cache plus a separate Vulkan pipeline cache, "Force
  maximum clocks (Adreno only)", unsafe FMA
  ([strings](https://git.eden-emu.dev/eden-emu/eden/raw/branch/master/src/android/app/src/main/res/values/strings.xml)).

### 3.4 PC on Android: Winlator, GameHub, Mobox, Box64, FEX

- **FEX** ([Config.json.in](https://github.com/FEX-Emu/FEX/blob/main/FEXCore/Source/Interface/Config/Config.json.in)):
  - TSO on (off is "Highly likely to break any multithreaded application"); vector TSO and memcpy TSO off; half-barrier TSO on.
  - Multiblock on: it "can cause long JIT compilation times and stutter".
  - x87 reduced precision off.
  - [FEX-2404](https://fex-emu.com/FEX-2404/): emulating the memory model can cost "near a 10x performance hit", and vector TSO has a
    "HUGE performance impact". On LRCPC hardware, keep TSO and turn vector/memcpy TSO off (the defaults).
  - [FEX-2407](https://fex-emu.com/FEX-2407/): "efficient AVX emulation requires 256-bit SVE". The A78 has no SVE; our fexprobe
    still measured AVX ~1x native [M-ours, phase1-fexprobe.md].
  - Disk code cache capped at 1 GB ([FEX-2610](https://fex-emu.com/FEX-2610/)).
- **Box64** ([USAGE](https://github.com/ptitSeb/box64/blob/main/docs/USAGE.md)):
  - weak memory order by default (STRONGMEM=0); FASTNAN/FASTROUND on;
  - BIGBLOCK 3 for Wine; CALLRET "can give 10% or more";
  - DynaCache, a persistent translation cache;
  - per-executable rc profiles.
- **Winlator:**
  - Box64 presets per shortcut, and processor affinity in container settings
    ([repo](https://github.com/brunodev85/winlator), [v7.0 [S]](https://newreleases.io/project/github/brunodev85/winlator/release/v7.0.0)).
  - Community guides pin to cores 4-7 for pacing [C].
- **Mobox:** Turnip + DXVK, recommends a 1280x720 X11 resolution ([repo](https://github.com/olegos2/mobox)).
- **GameHub:** its own 720p medium/low claims on an 8 Elite; no A/B
  ([Notebookcheck [V]](https://www.notebookcheck.net/GameHub-Updated-Windows-game-emulator-for-Android-boosts-FPS-and-improves-Steam-support.1125780.0.html)).
- **DXVK:** graphics pipeline library (GPL) moves compiles to load time and "largely replaces the state cache"
  ([2.0](https://newreleases.io/project/github/doitsujin/dxvk/release/v2.0)). Frame-rate caps belong in one place (`maxFrameRate`
  "DO NOT USE THIS IF EXTERNAL LIMITERS ARE AVAILABLE").
- **Turnip autotune** ([Mesa](https://docs.mesa3d.org/drivers/freedreno.html)):
  - `TU_AUTOTUNE_ALGO=bandwidth` (default), `profiled` ("far more accurate", more fps variance), `prefer_sysmem` / `prefer_gmem`;
  - small render passes "always use SYSMEM" unless `TU_AUTOTUNE_FLAGS=tune_small`.
- **Turnip vs Qualcomm's driver:** PPSSPP finds Turnip "often somewhat faster"
  ([PPSSPP](https://ppsspp.org/docs/reference/custom-drivers)); yuzu says the official driver is faster in the games it renders
  correctly.

### 3.5 Vita3K

- Memory mapping gave a "Huge performance boost" and 300-400 MB less memory.
- v6: Turbo mode for Adreno and FSR.
- v10: async shader compilation, compiles 2-3x faster.
- v11: 0.5x scale, a 30 → 60 hack, per-game driver.
- Sources: [releases](https://github.com/Vita3K/Vita3K-Android/releases/),
  [libretro](https://docs.libretro.com/library/vita3k/) ("Surface Sync May improve performance by 20-40%").

### 3.6 The patterns, and which ones fit us

| Pattern | Who | Fits PS4 port | Fits PS3 port |
|---|---|---|---|
| Per-game/per-device config file + presets | all | yes (env.txt already) | yes |
| Kill busy-waits (WFE, futex, spin detection) | RPCS3 GETLLAR, ARMSX3 WFE / idle SPU, PCSX2 wait loops | check recorder's yield loop (~20 % of its samples, phase3) | **yes**: the slots removed most; `ts_lock`, `WrOutMbox`, DMA polls remain (engine-optimal §5) |
| Bound the number of worker threads | RPCS3 Max SPURS, ARMSX3 | n/a | **slots** (done) |
| Isolate the real-time audio thread | ARMSX3 #281, Oboe notes | NGS2 thread: low load | **critical** |
| Persistent pipeline cache + async compile | everyone | present; verify on Android | **missing** (`VK_NULL_HANDLE`) |
| Fix driver-specific stalls (KGSL fence poll, frame-done check) | ARMSX3 0.5, #281 | check | check |
| Approximate floats | RPCS3 default, Box64 FASTNAN, Eden unsafe FMA | FEX defaults already | done for audio; job runner = high risk |
| Resolution scale < 1 | yuzu, Vita3K, ARMSX3 75 % | only where fill-bound | complicated by the game's DMA framebuffer copy |
| Force max GPU clocks | Eden, Vita3K, ARMSX3 "GPU turbo" | `B4S_GPU_TURBO` exists (experiment) | n/a yet | 

Caveat on the last row: yuzu documents a 30-50 % thermal loss over time, so forcing clocks is a short-run win at best.

---

## 4. Audio DSP that is too heavy for one core

**How emulators handled it** (facts from the projects; no code read for reuse):
- **Native HLE of the DSP is the norm; LLE is the slow accurate fallback.**
  - Dolphin: "HLE (recommended)", "LLE Recompiler (slow)" (x86-64 only; Android has HLE or the LLE interpreter)
    ([AudioPane.cpp](https://github.com/dolphin-emu/dolphin/blob/master/Source/Core/DolphinQt/Settings/AudioPane.cpp),
    [arrays.xml](https://github.com/dolphin-emu/dolphin/blob/master/Source/Android/app/src/main/res/values/arrays.xml)).
  - Citra: "LLE (Accurate) audio makes every game run at around 5FPS or less!"; HLE launched with reverb and delay "not yet
    implemented" ([2016](https://citra.azahar-emu.org/entry/hle-audio-comes-to-citra/),
    [2018](https://citra.azahar-emu.org/entry/accurate-audio-emulation/)).
  - N64: HLE audio lists gave "a 6fps (conservative) to a 10fps or more performance boost"
    ([libretro](https://www.libretro.com/index.php/category/nintendo-64/page/2/)).
  - Zelda64Recomp, a static recompiler like ours, *recompiles* the RSP audio microcode to C
    ([N64Recomp](https://github.com/N64Recomp/N64Recomp)): the same approach as our lifted SPU DSP.
- **RPCS3**:
  - Codecs are HLE: the cellAtracXdec replacement uses FFmpeg and writes "to the same memory locations the SPU thread would"
    ([#15538](https://github.com/RPCS3/rpcs3/pull/15538)); LPCM in cellAdec produces "identical output to LLE"
    ([#16381](https://github.com/RPCS3/rpcs3/pull/16381)).
  - libmixer is partly native; libsnd3 and libsynth2 are stubs ([Modules](https://github.com/RPCS3/rpcs3/tree/master/rpcs3/Emu/Cell/Modules)).
  - **MultiStream has no HLE**; its SPU programs run as the game's code
    ([#948](https://github.com/RPCS3/rpcs3/issues/948)).
  - Audio SPU code is deadline-critical: a cold SPU-cache compile starved a CRI audio group into a crash
    ([#18852](https://github.com/RPCS3/rpcs3/issues/18852)).
- **Slow-producer handling in RPCS3** ([#5456](https://github.com/RPCS3/rpcs3/pull/5456),
  [cellAudio.cpp](https://github.com/RPCS3/rpcs3/blob/master/rpcs3/Emu/Cell/Modules/cellAudio.cpp)):
  - fixed 5.33 ms periods; a buffer (34 ms default); a period that flexes 0.5-1.2x "to give the game some extra time";
  - optional time stretching without pitch correction, off by default;
  - the cellAudio comments note that games "skip audio periods entirely if they're falling behind";
  - and: "Your CPU still needs to be fast enough to drive a full audio buffer every 5.(3)ms on average."
- **Gap filling:**
  - Dolphin "Fill Audio Gaps": "Repeat existing audio during lag spikes".
  - PPSSPP "Fill audio gaps": "repeats a bit of recent audio instead of playing silence"; it also has a reverb volume
    ([settings](https://www.ppsspp.org/docs/settings/audio/)).
  - PCSX2 switched to resampling "instead of outputting silence" ([#11135](https://github.com/PCSX2/pcsx2/pull/11135)).
  - PCSX2 TimeStretch has a ~40 ms latency floor ([#14849](https://github.com/PCSX2/pcsx2/pull/14849)).
- **Switch renderers:**
  - yuzu/Citron drop voices when the AudioRenderer falls behind its time budget, using a per-command cost estimator
    ([system.h](https://sillymon.ch/cgit/Citron/tree/src/audio_core/renderer/system.h?h=master)).
  - Both they and Ryujinx have native I3DL2 reverb implementations (GPL; facts only).
- **Vita3K** ships with NGS reverb unimplemented ("Game is using unimplemented reverb audio module")
  ([reverb.cpp](https://github.com/Vita3K/Vita3K/blob/master/vita3k/ngs/src/modules/reverb.cpp)).
- **Codec cost:**
  - PPSSPP extracted FFmpeg's ATRAC3/3+ decoders; hotspots are Huffman `decode_qu_spectra` and the "very SIMD-able"
    `ff_atrac3p_ipqf` ([#19033](https://github.com/hrydgard/ppsspp/pull/19033)).
  - FFmpeg's `atrac3.c` / `atrac3plusdec.c` are LGPL-2.1+ and use NEON-accelerated MDCT and float DSP
    ([atrac3plusdec.c](https://github.com/FFmpeg/FFmpeg/blob/master/libavcodec/atrac3plusdec.c),
    [aarch64](https://github.com/FFmpeg/FFmpeg/tree/master/libavutil/aarch64)).
  - No published ARM cost figure found.

**Middleware practice:**
- Wwise: voice count "usually has the biggest impact"; ~30 instead of 70 physical voices on low-end mobile; exceeding 100 % of the
  audio thread causes "Voice Starvation" ([Audiokinetic [S]](https://www.audiokinetic.com/wwise-cpu-optimizations-general-guidelines)).
- FMOD's Android default mix rate of 24 kHz is unverified (page blocked). FMOD 2.01 lets a game pin its mixer thread
  ([FMOD [S]](https://fmod.com/docs/2.03/api/welcome-whats-new-201.html)).
- XAudio2 reverb: `DisableLateField` "results in a significant CPU time savings"; reverb parameters are defined for 48 kHz and can be
  hosted at 24 kHz ([Microsoft](https://learn.microsoft.com/windows/win32/api/xaudio2fx/ns-xaudio2fx-xaudio2fx_reverb_parameters)).
  The I3DL2 parameter set is public
  ([Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/xaudio2fx/ns-xaudio2fx-xaudio2fx_reverb_i3dl2_parameters),
  [paper](https://ar5iv.labs.arxiv.org/html/2109.12471)); Sony's MultiStream implementation is not.
- **MultiStream's own API has DSP bypass and voice limits**, per RPCS3 #948's function list:
  - bypass: `cellMSCoreBypassDSP`, `cellMSCoreSetBypass`, `cellMSStreamGetEnvBypass`;
  - priority limits: `cellMSStreamSetPriorityBankMaxLimit` / `…Threshold` / `…Level`.

  Sony's own audio lead spoke of "balancing the SPU load of MultiStream, especially when using a lot of heavy-duty DSPs"
  ([MCV](https://www.mcvuk.com/sulpha-so-good/)).

**What it means for the PS3 port [E].**
- **The chain is serial**: one SPURS task plus its PPU producer (engine-optimal §10.7).
- **The DSP core, the ATRAC decode and the reverb share one A78**, which they cannot fit even with approximate floats
  (1.07-1.31 A78-s/s, §11).
- The only ways under 1.0 are:
  - make it cheaper: lifter work, native code;
  - make it shorter: reverb off or reduced, ATRAC decoding moved off the chain, fewer voices;
  - make it less often: a lower mix rate, which needs the game's own MultiStream configuration and is the least certain.
- Buffering and gap filling only hide jitter.
- The RPCS3 sibling reports (#10025, #10610) suggest silence may also stall game events. Keeping real time is a correctness
  requirement, not only a sound one.

---

## 5. Mapping to our ports: ranked changes

Effects are for the Poco X6. "Look/sound" says whether the player would notice. Gains are **[E]** unless marked.

### 5.1 PS4 base (`B4S-Android`)

Battle is GPU/renderer-bound at ~1600 draws a frame [M-ours]:
- 480p is no faster than 540p;
- the GPU sat idle ~13 ms a frame between submissions in the 11-25 profile;
- the renderer threads' CPU (command processor, recorder, draw prep) is the other half.

At ~28 fps a frame is 35.7 ms, and 30 fps needs 33.3 ms: **~2.4 ms is the gap**.

| # | Change | Expected X6 effect | Evidence | Effort | Risk | Look/sound |
|---|---|---|---|---|---|---|
| 1 | **Present path.** First split the presenter's 4.3 ms into scaling vs required work (format conversion, copies) with `BB_GPU_PROFILE`. Then (a) surface = internal size (960x540), so the HWC scales to the panel (Qualcomm: SurfaceFlinger rescales "with efficiency"); or (b) the presenter as one SGSR pass (BSD-3) | −1 to −3 ms GPU/frame → **+1-2.5 fps** in battle, more in GPU-bound menus | presenter 8.9 → 4.3 ms [M-ours]; SGSR 0.30-0.48 ms on flagships [V] | low (a: the app's display-resolution setting + presenter copy path) / medium (b) | low | (a) little or none: the frame is already 540p before the presenter [E]; (b) sharper than bilinear |
| 2 | **30 fps lock with pacing.** Ask the game for its own 30 fps mode (MT Framework picks 29.97 when 30 is asked, image 0x56060); keep `B4S_DELTA_LIMIT`; `ANativeWindow_setFrameRate(60, DEFAULT)` (or 30) at surface creation; present timestamps via `VK_GOOGLE_display_timing` or Swappy (AGDK; Vulkan path) | even 33.3 ms frames instead of 4/5-vsync judder at 120 Hz; less heat in light scenes (Asphalt 9: up to 70 % less power at 30 [V]) → higher sustained clocks in battle; average battle fps unchanged | Swappy/setFrameRate docs; X6 refresh during play never recorded | low-medium | low; check that the game's 30 fps mode does not change gameplay timing (it is the split-screen mode on PS3) | motion at 30 instead of up to 60 in light scenes: offer it as a setting ("30 fps stable" vs "unlocked") |
| 3 | **Sustained clocks.** (a) A/B: Game Turbo (app added, Performance), `cmd game mode performance`, an ADPF hint session (GpuComm, VkRecorder, main, rendering; target 33.3 ms) vs none; log `scaling_max_freq`, fps, temps; (b) a thermal governor: headroom every 10 s; above ~0.85 drop shadow 512 → 256 or the fps cap, restore with hysteresis | (a) if the 1.9 GHz cap lifts to 2.4: up to +25 % on CPU-bound parts [E]; (b) flatter 15-30 min sessions (Kakao: stability 75 → 96 % [M-src]) | 1.9 GHz policy cap, 1.5 GHz warm, 12.6-19 fps spread [M-ours]; QAPE mapping [V] | low (a, phone time) / medium (b) | low | (b) brief shadow changes when hot |
| 4 | **Menu render target**: the 960x540 `RenderTargetTexture_ps4.rtex` via `BB_MODS_DIR` (ready), then any other 1080p data targets the profile shows | menu ~13-15 → ~20-25 fps if the two heavy 1080p passes use it | ~36 ms of the menu's ~66 ms GPU frame is 1080p passes [M-ours] | done; phone test | low (wrong target = visual glitch) | menu background movie softer |
| 5 | **Per-draw and sync cost.** `B4S_FAST_COPY=1` A/B (ready); `TU_AUTOTUNE_ALGO=profiled` / `prefer_sysmem` / `prefer_gmem` through env.txt (Turnip reads them in-process; check the Vauzi build has them); audit zero-timeout fence polls (`vkWaitForFences(…, 0)` / `vkGetFenceStatus`) on KGSL; recorder's `yield` loop → a proper wait | 0-15 % [E]; the copy stall was ~24 % of the recorder thread [M-ours]; ARMSX3's fence fix +26 % (8 Gen 2, Turnip) [M-src] | phase3-renderer.md; Mesa docs; ARMSX3 #281 | low (env A/B) to medium | low-medium (fast copy: ordering) | none |
| 6 | **Fewer draws in battle**: one shadow cascade instead of two (find the cascade count near `mShadowMapType`/`mMapSize`); LOD/draw-distance or crowd properties of MT Framework | −1 to −3 ms per removed cascade's draws; crowd/LOD unknown but the right lever when draw-bound | Unreal's lowest tier = 512, 1 cascade [doc]; CoD shadow distance 80 → 50 [V] | medium-high (reverse-engineering properties) | medium | yes: shorter shadow distance, fewer/plainer distant soldiers |
| 7 | Pipeline warm-up check | no average gain; removes first-visit hitches | `WarmUp()`, persistent `pipeline.bin` (temp + rename), opt-in `BB_ASYNC_PIPELINES` [code]; Mesa's disk cache is off on Android (#281) | low (verify the cache path is app-private and survives; consider async on by default) | low (async skips draws while compiling: pop-in) | async: brief pop-in on first visits |
| 8 | Dynamic render resolution | ~0 in battle (480p = 540p); some in GPU-bound menus | [M-ours] | high (the game's targets are set at boot by patch) | medium | softer when low |
| 9 | FEX tuning (TSO off, x87 reduced) | ~0 in battle (game code is half a core) | FEX docs; phase3 profile | low | high (TSO off breaks MT code) | none |

### 5.2 PS3 base (`B4S-PS3`)

The CPU decides: battle CPU-only is 14-15 fps, and the audio chain must fit in one A78. The renderer then decides the menus.

| # | Change | Expected X6 effect | Evidence | Effort | Risk | Look/sound |
|---|---|---|---|---|---|---|
| 1 | **Shorten the audio chain.** Step 0: a per-plug-in profile on the PC (perf by symbol prefix: `spu_3cf4c9b0…` core, `flashatrac_*`, `mstreami3dl2_*`; and the X6 per-block cost from the session). Step 1: reverb bypass as an A/B: MultiStream's own bypass (`cellMSCoreBypassDSP`/`SetBypass`, if the lifted PPU side exposes them) or a pass-through I3DL2 entry in the lifted SPU program. Step 2: native ATRAC decoding off the chain (FFmpeg LGPL `atrac3`/`atrac3plus`, decoding ahead on another core into the buffers the plug-in reads), as RPCS3 did for its ATRAC decoder. Step 3: voice limits through MultiStream's priority bank | removes the reverb's and the decoder's share of the 1.07-1.31 A78-s/s; needed to reach the ≤ ~4.3 ms/block (≤ 80 % of a core) R33 bound | approximate floats −42 % [M-ours]; RPCS3 #15538, Citra, Vita3K, XAudio2 [doc]; the share per plug-in is **unknown**: measure first | low (profile) / low-medium (bypass) / high (native ATRAC: plug-in interface, LS layout) | bypass: low; native ATRAC: medium (the plug-in protocol); stalls if timing changes | bypass: **no room reverb**; native ATRAC: near-identical (float decoder vs Sony's) |
| 2 | **RSX backend submit model.** (a) `VK_DRAW_BATCH=1` in `GameActivity` (A/B; today every guest draw is a `vk_submit_and_wait`); (b) keep one render pass open across draws with unchanged targets/state (today: Begin/EndRenderPass per draw, LOAD/STORE); (c) 2 frames in flight (no wait at each flush; fences per batch); (d) a persistent `VkPipelineCache` (today `VK_NULL_HANDLE`); (e) audit zero-timeout fence polls | menus 5-9 fps → [E] several times faster on the CPU side of the renderer; (a) alone may be large if the menus issue hundreds of draws | [code] `rsx_vulkan_backend.c` lines 684-692, 4738-4741, 1119/1460; Qualcomm "minimize render passes"; KGSL fence stall +26 % (#281) [M-src] | (a) trivial; (b)-(c) medium-high; (d) low | (a) upstream opt-in feature: check images; (b)-(c) sync hazards with readbacks/DMA copies | none if correct |
| 3 | **The planned X6 session + placement.** Slots v2 + approximate audio floats as planned (§12). On the X6, give the audio chain an A78 of its own (the engine-optimal §5 proposal put audio on the A55s; with a ≥ 1 A78 real-time load that cannot keep real time); main + nativeFiber + slots on the other A78s, minor threads and RSX FIFO walker where measured best | pool 182 → 33-142 ms/frame [E, §11]; audio fill ≥ 98 % requires it | engine-optimal §10-11, R33; ARMSX3 #281 (audio isolated: +22 %, underruns 0) [M-src] | low (ready) | low | none |
| 4 | **Clocks.** The same A/B as PS4 #3a (Game Turbo, Game Mode Performance, an ADPF session over main, nativeFiber, slot workers and the audio thread) against the 1.19-1.9 GHz caps seen | CPU-bound: fps ∝ clock, so 1.5 → 2.4 GHz is up to +60 % on paper | [M-ours] caps; QAPE [V] | low (phone time) | low | none |
| 5 | **Game speed and the 30 fps target.** Check the PS3 build's MT Framework sMain clamp (the PS4 build's 2-frame clamp makes < 30 fps play in slow motion: 14 fps → 47 % speed); raise it as `B4S_DELTA_LIMIT` does; aim at the game's own 30 fps mode (its split-screen rate), paced with `setFrameRate` + present timestamps | playability (real-time speed), steadier frame times; no fps gain | PS4 finding [M-ours]; PS3 build [E, unverified] | low-medium (find the clamp in the PPU image) | low | jerkier at very low fps instead of slow motion |
| 6 | Remaining spin waits → futex/WFE (`ts_lock`, `WrOutMbox`, DMA repeat-poll, `Sleep(1)` back-offs) | small after the slots; matters when cores are scarce | engine-optimal §5, §9 #7; ARMSX3 WFE, RPCS3 GETLLAR detection [doc] | low | low | none |
| 7 | Elastic audio output: repeat or crossfade the last block on a miss instead of silence; a modest device-side buffer | hides occasional misses; does nothing for a sustained deficit (#5456) | RPCS3, Dolphin, PPSSPP, PCSX2 [doc] | low | low | fewer clicks; repeats audible if frequent |
| 8 | Lifter work (VMX lowering, flags/locals; SPU registers as locals, which also speeds the audio FFT loops) | main −25 %, nativeFiber −40 % [E, §9]; audio unknown | engine-optimal §2, §9 | medium-high | medium | none |
| 9 | Render resolution < 720p | uncertain: kd-11 says the game DMA-copies its framebuffer, which breaks scaling (#6023); ARMSX3's 75 % was part of the ~20 fps settings, not isolated | [doc]/[M-ours] | medium-high | medium (jaggies, broken copies) | softer |
| 10 | Mix at 24/32 kHz | ~2x cheaper DSP if MultiStream can be configured to it [E] | XAudio2 24 kHz hosting [doc]; FMOD 24 kHz [unverified] | high (game's MultiStream config; plug-ins may assume 48 k) | high | duller sound (12 kHz bandwidth at 24 k) |

### 5.3 Shared app-level items (both APKs)

- **Read and log at start:**
  - `getThermalHeadroom(0)` (NaN = unsupported);
  - `isSustainedPerformanceModeSupported()`;
  - `getExclusiveCores()`;
  - whether an ADPF session can be created;
  - the Game Mode;
  - the display refresh rate.

  Log them to the game log. One phone run then answers what HyperOS supports.
- **Re-apply thread affinity on resume:** a cpuset change resets it.
- **Keep the audio callback a ring-buffer copy.** The device buffer only needs to cover jitter (~2 device pulls).

---

## 6. What is measured and what is estimated

- **Measured by us [M-ours]:**
  - PS4: presenter 8.9 → 4.3 ms; 480p = 540p in battle; GPU work vs idle per frame; renderer thread shares; menu 1080p pass times;
    the 1.9/1.5 GHz caps and the 12.6-19 fps spread; nice −8 no gain; MAILBOX = FIFO.
  - PS3: CPU per thread, pool kernel share, the audio's real-time behaviour, approximate floats −42 %, the 1.19 GHz menu run
    (APK3), ARMSX3 ~20 fps with its settings.
  - The PS3 renderer's per-draw submit+wait, per-draw render pass and missing pipeline cache are from reading the code, not
    timings.
- **Measured by others [M-src], on other hardware:**
  - ARMSX3 #281 (8 Gen 2, Turnip): +22 % placement, +26 % fence fix, +17.6 % reservations, 31 s → 0.08 s pipelines;
  - RPCS3 PRs: SPURS limiter, Relaxed xfloat, Approximate vs Accurate;
  - yuzu NCE; Citra LLE audio ~5 fps;
  - Google/Samsung case studies (Netmarble, Lineage W, Kakao, CoD Mobile; Gameloft [V]).
- **Vendor claims [V]:** GSR 1/2 and Arm ASR timings, Qualcomm best practices, Gameloft power.
- **My estimates [E]:** every "Expected X6 effect" above except where a measurement is cited; the GSR-on-Adreno-710 cost; the
  120 Hz judder; the HyperOS support of ADPF/Game Mode; the PS3 build's step clamp; the share of reverb and ATRAC in the audio
  chain.

## 7. Suggested order of the next phone time

1. **Instrumentation run, both APKs:**
   - the §5.3 capability log;
   - `scaling_max_freq` and refresh rate during play;
   - an A/B of Game Turbo / Game Mode Performance.

   About 30 min.
2. **PS3:**
   - `VK_DRAW_BATCH=1` via env.txt at character select (5 min A/B);
   - the planned session (§12 of engine-optimal), with the per-block audio cost.
3. **PS4:**
   - rtex menu mod;
   - surface at 540 lines vs 720;
   - `B4S_FAST_COPY`;
   - `TU_AUTOTUNE_ALGO`;
   - the 30 fps pacing prototype.
4. **Offline, meanwhile:**
   - the PC per-plug-in audio profile and the reverb-bypass prototype (PS3);
   - the present-path and `setFrameRate` / present-timestamp code (PS4).
