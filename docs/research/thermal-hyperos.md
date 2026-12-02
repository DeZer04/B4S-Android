# Thermal limits on the Poco X6 under HyperOS: what a non-root app can do (2026-12-02)

Problem: in battle the X6's big cores (4x A78, 2.4 GHz) are capped at ~1.9 GHz, and later ~1.5 GHz, within one
or two minutes. The game then falls from ~28 fps (cool adb benchmark) to 15-19 fps in the app.

This note collects web evidence (with sources) and our own measurements. It ends with ranked actions. Labels:
- [M] measured by us;
- [D] official documentation (Android, Qualcomm or Xiaomi);
- [C] community, review or press (unverified);
- [R] research paper.

## 1. What we measured on the X6 [M]

- **Clocks:** the cpufreq limit of cpu4-7 steps 2.4 → 1.9 → 1.5 GHz as the phone warms (1.19 GHz seen once).
  - At the start of some runs the limit is 2.4 GHz with 30.6 °C battery temperature.
  - In battle it usually sits at 1.5-1.9 GHz.
- **HyperOS gives the app nothing to work with:**
  - `APerformanceHint` session refused ("no vendor support");
  - `AThermal_getThermalHeadroom` = NaN every time, thermal status always 0;
  - sustained performance mode unsupported;
  - game mode "standard".
- **Manifest:** already declares `appCategory="game"`, `isGame="true"` and `game_mode_config` (performance and
  battery supported, `allowGameFpsOverride="false"`).
- **Pacing:** the panel already runs at 60 Hz with the game paced to 30 (`ANativeWindow_setFrameRate`,
  `B4S_FRAME_CAP`, `VK_GOOGLE_display_timing`).
- **A confound to clear first** (RUNTIME fork, 2026-12-01): app runs D-F logged no "kept on the big cores" line.
  - The adb runs did log it, so in the app the GPU command, Vulkan recorder, main and render threads may run on the
    A55s.
  - The new build logs the `sched_setaffinity` error.
  - Part of the "thermal" gap may be placement.

## 2. How HyperOS manages heat (what is known)

