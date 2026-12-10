# Graphics presets in the launcher (2026-12-06, agent PRESET, offline)

**Goal** (performance-plan.md, A1): battles at a steady 30 fps on the Snapdragon 7s Gen 2 (Poco X6, Adreno 710)
and playable on weaker phones, by choosing how much of the game's GPU work to keep. Three presets in Pengaturan,
each one bundled patch file of the game, plus Kustom (the old resolution choice) for testers.

**Status:** built into `0.1.3-dev21` (APK below). Nothing here has run on the phone yet: the Seimbang and Ringan
files have never been measured, and their look needs the owner's approval (section 6).

"Verified" = checked here (files, code, the module's tables); "inferred" = estimated from gpu-time.md's shares;
"measured" = phone logs (none yet for these files).

## 1. The presets

| Preset | File (`assets/boot/`) | What it changes | For |
|---|---|---|---|
| **Kualitas** (default for new installs) | `patches-540p-shadow512.bin` (16 writes, 470 B) | nothing new: the former default (render 960x540, 512² shadow maps, every effect) | high-end phones (Snapdragon 8 Gen 1 and up) |
| **Seimbang** | `patches-540p-shadow512-mobile.bin` (19 writes, 530 B) | Kualitas + water without its live reflection (`--no-water-reflection`) + motion blur without the reconstruction filter (`--motion-blur simple`) | the 7s Gen 2 (Poco X6) and phones like it |
| **Ringan** | `patches-480p-shadow512-mobile-max.bin` (27 writes, 677 B), **new** | Seimbang at 860x480 (480p rounded to whole 20 px motion blur tiles, with the <540p UI and movie-target fixes) + no motion blur at all (`--motion-blur off`) + no depth of field, bokeh, bloom or god rays (`--skip-filters dof,bokeh,bloom,godrays`) | weaker phones (Snapdragon 6xx class) and long sessions on a hot phone |
| **Kustom** | the "Resolusi game" choice (`AppFiles.PATCH_FILES`, unchanged) | whatever the tester picks, including the experimental scene-views slot | testers |

Every file also has krixsan's font stack canary fix and the 2D effect position fix for GUI nodes (Razz), as all
the 540p/480p files do. Shadows stay 512² in every preset (section 4).

**Update 2026-12-07:**

- A fifth preset, **Tinggi** (`patches-720p.bin`: 1280x720, the game's 2048² shadows). Its saved index is 4; it is
  listed first.
- A **Bayangan** switch that lays `patches-noshadow.bin` over any preset: no shadow maps drawn, surfaces lit.
- Both are in [shadows-60fps-720p.md](shadows-60fps-720p.md).

**Update 2026-12-07 (dev41):** Ringan and Super Ringan carry the model LOD switches of
[model-lod-patch.md](model-lod-patch.md): Ringan models and actors x0.7 (LOD switches at 7 m / 21 m), Super Ringan
models x0.5 (5 m / 15 m) and actors x0.7. 40 writes each; they save vertices, not draws. Shipped at the owner's
request before the phone A/B of model-lod-patch.md §8; the cheat module (`ee3ee720`) has the variants.
- **Menus at the render size** (`--menu-res`, [menu-resolution.md](menu-resolution.md)). Since `0.1.3-dev26` the
  four presets carry it: Kualitas 17 writes (505 B), Seimbang 20 (565 B), Ringan 28 (712 B), Tinggi 15 (463 B).
  Kustom's 540p-shadow512 and 720p entries are the same files. These presets need the module **all6c-menu**, which
  adds a variant for `0xd522b0`; with all6c that function would run under FEX.
- **Super Ringan** (`0.1.3-dev27`, saved index 5, listed after Ringan): Ringan at 640x360. It needs the module
  **all6c-sr**. Section 10 below.

**Update 2026-12-10:** two presets above Tinggi:
- **1080p** (index 7, `patches-1080p.bin`) and **2K (eksperimen)** (index 8, `patches-1440p.bin`, 2560x1440).
- Both are offered on flagship GPUs only, and B4S Lite does not list them.
- 2K presents at the game's size.
- Commands, checks, memory and the phone plan: [res-2k-2026-12-10.md](res-2k-2026-12-10.md).

**Exact writes** (image offsets, bytes; `check_patches.py` and the file itself list them):

- Kualitas: `0xc32cf2+6 0x1063e20+30` (canary), `0xdbc322+4 0xdbc32d+4 0xdbc362+8 0xdbcbeb+8 0xdbd21d+4 0xdbd227+4
  0xdbd28a+4 0xdbd294+4 0x1d8f5f+4 0x1d8f6b+4` (render size 960x540, HUD projection), `0xaea909+40` (GUI scale
  unclamp), `0x1d9604+56` (2D effect positions), `0xb48a12+4 0xb4a151+6` (shadow map size 512: constructor and
  setter).
- Seimbang: Kualitas + `0xb78952+4` (uWater mDynamicReflection setter takes false), `0xaa9cf6+1 0xab0690+7`
  (uMotionBlurFilter mReconstructBlur 0 in the constructor and the setter).
- Ringan: the same sites at 860x480 + `0xd51736+10 0xd51784+2 0xd5178f+2` (rRenderTexture mip loop fix below
  960x540) + `0xb78952+4` (water) + `0xaa9cf6+1 0xab0690+7 0xaaa3f0+1` (motion blur: no reconstruction, and its
  draw returns at the entry) + `0xa99ec0+1 0xad11f0+1 0xabcc00+1 0xad75c0+1` (DOF, bokeh, bloom, god rays: the
  draw returns at the entry; the engine's own "skip these filters" state, mobile-preset.md).

## 2. Generator commands (rebuild)

On this PC, from the repository, with the v1.02 game folder outside it and krixsan's PC port checkout (the
`--pc-repo` default; `third_party/ext/Basara-4-Sumeragi-Native-PC` after `fetch_deps.sh`):

```sh
G=F:/PS4/CUSA01159/uroot   # your own v1.02 game folder (eboot.bin); never in git
python -I tools/bbprobe/make_patches.py $G build/out/patches-540p-shadow512.bin --resolution 540p --shadow-size 512 --menu-res
python -I tools/bbprobe/make_patches.py $G build/out/patches-540p-shadow512-mobile.bin --resolution 540p --shadow-size 512 \
    --no-water-reflection --motion-blur simple --menu-res
python -I tools/bbprobe/make_patches.py $G build/out/patches-480p-shadow512-mobile-max.bin --resolution 480p --shadow-size 512 \
    --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res
python -I tools/bbprobe/make_patches.py $G build/out/patches-720p.bin --resolution 720p --menu-res     # Tinggi
bash tools/app/boottest/sync_assets.sh            # copies build/out into app/src/main/assets/boot, check_bundled.py
python -I tools/bbprobe/check_patches.py build/out/boot-linked.bin app/src/main/assets/boot/patches-*.bin \
    --module build/app-native/jniLibs/arm64-v8a/librecomp.so
```

`--menu-res` since `0.1.3-dev26` (section 1, update). Without it the commands give the files of dev21-dev25
(SHA-256 `18f4f765…`, `2aac32dd…`, `b451f284…` and Tinggi's `fca45092…`).

| File | SHA-256 (with `--menu-res`) |
|---|---|
| `patches-540p-shadow512.bin` | `c8919970215d8de10acff6a32e3a9280b93c8c3afd708854dec49555e9b579d0` |
| `patches-540p-shadow512-mobile.bin` | `8dcbd28173c7f67c8af377f0446e0ebe59306449b165899a1275de5a6393a799` |
| `patches-480p-shadow512-mobile-max.bin` | `5c5d54b638659b5c19c711a2297e3a57850ce16a6f6d44919aa81a1459b35175` |
| `patches-720p.bin` | `3705bf65750bed40c1e71ce81081d46c16701aa18d037fa21b874774511674e2` |

**Verified:**

- The Kualitas and Seimbang commands reproduce the bundled files byte for byte (so do the same switches for the
  existing `patches-540p-shadow512-mobile-max.bin` and `patches-480p.bin`): those two presets are files the APK
  already carried; only Ringan's is new.
- `sync_assets.sh` / `check_bundled.py`: Ringan's 27 writes are our bytes (48 of 221 B coincide with the
  original, longest run 3 B; no write equals the game's bytes). 19 bundled files, 30,652 B.
- `check_patches.py` (new, below): all 17 bundled files pass the loader's checks, and every module function they
  touch runs natively.

## 3. Checks: the loader and the recompiled code (`tools/bbprobe/check_patches.py`)

**Loader** (runtime/b4s/loader.c `apply_patches`, mirrored): G3PATCH2, base 0x400000, each write 1-4096 bytes
inside a segment of `boot-linked.bin`, no write over a relocation unless it is a whole pointer slot into the
image, no trailing bytes. Ringan: OK. A synthetic write over a RELATIVE slot fails as the loader would ("overlaps
a relocation").

**Module** (librecomp.so all6c, `b4s_recomp_src`/`b4s_recomp_variants`): the bridge picks, per patched function,
the original or a lifted variant whose FNV-1a matches the patched image (recomp-bridge.md, "Patched variants").

- The danger: a write into a function that has **no variants**. The bridge then leaves its entry alone, but
  other native code still calls the unpatched lift, so the patch silently does not apply there.
- A new combination of existing switches is safe when each function it touches gets the same bytes as in one of
  the files the module was lifted with. The module holds 67 variants at 26 offsets, made from every
  `build/out/patches-*.bin` of 12-02. all6c-menu (dev26) holds 68 at 27: the same set plus `0xd522b0` from the
  `--menu-res` files ([menu-resolution.md](menu-resolution.md) §6).
- Result:

| File | Module functions touched | Native (by a variant) | Under FEX | Without variants |
|---|---|---|---|---|
| Kualitas | 9 | 9 | 0 | 0 |
| Seimbang | 12 | 12 | 0 | 0 |
| Ringan | 18 | 18 | 0 | 0 |

- On the phone the same shows in game.log as `recomp: 67 patched variants for 26 offsets: N use a variant, M the
  original, 0 match none (FEX)` with N = 10 / 13 / 19 (the files' functions + the loader's frame-step limit at
  0x56060), and `0 without a matching variant` in the entries line.
- Synthetic tests: 256² shadows would put the shadow constructor and setter (0xb487f0, 0xb4a140) under FEX
  (right, just not native); a changed byte in a function without variants is reported as a failure.

## 4. What was left out, and why

- **256² shadow maps.** make_patches offers 2048, 1024 and 512 only. Adding 256 is one word in its choices, but:
  - The 512² casters cost ~2.5 ms, and most of it is not per pixel: 2048² cost ~11 ms, 16x the pixels for
    4.4x the time. That puts ~0.6 ms in the pixels, so 256² would save ~0.4 ms (inferred).
  - It makes the known black-ground bias problem of small maps worse (shadow-512-black-ground.md: the story
    events' bias is tuned for 2048 texels; at 256 it is 1/8 texel).
  - Its two patched functions would run under FEX (section 3).
- **432p.** krixsan's table has 360p, 480p, 540p and up. 432p would be a new size (780x440 after tile
  rounding). Its resolution functions would match no variant (under FEX; resolution setup, not per frame), and
  `AppFiles.gameRenderSize` would need it. 480p is the supported step. 360p exists but is too soft for a 6.7"
  screen. (2026-12-07: 360p is now Super Ringan, for weak phones only; section 10.)
- **SSAO off** (`--skip-filters ssao`): medium risk (a stale AO input may darken the shading,
  mobile-preset.md), not phone-tested. Not in any preset.
- **Outline** (`--skip-filters outline`): changes the art style (character edges).
- **Shadow bias fix** (`-biasfix`): untested and unrelated to speed. Kualitas keeps today's look, with the
  512² black ground on a flooded story stage.

## 5. The launcher

**Pengaturan > Grafis > "Preset grafis":**

- The row shows the preset, its line and, when the GPU's name suggests one, "Disarankan untuk HP ini (<GPU>):
  <preset>".
- The sheet lists the four presets, each with its line, the suggested one marked "(disarankan untuk HP ini)",
  under "Berlaku saat game dimulai berikutnya…".
- With a game still running in the background, choosing another preset asks to close it
  (`settingChangedNeedsRestart`, as for the GPU driver).
- "Resolusi game" shows only under Kustom.

**Code:**

- `AppFiles`:
  - `PRESET_*` tables, `presetChoice` (saved, `"preset"`), `presetFromEnv`, `preset`, `recommendedPreset`;
  - `patchName` (the file in force; `patchFile` and `gameRenderSize` use it), `presetDescription` (logs);
  - `installPatchFile`.
- `SettingsPage.presetChoice`; `Sheet.option(label, about, selected, run)` (a line under each choice).
- `GameActivity`:
  - calls `installPatchFile` before the menu target and the display size are worked out;
  - its device line (game.log) ends with `graphics preset: <name> (<file>)[ from env.txt B4S_PRESET]`.
- `DeviceInfo.report` (device.txt) has the same line.

**Behaviour:**

- **Upgrades:** an install from before the presets has no `"preset"`. A saved resolution choice other than the
  default then stays in force as Kustom; the default one (index 0, the same file) is Kualitas. Nobody's look
  changes on update.
- **New installs:** Kualitas.
- **Suggestion** (a hint, never applied by itself; by the Adreno's model number from the GLES name the
  launcher already keeps):
  - below 630 (Snapdragon 6xx class): Ringan;
  - below 730: Seimbang (the 710 of the X6 needs it for 30 fps);
  - 730 and up (8 Gen 1 and newer), other GPUs, unknown: none.
  - Only the 710 has data behind it.
- **Missing file:** the launcher copies the APK's boot files in the background after an update, and an
  autostart does not wait. So the game's process copies the preset's file itself when `boot/` lacks it
  (`installPatchFile`). Without that, the first start with the new Ringan file could run unpatched at 1080p.
- **No native change:** the native code is HEAD's (libmain md5 `f27906ad…`).

**env.txt override (tests without the screen).** `B4S_PRESET=kualitas|seimbang|ringan|kustom` in
`/sdcard/B4S/env.txt` wins over the saved preset, like every env.txt line:

- The app reads it when the game starts.
- The Pengaturan row then also says "env.txt (B4S_PRESET) memakai …".
- `battle_bench.sh` writes its KEY=VALUE arguments into env.txt, so the bench needs no change to pick a preset.
- The file stays after the run: clear env.txt (Pengaturan > Opsi Pengujian) before playing normally.
- The old way, `PATCH=<file>` into the scene-views slot, still works for one-off files under Kustom.

## 6. Expected savings (inferred from gpu-time.md §1, at ~36.5 ms of GPU per battle frame on the X6)

| Preset | Removed | Expected | Frame |
|---|---|---|---|
| Kualitas | - | 0 | ~36.5 ms, 26.6-27.7 fps (measured, dev19/20) |
| Seimbang | water reflection: 480x270 scene + depth passes, 2.7 ms (7.4 %), and its draws on the CPU; motion blur tile max 48x27, 1.6 ms (4.3 %); probably the 480x270 colour pass, 0.2 ms | **−4 to −4.5 ms** | ~32 ms: 30 fps with ~1 ms to spare |
| Ringan | Seimbang + motion blur's full-screen pass (−0.5 to −1 ms) + DOF/bokeh/bloom/god rays (−1 to −4 ms; their passes are not yet assigned to the profile rows) + 860x480 (−20 % pixels: −2 to −3.5 ms of the scene and post passes) | **−8 to −13 ms** | ~24-28 ms: 30 fps with headroom on the X6; for weaker GPUs |

**Caveats:**

- The water patch is not proven to remove the 480x270 pass (uMirror is the other planar reflection class,
  mobile-preset.md). If the pass stays, Seimbang saves ~1.6 ms only. The `BB_GPU_PROFILE=2` arm below settles it.
- 480p measured no faster than 540p on 11-25, but the phone was CPU-bound then (13 ms of GPU idle per frame).
  Today's battle is GPU-bound, so pixels count again (inferred).
- Ringan does not lower the draw count much beyond Seimbang's reflection draws. On phones limited by the CPU
  (PM4 translation, ~15 µs per draw), track C matters more than this preset.

## 7. Phone checks (for the main session; no taps needed)

**Setup:**

- Install `build/apk-test/b4s-0.1.3-dev21.apk`.
- Close the other apps, Do Not Disturb on, Kunci 30 FPS as usual.
- One session, 120 s of battle each.
- The bench writes env.txt, so the saved preset does not matter.

```sh
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh pr-kualitas 120 B4S_PRESET=kualitas
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh pr-seimbang 120 B4S_PRESET=seimbang
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh pr-ringan 120 B4S_PRESET=ringan
# again in reverse (heat / order effect): pr-ringan-2, pr-seimbang-2, pr-kualitas-2
# optional, per-pass GPU time (not fps): pr-seimbang-prof 120 B4S_PRESET=seimbang BB_GPU_PROFILE=2
#   and pr-kualitas-prof 120 B4S_PRESET=kualitas BB_GPU_PROFILE=2
```

**Per run, in `build/phone-logs/<label>/`:**

- **game.log:**
  - the device line ends with `graphics preset: Seimbang (patches-540p-shadow512-mobile.bin) from env.txt
    B4S_PRESET`;
  - `Patches: 16 writes, 190 bytes` / `19 writes, 202 bytes` / `27 writes, 221 bytes from
    …/patches-480p-shadow512-mobile-max.bin`;
  - `recomp: … 10 / 13 / 19 use a variant, …, 0 match none (FEX)`.
- **The bench's summary lines:** fps, lowest, samples under 18, draws/frame, big-core cap, board temperature,
  `sysstat-summary.txt`. Seimbang should show fewer draws per frame than Kualitas (the reflection's draws).
- **Screenshots for the owner's look check:**
  - `prep.png` (the battle preparation screen: grass, ground shadows, sky; new in battle_bench.sh) and
    `battle.png` (the end of the measurement).
  - Seimbang: water shows its static environment map. Motion blur differences hardly show in a still.
  - Ringan:
    - softer image;
    - no glow around light sources (bloom) and no background blur (depth of field) on the preparation screen;
    - the HUD in place: names, HP bars, the menu highlights (2D effect fix);
    - no blurred band at the right edge in motion;
    - no black or frozen frame where motion blur used to be.
- **The prof arms:** the 480x270 `1249a401` pass and the 48x27 A2B10G10R10 pass must be gone with Seimbang
  (mobile-preset.md, "Phone A/B").

**Decisions** (performance-plan.md rules):

- **Seimbang becomes the suggestion on the 7s Gen 2 for 0.1.3** if it holds ≥ 29.5 fps with the lowest ≥ 25 in
  both rounds and the owner approves the look. The launcher already says "Disarankan" for Adreno <730; Kualitas
  stays the default.
- **Ringan:** it should hold 30 on the X6 with the most headroom. Its real target, a Snapdragon 6xx phone at
  ≥ 25 fps, needs such a phone (track E).
- **If the owner rejects a look**, swap a switch and rebuild the one file:
  - `--motion-blur simple` instead of `off` for Ringan;
  - drop `bloom` from `--skip-filters`.
  - Re-run section 2's commands and `check_patches.py`. A new combination of existing switches stays native as
    long as every function gets bytes some lifted file had; anything else needs a module rebuild with the new
    file in `PATCHES`.

## 8. Not verified

- Every frame-rate and GPU number above (no phone runs).
- That `--no-water-reflection` removes the 480x270 pass.
- That motion blur `off` and the four skipped filters leave no stale target on the screen.
- The look of Seimbang and Ringan.
- The Adreno thresholds of the suggestion, except the 710.

## 9. Files

- **Changed:**
  - `app/src/main/java/io/github/dezer04/b4s/{AppFiles,SettingsPage,Sheet,GameActivity,DeviceInfo}.java`;
  - `tools/phone/battle_bench.sh` (prep.png, B4S_PRESET note);
  - `tools/bbprobe/make_patches.py` (docstring);
  - `docs/DEVELOPMENT.md` (B4S_PRESET, boot files row).
- **New:**
  - `app/src/main/assets/boot/patches-480p-shadow512-mobile-max.bin`;
  - `tools/bbprobe/check_patches.py`;
  - this file.
- **APK:** `build/apk-test/b4s-0.1.3-dev21.apk` (0.1.3-dev21, code 32), SHA-256
  `3e1b2012aa8d9a6b7793413a124bd7405271c8c286d93fa277c155f36be6c062`.
  - libmain.so md5 `f27906ad21a3885ad55356dfcfec5c50` (HEAD's native code, the gpu2 build);
  - librecomp.so all6c md5 `b3ae278c65d16d1e3a58b8da6bed3b52`.

## Phone results (2026-12-06, dev21, Poco X6, Osaka, apps closed)

| Run | fps | lowest | < 18 fps | GPU command thread in battle |
|---|---|---|---|---|
| pr-kualitas | 27.5 | 17.2 | 1 of 154 | 16.1-16.3 µs/draw × 1,564 draws, idle 2-7 % in the fast intervals |
| pr-seimbang | 22.9 | 5.2 | 29 of 160 (a slow phase) | 18.1-19.1 µs/draw × 1,546 draws, idle 5-6 % in the fast intervals |

- **Correction (agent DECODE, docs/research/gpu-thread-cost.md §3):** pr-seimbang is not comparable: input reached
  the game during the run (battle.png shows a 325-hit combo and the "water level fell" event; draws 602-2,158), while
  Kualitas stood still. Seimbang's 18-19 µs/draw comes from a lower clock (1,900 MHz), not more work per draw. Rerun
  both at the still start with `BB_GPU_PROFILE=2`.
- **The battle was CPU-bound on the GPU command thread in these runs, not GPU-bound:** it idles only 2-7 % in
  the fast intervals (25-28 ms of decode per frame). Cutting GPU work (Seimbang) cannot lift the fps while that
  holds; the fast-interval fps was 27.2 (Seimbang) against 28.3 (Kualitas).
- The water reflection patch is correct (setter 0xb78940 ran natively), but Osaka's water reflection is probably not the
  480x270 pass (gpu-thread-cost.md §3): count ~0 ms for it until a profile shows otherwise.
- Ringan was not measured: the owner used the phone during the run (the app was paused at start), not a crash.
- Not yet checked: how Seimbang and Ringan look.


## 10. Super Ringan: 360p for weak phones (2026-12-07, agent SUPERRINGAN, offline)

**What it is.** Ringan's switches at **640x360**. That means mobile-max (no water reflection, no motion blur, no DOF,
bokeh, bloom or god rays), `--menu-res`, 512² shadows (the smallest size make_patches offers) and the font canary fix.
It is for Snapdragon 7xx (732G, Adreno 618) and Helio G99 (Mali-G57 MC2) class phones. Nothing else changes.

- **Launcher:** saved index 5, listed after Ringan; `B4S_PRESET=superringan` in env.txt.
- **Bayangan Mati** lays `patches-noshadow.bin` over it, as over every preset.

**File:** `patches-360p-shadow512-mobile-max.bin`, 28 writes, 712 B, SHA-256
`c4288ac7e0c07fb678f6bb7cd602bae30438cb046f7d4cfa1b13fe5214f84352`. It differs from Ringan's file only in the eight
render-size writes, which carry 640/360 instead of 860/480.

```sh
python -I tools/bbprobe/make_patches.py $G build/out/patches-360p-shadow512-mobile-max.bin --resolution 360p --shadow-size 512 \
    --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res
```

**Why 360p and not 432p** (verified in the code):

- **360p is one of krixsan's own sizes.** 640x360 is whole 20 px motion blur tiles (32x18) and exactly 16:9.
- **The same fixes as Ringan apply, all computed at run time:**
  - the GUI scale unclamp (proportional to the screen rect);
  - the HUD projection clamp (names and HP bars in 1920x1080 design space, scaled once by cGUI);
  - the 2D effect fix (node / (W/1280, H/720));
  - the rRenderTexture mip-loop fix, keyed on `w < 960 or h < 540`. krixsan's comment names 360p.
  - `--menu-res` sizes the menu scene texture from the screen.
  - The launcher's menu movie target becomes 640x360 (`gameRenderSize`).
- **No written 360p-specific layout problem.** The docs list none, and every position fix above is computed from the
  screen, not from a 480p constant.
- **432p would be worse.** It is not in krixsan's table. Rounding to tiles makes it 780x440, which is not 16:9
  (1.773). It would also need a new make_patches entry.
- **Same scaling as Ringan for full-HD render targets.** The 1920x1080 rtex targets get the same treatment as at
  480p: the fix stops the halving of mips=1 textures, and the menu movie target is set directly.

**Module all6c-sr** (needed: with all6c-menu, `0xdbc2e0`, `0xdbcad0` and `0xdbd080` matched no variant and ran under
FEX):

- **What they are:** sRender initialisation, run once at start. `0xdbd080` (sRender init) calls `0xdbc2e0`, which
  calls `0xdbcad0`. The calls are direct, and no pointers or relocations reach these functions. None runs per frame.
- **Lift and build:** done as [menu-resolution.md](menu-resolution.md) §6, in `~/ag/superringan` on rn4qsla, under the
  measure and build locks.
  - The lift is all6c's command with menu-resolution's four `-menu` files and this file added to `--patches`.
  - The build is src8's `build_module.sh` with `EXCLUDE="0xdbec30 0xdbed20"`, reusing all6c's objects. `RECOMP_INC`
    must be the normalised include path, or flags.txt differs and everything recompiles.
- **Result against all6c:** the 177 chunks are byte-identical. There are 71 variants (all6c-menu has 68). The new
  ones are `g_dbc2e0_pbdfb7559`, `g_dbcad0_p538f4a1f` and `g_dbd080_p4e8889bd`, labelled with this file.
- **Symbols:** 51,420 functions, every all6c symbol with all6c's size. 72 objects were compiled (`table.c` and the
  variant files), with 0 warnings.
- **`librecomp.so`:** 111,577,600 B, md5 `676542ab53db2c665e2d6f15f8b76ad5`, SHA-256
  `a34e04d5de0ca6fee35c2df28e1d6d96b47d98a5be1777d556c4b9a8169b25e1`. The local copy is
  `build/recomp/all6c-sr/recomp.so`.

**Checks** (`check_patches.py --module` with all6c-sr):

- All 21 bundled files pass, and so do all 18 of them with the noshadow layer (Python mirror of `layerPatches`).
- Super Ringan: 18 functions native, only `0xc328e0` (the canary cave) under FEX, the same as Ringan.
- Super Ringan with the noshadow layer: 42 writes, 18 native, the same one FEX function.
- `check_bundled.py`: 57 B coincide with the original, longest run 3.

**APK:** `build/apk-test/b4s-0.1.3-dev27.apk` (code 48), SHA-256
`f17145434df9f9940f6cb8a04d36767d9d5c9dd6139c2766e4708c28734dd287`. It holds libmain md5 `1b190141…` (dev25/26) and
all6c-sr.

**Expected GPU saving (inferred, not measured).** The source is the Ringan profile `20261207-d24-ringan` (Poco X6,
Osaka, 1,208 draws): 33.4 ms a frame with 11.1 ms idle, so 22.3 ms of GPU busy.

- **What scales with the pixels:**
  - the 860x480 scene passes with depth: 12.5 ms, 962 draws, partly geometry-bound;
  - the full-screen 860x480 passes: 7.0 ms;
  - the 430x240 and 215x120 passes: 0.3 ms;
  - the presenter's post process: 0.6 ms.
- **What does not:** the 512² shadow passes (1.75 ms) and the uploads.
- **Estimate:** 360p has 56 % of 480p's pixels. Counting 55-80 % of the scene passes and 85-100 % of the full-screen
  passes as pixel-bound gives **−6 to −8 ms, about −25 to −35 %** (~14.5-16.5 ms busy on the X6).
- **With Bayangan Mati** as well: about **−34 to −43 %**. That takes out the 1.75 ms shadow passes and 118 draws a
  frame from the GPU command thread.
- **Not reached by resolution alone:** the ~40 % target needs Bayangan Mati too. A weaker GPU (Adreno 618, Mali-G57
  MC2) may be more fill-bound, so it could gain a larger share (unverified).
- **CPU-bound phones gain little.** A phone limited by the CPU (PM4 translation, or everything under FEX as in the
  Helio G99 report) gains little from any preset.

**What to check on screen** (owner and testers):

- **HUD:** in place, at the screen corners, with the right size.
- **Enemy names and HP bars:** over their owners.
- **Lock-on marker:** on its target.
- **2D effects:** menu cursor glows and highlights (pause menu, sub-menus, popups) on their items.
- **Menu background:** the 3D nebula and brush strokes fill the screen (not a quarter, not offset).
- **Menu movie:** the character-select background movie fills its area.
- **Text:** names, dialogue and menus are readable, though softer than Ringan. Try Penajam gambar (GSR) on.
- **Story stages:** no black or frozen frames, and the 512² ground known from Ringan.

## 11. Water: a quarter-screen reflection instead of none (2026-12-08, 1.0)

**Problem.** Testers saw black water in water stages on Seimbang and lighter ("mode hemat malah tampil hitam"), and
on Kualitas once dev48 gave it `--no-water-reflection` too. The code says why: with uWater+0x2b5 false, the
water draws (`0xb7d40b`, `0xb7e370`, ...) take the texture at uWater+0x58 instead of the reflection map
(`0xb7d4a0`), and `0xb7aef7` skips the reflection pass only when +0x58 and +0x3a8 are empty too. Stages that turn
the live reflection on leave +0x58 empty, so their water has no static map to fall back to.

**Change.** `make_patches.py --water-reflection-quarter`: the reflection stays on, at a quarter of the screen.
uWater's mode (+0x2c4) picks the target size where the targets are made: 1 half (the constructor's default),
0 quarter (uBasaraWater's default), else full. The three readers get their `cmp mode,1; jne` replaced by a
jump to the quarter branch:

| Site | Function | Bytes |
|---|---|---|
| `0xb7898b` | mDynamicReflection setter (0xb78940) | `e9 a0 00 00 00 0f 1f 40 00` |
| `0xb78c8f` | target re-creation (0xb78c20) | `e9 a6 00 00 00 0f 1f 40 00` |
| `0xb794a8` | mResolution setter (0xb79470) | `eb 12 0f 1f 00` |

The stored mode stays, so the getter (0xb79460) still answers what the stage set.

**Files.** Seimbang, Ringan, Super Ringan and Ultra Ringan: the setter write (`0xb78952`) is swapped for these three,
every other write byte for byte as before (Seimbang is also exactly the command below). Kualitas is back to
`patches-540p-shadow512.bin` (half-screen reflection, as before dev48); `patches-540p-shadow512-staticwater.bin` is gone.

```sh
python -I tools/bbprobe/make_patches.py $G build/out/patches-540p-shadow512-mobile.bin --resolution 540p --shadow-size 512 \
    --water-reflection-quarter --motion-blur simple --menu-res
```

**Module.** check_patches: 0xb78940 runs under FEX, as before (no variant matches). 0xb78c20 and 0xb79470 have no
variant, but the module has no direct B/BL to their lifts, so every call runs the patch under FEX (the
menu-resolution.md case; the check fails by rule until a module is lifted with these files). All three run when
a stage loads, not per frame.

**Cost (inferred, not measured).** The reflection target has a quarter of the half-screen pixels (240x135 at 540p).
The second scene pass's draws stay on the CPU: water stages cost more than with the black water, and less than
Kualitas.

**Not verified.** How the quarter-screen reflection looks, and the fps in a water stage on a phone.