- **Joyose** (`com.xiaomi.joyose`, service `SmartOpService`):
  - Xiaomi's thermal and performance service. Descriptions say it lowers CPU/GPU clocks, caps FPS and dims the
    screen as the phone heats ([ximitime [C]](https://ximitime.com/simple-ways-to-increase-benchmark-performance-on-xiaomi-devices-77577/)).
  - Users report it starting mid-game with lag that returns minutes after a relaunch
    ([sikayetvar [C]](https://www.sikayetvar.com/en/callofdutycom-us/xiaomi-15t-pro-overheats-and-lags-while-playing-call-of-duty-mobile)).
  - Game Turbo's Performance/FPS Boost toggles had no measurable effect while it ran
    ([xiaomi.eu [C]](https://www.xiaomi.eu/community/threads/nezha-os3-0-309-0-game-turbo-performance-mode-fps-boost-touch-optimization-not-working.76656/)).
  - Not documented by Xiaomi.
- **Thermal "scenes":**
  - Xiaomi kernels expose `/sys/class/thermal/thermal_message/sconfig`. MIUI changes it when it detects the camera
    or a game, with per-game profiles (e.g. a PUBG mode = 13)
    ([XDA [C]](https://forum.xda-developers.com/t/thermal-config-changer-for-pocophone-root.3886603/post-78598514)).
  - An AOSPA device tree notes that Xiaomi "switches the thermal config to no-limits (or while playing a game)"
    ([AOSPA laurel_sprout commit [C]](https://gerrit.aospa.co/plugins/gitiles/AOSPA/android_device_xiaomi_laurel_sprout/+/073e360642815211c2aa02331a65e97800a63754)).
  - So the thermal table depends on whether HyperOS recognises the foreground app as a known game. Writing the
    node needs root; reading it from adb shell is likely possible (to check).
- **Game recognition:**
  - Game Turbo adds recognised games automatically from category tags and package information. Sideloaded or new
    apps can be missed; users can add them by hand under Settings → Special features → Game Turbo → Add
    ([TechBone [C]](https://www.techbone.net/xiaomi/smartphone/add-games-or-apps-to-game-turbo)).
  - Xiaomi documents only the memory whitelist effect
    ([Mi support KA-03436 [D]](https://www.mi.com/uk/support/article/KA-03436/)).
  - No source says whether a hand-added app gets a game thermal scene.
- **Game Turbo performance mode:**
  - Guides claim it raises CPU/GPU limits
    ([drfone [C]](https://drfone.wondershare.com/android-xiaomi/how-to-use-game-turbo-on-xiaomi-redmi-poco-for-better-gaming.html)).
  - Users report no effect (xiaomi.eu above). Another reports that whitelisting an emulator did not unlock max clocks,
    and only a root governor change did (r/EmulationOnAndroid, via
    [redlib mirror [C]](https://red.127.pp.ua/r/EmulationOnAndroid/comments/1l2jw5g/used_tasker_to_toggle_cpu_governor_performance)).
  - Recent Game Turbo updates are framed as better thermal management, not higher clocks
    ([Xataka [C]](https://www.xatakandroid.com/sistema-operativo/hyperos-ahora-mucho-mejor-para-jugar-game-turbo-se-renueva-puede-hacer-moviles-xiaomi),
    [androidguias [C]](https://en.androidguias.com/The-latest-Xiaomi-Game-Turbo-update-improves-gaming-experience-and-thermal-management./)).
- **Xiaomi's own advice for hot phones:** lower the game's frame rate and graphics settings, or switch to Balanced
  ([Mi FAQ, X6 Pro [D]](https://www.mi.com/global/support/faq/details/KA-309765/),
  [Mi FAQ, 15T Pro [D]](https://www.mi.com/global/support/faq/details/KA-614150/)).
- **HyperOS 3 / Android 16 emulation regressions:**
  - Fixed for many users by a Turnip build (v25.3.0 R5)
    ([Notebookcheck [C]](https://www.notebookcheck.net/HyperOS-3-update-reportedly-hurts-game-emulation-performance-on-some-Xiaomi-devices.1185752.0.html),
    [nokiamob [C]](https://nokiamob.net/2025/12/15/xiaomi-hyperos-3-rollout-smoother-ui-but-major-headaches-for-emulation-fans/)).
  - We bundle our own Turnip (Vauzi v4.6). Its zero-timeout KGSL polls were already checked (phase3-renderer.md),
    so this regression is not ours.

## 3. Android platform levers [D]

- **GAME power mode (Android 14+):** "always set for apps with an appCategory of GAME". What it does is up to the
  OEM's Power HAL: stabilise frame rate, raise CPU clocks, temporarily reduce thermal throttling. There is no
  reference implementation ([AOSP: Performance boost for games](https://source.android.com/docs/core/perf/boost)).
  We already trigger it; whether HyperOS on the 7s Gen 2 acts on it is unknown.
- **GAME_LOADING mode:** an app sets it through `GameManager.setGameState` while loading (same page). This could
  shorten loads, and it is unused by us.
- **Performance Hint (ADPF):**
  - `createHintSession` returns null when the vendor HAL is unsupported, a normal outcome
    ([AOSP Performance Hint API](https://source.android.com/docs/core/perf/performance-hint-api),
    [/e/ framework commit](https://gitlab.e.foundation/e/os/android_frameworks_base/-/commit/83d1eda1c805c145d74f3e8197c10be6fae894f6)).
  - On Snapdragon, ADPF maps onto QAPE
    ([Qualcomm: Google ADPF and QAPE](https://docs.qualcomm.com/doc/80-PK177-134/topic/google_adpf_and_qape.html)).
    Qualcomm calls the Snapdragon 7 Gen 4 the first 7-series chip with QAPE 4.0
    ([product brief](https://www.qualcomm.com/content/dam/qcomm-martech/dm-assets/documents/Snapdragon-7-Gen-4-Mobile-Platform-Product-Brief.pdf)).
  - Our refusal on the 7s Gen 2 fits, so there is nothing more to do there.
- **Game Mode:**
  - `adb shell cmd game mode performance|battery|standard <package>` sets the mode on devices without an OEM UI.
  - OEM interventions (FPS throttling via `device_config put game_overlay ...`) apply unless the game opts out
    ([Game Mode API](https://developer.android.com/games/optimize/adpf/gamemode/gamemode-api),
    [interventions](https://developer.android.com/games/optimize/adpf/gamemode/gamemode-interventions),
    [FPS throttling](https://developer.android.com/games/optimize/adpf/gamemode/fps-throttling)).
  - We opted out of the FPS override and downscaling, which is right for a renderer that paces itself.
- **Refresh rate:** at a 30 fps cap a 120 Hz panel gains nothing
  ([Android Authority [C]](https://www.androidauthority.com/phone-refresh-rate-120hz-1086643/)); 60 vs 120 Hz was
  ~9 % battery on a Galaxy S20 Ultra (same source). We already get 60 Hz.

## 4. Device and research evidence on sustained performance

- **The chip under sustained load:**
  - The Snapdragon 7s Gen 2 holds ~81 % of peak CPU performance under sustained load
    ([Beebom [C]](https://gadgets.beebom.com/guides/snapdragon-7s-gen-2-benchmark-specs)).
  - The X6's GPU holds 98 % in 3DMark Steel Nomad Light stability
    ([UL benchmarks [C]](https://benchmarks.ul.com/hardware/phone/Xiaomi+Poco+X6+review)).
  - So on this phone **the CPU cap is the binding limit, not the GPU clock**, matching our logs.
- **The thermal budget is shared:**
  - Greedily spending the shared CPU/GPU budget lowers performance over long sessions
    ([Sahin et al., ESL 2015 [R]](https://www.bu.edu/peaclab/files/2015/05/sahin_ESL15.pdf)).
  - Throttling cost up to 34 % on a Nexus 6P
    ([arXiv 1904.09814 [R]](https://arxiv.org/pdf/1904.09814)).
  - Controlling to skin temperature gave up to 8x longer sustainable QoS
    ([arXiv 2304.06512 [R]](https://arxiv.org/pdf/2304.06512)).
  - Pixel 2: throttling starts at 40 °C skin, and by 47 °C the big cluster is below half its maximum (same source).
- **Coolers:** a fan removed throttling entirely in one GSMArena test (ROG Phone II + AeroActive Cooler; 85 %
  retained without it) ([GSMArena [C]](https://fo.gsmarena.com/asus_rog_phone_ii_ultimate_edition-review-1984p6.php)).
  Peltier claims mostly come from vendors (ASUS: 43.4 → 31.3 °C average, same fps)
  ([ROG [C]](https://rog.asus.com/us/articles/smartphones/cooling-solutions-for-gaming-phones-a-deep-dive-into-rogs-thermal-mastery/)).
- **Other emulators on 7s Gen 2 phones:** no published sustained-clock data. Community advice is a current Turnip,
  per-game profiles, 1x resolution and a frame cap
  ([r/EmulationOnAndroid on 7s Gen 2 [C]](https://redlib.ssps.io/r/EmulationOnAndroid/comments/1l6xcis/current_state_of_7s_gen_2_in_switch_emulation),
  [heldgames [C]](https://heldgames.com/guides/eden-vs-kenji-nx-vs-citron)). Nobody reports beating the HyperOS cap
  without root.

## 5. Our governor today (`runtime/b4s/perf_android.c`)

- **Off by default** (`B4S_THERMAL_GOV=1`).
- **Signal:** with no headroom (HyperOS) it reads the big cores' cpufreq limit.
  - A 10 s window at ≤1.6 GHz counts as hot: frame cap → 30, then → 25 (`B4S_GOV_MIN_FPS`).
  - Three windows at ≥2.0 GHz count as cool, and the cap steps back up.
- **It is reactive:** the cap has already dropped when it acts.
- **In battle** the game already runs its own 30 fps mode, so only the 25 step does anything.
- **What the evidence supports:** act *before* the limit falls, on a temperature proxy, and keep total power under
  the level the phone can shed.
  - Two proxies need no root: the battery temperature (`ACTION_BATTERY_CHANGED` / `EXTRA_TEMPERATURE`, any app) and
    device current (`BatteryManager.BATTERY_PROPERTY_CURRENT_NOW`, whole device, resolution varies by gauge;
    [AOSP device power](https://source.android.com/docs/core/power/device)).
  - Battery temperature lags the SoC but tracks the skin, which is what Xiaomi's tables throttle on (inferred).

## 6. Ranked actions

### App side (we can implement)

1. **Diagnose at the next phone session (adb, no root, minutes).** With the game in battle:
   - `cat /sys/class/thermal/thermal_message/sconfig`: which thermal scene HyperOS gives us;
   - `dumpsys thermalservice`: which sensor or status throttles, and the cooling devices;
   - `dumpsys game` and `dumpsys power` (GAME mode set?).

   Then `cmd game mode performance io.github.dezer04.b4s`, restart, and compare the cpufreq limit and fps. Repeat
   after adding the app to Game Turbo (user step 1). This decides whether recognition alone unlocks a better scene.
2. **Fix big-core placement in the app first.** The new build logs the `sched_setaffinity` error. Until the
   critical threads are confirmed on the A78s, fps-vs-clock comparisons are confounded.
3. **Log power, then govern on temperature.**
   - Add battery temperature and `CURRENT_NOW` × voltage (W) to the per-second perf line, so every A/B also gives
     joules per frame.
   - Then a predictive governor: cap to 25-30 fps (or step shadow/quality) once battery temperature passes a
     threshold (start ~38 °C, tune on the X6), with hysteresis, instead of waiting for the 1.5 GHz cap.
4. **Default to a sustainable frame rate.**
   - Keep 30 with pacing everywhere (done).
   - Offer a "long session" preset at 25 fps; the cut in total power keeps the limit higher for longer.
   - Never run menus or loads uncapped.
5. **Count every watt as thermal headroom.**
   - The renderer CPU, filtering and shadow savings delay the CPU cap even when the GPU is not the limit, because
     the budget is shared.
   - Check spin-waits on big cores (`B4S_RECORDER_SPIN_US`, default 20 µs): A/B 0 for power per frame.
6. **Set `GAME_LOADING`** (`GameManager.setGameState(isLoading)`) around loads: cheap, and possibly faster loads if
   the HAL honours it.
7. **Not worth more effort on this phone:** ADPF sessions (refused), sustained performance mode (unsupported), FPS
   override interventions (opted out correctly).

### User side (what to tell the user)

1. Add "B4S Sumeragi" to **Game Turbo** (Settings → Special features → Game Turbo → Add) and try the sidebar's
   Performance mode. This is unproven, so we check the clocks and `sconfig` with and without it.
2. **Don't charge while playing.** Fast charging adds heat, and no source confirms bypass charging on the X6.
3. Take the **case off**, play somewhere cool, and keep the screen brightness moderate.
4. A **clip-on cooler fan** is the one measure with evidence of delaying or removing throttling. A Peltier type
   helps most, but the strongest data is vendor-published.
5. Close heavy background apps and keep battery saver off while playing.
