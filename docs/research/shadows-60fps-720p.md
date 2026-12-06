# Shadows off, a 60 fps limit and the Tinggi (720p) preset (2026-12-07, agent SHADOW, offline)

Three launcher options:

- **Bayangan: Aktif / Mati** (Pengaturan › Grafis). Off is a game-side patch: the game stops drawing shadows,
  and every surface is lit.
- **Batas FPS: 30 / 60 (eksperimental)** (Pengaturan › Performa).
- **Tinggi**, a 720p preset above Kualitas (Pengaturan › Grafis › Preset grafis).

Nothing here has run on a phone. Section 5 lists the runs, section 6 the screenshots for the owner.

"Verified" means read in the v1.02 image (`build/out/boot-linked.bin`, capstone, the module's function table), in
our code or in a phone log. "Inferred" means not checked to the end. "Measured" means phone logs.

## Summary

- **Shadows off.** Twelve pointer writes into the six shadow-class vtables, and no code.
  - Each shadow unit's draw becomes cUnit's empty draw, so no caster pass runs.
  - Its "light kind" becomes cUnit's "not a light", so no receiver finds a shadow. They take the game's own
    no-shadow path, the one a scene without shadow units uses: no shadow technique, and the renderer's default
    texture in the shadow slot.
  - Expected at Osaka (Kualitas): **−118 draws a frame of ~1,590 (−7.4 %)**. That is about −1.9 ms on the GPU
    command thread, the battle's limit (inferred). The 512² shadow pass costs 1.6-2.2 ms of GPU (measured), and
    all of it goes.
  - The file is `patches-noshadow.bin`. The launcher lays it over any preset's file.
  - `check_patches.py --module`: the layer runs only native code and adds no FEX function to any bundled file.
- **Batas FPS 60.** It sets `B4S_FRAME_CAP=60`, plus `B4S_FRAME_RATE=60` when the panel has a mode 60 divides.
  - **The battle itself is in the game's 60 fps mode** (measured on the bench route, below). So on a phone that
    keeps up, 60 lifts the battle above 30. The X6 stays at its 22-28 fps.
  - The battle preparation and 出陣 screens stay at 29.97: that is the game's own choice there.
  - It never sets `B4S_FPS30`. The frame-step limit stays 6 frames: 100 ms at 60, 200 ms at 30.
  - New default: 30.
- **Tinggi** is `patches-720p.bin`: 1280x720, the game's own 2048² shadows, every effect.
  - It is the file the Kustom "720p" choice already used. make_patches regenerates it byte for byte, and its
    functions run natively.
  - 720p is already whole 20 px motion blur tiles (64x36). The 2D effect position fix applies, and 720p needs it.
  - No native code changed. The APK is the dev24 libmain with the new launcher (section 8).

## 1. Bayangan: Aktif / Mati

### 1.1 How the game draws and uses shadows (v1.02, verified)

**Classes.** Six shadow classes share one base (property lists and vtables in shadow-512-black-ground.md):

| Class | vtable |
|---|---|
| uShadow (abstract) | 0x13d6ab0 |
| uLightSpaceShadow | 0x13d6bd0 |
| uStableShadow | 0x13d6cf0 |
| uUniformShadow | 0x13d6e10 |
| uSpotShadow | 0x13d6f30 |
| uPointShadow | 0x13d7050 |

**Casters: one entry, the unit's draw (vtable +0x60, `0xb4af20`, shared by all six).**

- `0xb4af20` returns unless the draw context is in the scene pass and the shadow is not on standby:
  - the scene pass is cDraw +0x260 bit 48, pass flag 1, pushed by `0xa67820` (`cDraw::pushPass`, word +0x266);
  - standby is mStandBy +0xb0.
- It then calls `0xb4af70`, which writes the "more than one shadow in a group" constant from `0xdd4850`.
- Then it tail-calls the class draw (+0xc8), for example `0xb502d0` for uLightSpaceShadow. The class draw:
  - skips everything without a map (+0x40) or with mDrawEnable (+0xb3) off;
  - otherwise runs `0xb4b0d0`, the "ShadowCast" setup. That pushes the shadow-cast pass through +0xf0 = `0xb4b740`
    (pass 8 for group 0, 0x200 for group 1), and the casters draw into the map;
  - then runs `0xb4dab0`, the deferred shadow, when the scene uses it.
- Spot and point shadows also copy their map caches there (`0xb5a3d0`, `0xb5cf20`).
- **Nothing else reaches +0xc8.** Every `call/jmp [reg+0xc8]` in the image was listed, the register forms too; in
  the shadow code only `0xb4af20` makes one. `0xb4b0d0` is called only from the six class draws.

**Receivers: only through the light list's kind-4 range.**

- The light list (the object at global `0x1521ee8`, sorted in `0xdd1120`) asks each registered unit its kind
  through vtable +0x90. Every caller presets kind 9 and sub 0 first, at its five call sites:
  `0xdd0a5d`, `0xdd0be4`, `0xdd0c3e`, `0xdd11f7`, `0xdd1350`.
- It sorts the units by kind and keeps one range per kind at +0x38 + 8·kind, as (start, count), for kinds 0-9.
- Shadows answer kind 4 (`0xfed850`: `mov [rsi],4; mov [rdx],0; ret`), so their range is +0x58/+0x5c.
- Every reader of that range:
  - `0xdd44b0`: one shadow for a model. Called from `0xa7a8d0` (forward models) and from the water (`0xb7fd60`).
  - `0xdd4520`: several shadows for a model (`0xa7a8d0`).
  - `0xdd4850`: shadow counts per group. Called only from the shadow's own draw (`0xb4af70`).
  - `0xdd48b0`: the shadow mapped to a deferred light (`0xbe7350`).
  - A scan of the module's 51,345 functions (all under 20 KB) for code that reads +0x58, +0x5c and +0x20 together
    with +0x179 finds `0xdd44b0`, `0xdd4520` and `0xdd4850` and nothing else. `0xdd48b0` has no +0x179 test; it
    was found from its caller.
- **Found:** `0xb4c180` or `0xb4d0d0` write the receiver constants (vtable +0x108) and bind the map.
- **Not found:**
  - Model (`0xa7ade5`): `0xa634b0(cDraw, 0)` and sRender's default texture (+0x6a40) in the shadow slot +0x6d98,
    the no-shadow technique. This is what a scene without shadow units (title, menus) does.
  - Water: its shadow pass is skipped (slot +0x3b38 empty, `0xb7ff2f`).
  - Deferred light: its no-shadow path (`0xbe7646`).

### 1.2 The switch: `make_patches.py --no-shadows`

For each of the six vtables, two whole RELATIVE pointer slots are rewritten. Both new targets are cUnit's own
defaults:

| Slot | was | now |
|---|---|---|
| +0x60, the unit's draw | `0xb4af20` | `0xf17d10`: `ret`, cUnit's draw, the +0x60 of 97 vtables |
| +0x90, the light kind | `0xfed850` (kind 4) | `0xa709f0`: `mov [rsi],9; mov [rdx],0; ret`, the default of 549 of 595 unit vtables (1,043 slots) |

How make_patches finds them:

- the draw by its code (`SHADOW_UNIT_DRAW_PAT`, one site);
- the vtables as the eboot's RELATIVE relocations that point at it (exactly six);
- their kind function, checked as "kind 4";
- the defaults: the most-referenced "kind 9" function, and the most common `ret` at +0x60 among the vtables that
  use it.

It reports: `no shadows (6 vtables from 0x13d6ab0: unit draw 0xb4af20 -> 0xf17d10, light kind 0xfed850 -> 0xa709f0)`.

**Why this switch and not another (verified paths):**

| Alternative | What it leaves |
|---|---|
| mDrawEnable (+0xb3) off | Casters are skipped, but receivers still find the shadow and bind `mDrawEnable ? map : NULL` (`0xb4c942`, `0xb4d67f`). The shadow technique then samples a null texture: on our renderer a zero R32F, i.e. occluder at depth 0, a dark ground risk. It also needs a code patch: the setter or constructor is a module function without a variant. |
| mStandBy (+0xb0) on | The same receiver problem (maps freed, NULL bound), and a code patch as well. |
| Light's cast flag (mMappedToLight +0x179) | Only hides a shadow from the generic lookups. Light-mapped lookups (`0xdd48b0`) still find it, and the casters still draw. |
| Unit draw only (+0x60) | Receivers sample maps nobody draws: stale or zero contents. |
| Light kind only (+0x90) | Surfaces are lit, but every caster is still drawn: nothing saved. |

**Why it is safe:**

- The result is the engine's own state for a scene without shadow units. Every consumer of shadows takes its
  "none found" branch (section 1.1).
- Shadow units otherwise live on: they move, keep their properties and are freed normally. In the light list
  they sort as kind 9, the bucket every non-light unit falls into.
- **Data only.**
  - The six vtables sit in the RW PT_LOAD segment 0x12c0000.
  - Each write is a whole kind-0 relocation slot. The loader rebases it (`apply_patches`), and check_patches checks
    exactly that.
  - The recompiled code reads vtables from guest memory at run time: the lifter emits loads of rip-relative and
    other data and folds nothing (`tools/recomp/lifter/emit.py` `ea`/`ld`). So FEX and native code see the same
    slots.
  - `0xf17d10` and `0xa709f0` are both functions of the all6c module, so their calls stay native.
- **Not touched:** uProjectionShadow, uShadowSimple, uAmbientShadow and the shadow regions. They are other classes
  (kind ≠ 4, other draws). If a scene uses them (projected or blob character shadows), they stay (inferred).
- **Not verified on a phone:** scenes in deferred shadow mode (mDeferredShadow +0x17a, and cDraw +0x310 flag 4).
  - There models skip the forward lookup (`0xa7aab7`), and the shadow's own draw renders the shadow (`0xb4dab0`,
    technique set 6), which no longer runs.
  - If such a scene samples that result from a buffer drawn elsewhere, the buffer keeps its cleared value.
  - mDeferredShadow is 0 by default (constructor `0xb48a31`). The story-stage check (section 6) covers it.

### 1.3 The layer: `patches-noshadow.bin`, laid over the preset by the launcher

**Command:**

```sh
G=F:/PS4/CUSA01159/uroot   # your own v1.02 game folder; never in git
python -I tools/bbprobe/make_patches.py $G build/out/patches-noshadow.bin --no-canary --shadow-size 512 --no-shadows
```

The result: 14 writes, 106 B, SHA-256 `e0cdbd59559ba9e54fad2b8b90d589234ec0fc0584779b06408538efb12b7a62`.

- Twelve of them are the vtable slots.
- The other two are the shadow map size 512 (constructor `0xb48a12`, setter `0xb4a151`). The maps are still
  created though never drawn, so they stay at 512².
- Under Tinggi that means 1/16 of the 2048² memory. Inferred: tens of MB with two stacked cascades, depth and blur
  targets.

**Why a layer and not a variant per preset:**

- The loader takes one `--patches` file (`runtime/b4s/loader.c`).
- The launcher therefore writes one file at each start: the preset's file (or Kustom's choice), then the layer.
  - It goes to `files/patches/<preset file>+noshadow.bin` in the app's own files.
  - The code is `AppFiles.installPatchFile` → `layerPatches`.
- The loader applies writes in order, so the layer's 512 wins over a preset's 1024.
- It works for every preset, Kustom and future ones, and needs no native change.
- The layer's twelve slot writes touch no function. Its two size writes give the constructor and setter the
  512 variant bytes the module already has. So a layered file is native wherever its base is (checked below).

**Checks:**

| Check | Result |
|---|---|
| `check_patches.py build/out/boot-linked.bin <file> --module build/app-native/jniLibs/arm64-v8a/librecomp.so` on the layer alone | `14 writes, 106 B, base 0x400000; module: 2 functions native: OK` (the shadow constructor and setter, 512 variants) |
| The same on each of the 18 bundled files plus the layer, and on the layer alone over "no patch" | all OK; loader checks pass (whole pointer slots into the image) |
| Kualitas + layer (`patches-540p-shadow512+noshadow`) | 30 writes, 296 B: 8 functions native, 1 under FEX (`0xc328e0`) |
| Seimbang + layer | 33 writes, 308 B: 11 native, 1 FEX (`0xc328e0`) |
| Ringan + layer | 41 writes, 327 B: 17 native, 1 FEX (`0xc328e0`) |
| Tinggi + layer (`patches-720p+noshadow`) | 28 writes, 286 B: 8 native, 1 FEX (`0xc328e0`) |
| `check_bundled.py` (no game bytes) | `patches-noshadow.bin 14 writes 106 B, 57 B coincide with the original (longest run 5)`; no write equals the game's bytes |
| Java `layerPatches`, compiled on its own with the JBR javac | byte-identical to the Python mirror for Tinggi, Kualitas, Seimbang, Ringan, a biasfix file and "no patch" |
| `make_patches.py ... --no-shadows` full variants of the four presets | the same final image as the layered files |

Notes on the table:

- **The one FEX function is not the layer's.** `0xc328e0` runs under FEX in every bundled file, the presets
  without the layer included: it is the font canary's code-cave jumper, left to FEX on purpose since 0fa4c80
  (crash-evm014.md). The layer adds no function under FEX to any file.
- **check_bundled's coinciding bytes** are the zero upper bytes of our pointers against the eboot file's zero
  relocation slots.

### 1.4 Expected effect (inferred from measured profiles)

The source is `20261206-t23-kq-gp`: Kualitas, Osaka battle, `BB_GPU_PROFILE=2`, 1,590 draws a frame.

| What goes | Measured now | Saving |
|---|---|---|
| `pass 512x512 [R32Sfloat] depth D32SfloatS8Uint` | 6 begins/frame, **118 draws/frame**, 1.6-2.2 ms GPU | the pass (−1.6 to −2.2 ms GPU) |
| GPU command thread (PM4 decode, the battle's limit) | ~16.6 µs/draw (26.5 ms for 1,592 draws) | ~118 × 16.6 ≈ **−1.9 ms/frame** (caster draws are simple depth draws: maybe less per draw) |
| Receivers' shadow sampling in the scene passes | in the 12.8 ms 960x540 scene pass | small, not measured |
| Game main thread | caster draw building, kind-4 lookups | small, not measured |

- **Expected fps:** in the battle's fast intervals the GPU command thread idles 2-7 %, so −1.9 ms there is
  ≈ +1.5-2 fps toward 30 (inferred). The slow phases (memory reclaim, battle-stutter.md) are unaffected.
- **One-time cost:** the no-shadow technique uses pipelines our cache may not hold yet. The first battle with
  shadows off can hitch while they compile; after that they are cached.

### 1.5 Launcher

- **Pengaturan › Grafis:** "Bayangan" toggle (`shadows`, default on), under the preset row.
  - It names an env.txt override when there is one.
  - It asks to close a running game, as the preset does.
- **Beranda:** the preset row's line adds "tanpa bayangan".
- **env.txt** `B4S_SHADOWS=0|1` (also off/on, mati/aktif) wins. That is the bench's way.
- **Device line** (game.log, device.txt): `graphics preset: Kualitas (patches-540p-shadow512.bin); shadows off (+
  patches-noshadow.bin) from env.txt B4S_SHADOWS`.
- **game.log's `Patches:` line** names the layered file: `Patches: 30 writes, 296 bytes from …/files/patches/
  patches-540p-shadow512+noshadow.bin`.
- **Failure:** if the layer cannot be written, the preset's own file is used with shadows on, and logcat says
  why.

## 2. Batas FPS: 30 / 60 (eksperimental)

### 2.1 What the game picks (verified in the image, measured on the bench route)

**Setter.**

- `0x56100` takes a request; the first one in a frame wins.
- `0x56060` applies it in the main loop (`0x13f0`):
  - 30.0 becomes mFps = mMaxFps = 29.97, anything else is taken as is;
  - mDeltaTimeLimite becomes 2, which `B4S_DELTA_LIMIT` (default 6) raises.

**Callers.**

- `0x15f410`, `0x1620b0`, `0x162880` and `0x175140` ask for 60.
- `0x160800` asks for 30 when the next mode id (sMain-level +0x40de4) is 500-505 or −1, else 60. Its 30.0
  constant `0x10b2294` has that one use.

**The bench route** (Free Battle, Osaka; `20261206-t23-kq-gp`, `-t23-ringan`). The perf line's "at N fps" by
phase:

| Phase | Draws/frame | Game's mode | With the 30 cap |
|---|---|---|---|
| title, main menu | 10-100 | **60** | held to 30, 2.0 frames per update |
| tips, stage select | 400-520 | 30 | 30 |
| battle preparation | 1,510-1,750 | **30** (29.97) | 13-17 fps on the X6 |
| 出陣 screen | ~810 | 30 | 30, in its own limiter 87-100 % of presents |
| **battle** | 1,150-1,970 | **60** | 22-30 fps on the X6, 2.2-3.1 frames per update |

**Corrections to older notes.**

- loader.c's comment ("battle runs in the 30 mode") is wrong; slow-motion.md has it right.
- The `20261206-t23-base2` lines at 1,650 draws in the 30 mode are the preparation screen: that run never
  reached the battle (battle_bench.sh notes).

### 2.2 What "60" changes

**The settings it sets.**

- `B4S_FRAME_CAP=60`: flips held and presents paced to 16.7 ms (videoout `PresentThread`, `vk_swapchain.cpp`).
  A late frame is shown at once; slots never lag behind by more.
- `B4S_FRAME_RATE=60` when the panel offers a 60-multiple mode.
- `B4S_FPS30` stays unset.

**Effect by scene.**

- **Battle:** up to 60 on a phone that keeps up. The game's 60 fps mode is the PS4's own there; its time step is
  variable and in 1/60 s units, so speed stays right.
- **On the X6:** the battle is limited by the GPU command thread (25-28 ms/frame) and the GPU, so it stays at
  22-28 fps. The 30 cap only binds in light moments. Lifting it lets those frames run 30-38 fps (seen in the
  logs as single 35-38 fps seconds), which is uneven pacing and more heat. **30 stays the advice for the X6.**
- **8 Elite class (inferred):** decode is 5.3-5.7 µs × 1,640-1,880 draws = 9-10.5 ms a frame (slow-motion.md),
  room for ~60. Not measured: the main thread and the GPU at 60.
- **Menus and title:** up to 60. The X6 menu ran ~30 under the cap; uncapped it is unknown.
- **Preparation and 出陣 screens:** 29.97, the game's own limiter. 60 changes nothing there.

**Frame-step limit.** It stays `B4S_DELTA_LIMIT=6`: 6 frames of the mode, 100 ms in the 60 mode and 200 ms in the
30 mode. Below 10 fps (battle) or 5 fps (30-mode screens) the game slows; the limit is the same at either cap.

**Thermal governor.** If on, it lowers the cap to 30 when the phone is hot and returns to 60 when it cools
(`perf_android.c`, `start_cap`).

**Frame generation.** It measures the real frame interval, so it works with either cap.

### 2.3 Saved values (backward compatible)

The "fps" key is kept:

| Saved "fps" | Before | Now |
|---|---|---|
| none (never chosen) | 0 = no cap | **30** (new default) |
| 0 ("Bawaan game", chosen) | no cap | 30 (the owner, 2026-12-07: 60 only when picked by name) |
| 1 ("Kunci 30 FPS") | cap 30 | 30 |
| 2 | — | 60 |

- An older APK reads 2 as 0 (no cap).
- `B4S_FPS_LIMIT=30|60` in env.txt wins; a `B4S_FRAME_CAP` line in env.txt still wins over both.
- "Mode 30 fps bawaan game" (`game_fps30`) still forces 30, and the row says so.
- **The default changes:** installs that never chose ran uncapped (menus up to 60) and now start at 30. The
  owner's description ("we cap at 30") is now true by default. **Decided by the owner on 2026-12-07:** 30 for
  every install; 60 stays opt-in, labelled "60 (eksperimental)", until flagship testers' logs show it holds.

**Not done:** forcing the 60 mode on the 30-mode screens. It would be a data-only write, 60.0 into `0x10b2294`
(one use), but the owner asked to keep the game's own choice.

## 3. Tinggi: 720p

**make_patches resolutions.** These are krixsan's table, each side rounded up to whole 20 px motion blur tiles:

| Name | Render size |
|---|---|
| 360p | 640x360 |
| 480p | **860x480** (rounded from 854) |
| 540p | 960x540 |
| 720p | **1280x720** (already 64x36 tiles: rounding changes nothing) |
| 900p | 1600x900 |
| 1440p | 2560x1440 |
| 1800p | 3200x1800 |
| 4K | 3840x2160 |
| native | no patch |

**Which fixes apply at 720p:**

- The resolution writes (11), krixsan's GUI scale unclamp (`0xaea909`) and the HUD projection clamp (names and HP
  bars in 1920x1080 design space).
- **The 2D effect position fix (`0x1d9604`)** applies with any resolution patch, and 720p needs it.
  - The game's own code puts an effect at node × 2/3, which is right only on a 1920-wide screen.
  - The fix computes node / (W/1280, H/720). At 720p that is the node's own position.
  - Without it, menu cursor glows would sit at 2/3 of their place.
- Below-540p fix (rRenderTexture mip loop): not at 720p. Above-1080p fixes (icon scale, Garlic heap): not at 720p.

**The file.**

- `make_patches.py $G out --resolution 720p` gives `patches-720p.bin`: 14 writes, 180 B, SHA-256
  `fca4509235af6e40efefe3787bdc0ddc6cd55958e7f721f7e68afc6bee504c58`, byte-identical to the bundled file.
- check_patches: 6 functions native, 1 FEX (`0xc328e0`, the canary cave, as in every file).
- The shadows are the game's own 2048² (no `--shadow-size`), so there is no 512 black ground in story events
  (shadow-512-black-ground.md).

**Expected cost (inferred from gpu-time.md §1).**

- 1.78× the pixels in the scene and post passes (68 % of the frame), and 2048² shadows: 11 ms on the 710 against
  2.5 ms at 512².
- On the X6 that is ~55 ms of GPU a frame (~18 fps): **not for the X6**.
- On an Adreno 740/750/830 (≈2.5-4× a 710, inferred): ~15-22 ms. That is fine for 30, and tight for 60.
- The CPU side does not change: same draws, and the per-draw decode does not depend on resolution.
- With Bayangan off, Tinggi drops the 2048 pass and keeps its maps at 512².

**Launcher.**

- Preset index 4 ("Tinggi", `B4S_PRESET=tinggi`). The saved index is kept: new presets go after Kustom.
- The sheet lists it first (`PRESET_ORDER`: Tinggi, Kualitas, Seimbang, Ringan, Kustom), with the line "720p,
  bayangan penuh 2048 seperti di PS4, semua efek. Untuk HP paling kuat (Snapdragon 8 Gen 2 ke atas)."
- No automatic suggestion: no strong phone has data yet.
- `gameRenderSize` gives 1280x720 for it, so the menu's movie target is made at 1280x720, and the "Sama dengan
  game" surface is 1280x720.
- Kustom is unchanged (its list and indexes, "Resolusi game" only under Kustom).

## 4. Files

**Changed:**

- `tools/bbprobe/make_patches.py`: `--no-shadows`, with `pointer_slots` (the eboot's pointer relocations) and
  `no_shadow_patches`.
- `app/src/main/java/io/github/dezer04/b4s/`:
  - `AppFiles.java`:
    - Tinggi;
    - `PRESET_ORDER`;
    - `NO_SHADOW_PATCH`, `shadows`/`shadowsChoice`/`shadowsFromEnv`;
    - `patchFile`, `layeredPatchFile`, `layerPatches`, `installPatchFile`;
    - the "Batas FPS" tables and `fpsLimit*`, `frameCap`, `frameRateDescription`;
    - the device line.
  - `SettingsPage.java`: `shadowsToggle`, `fpsLimitChoice`, and the preset sheet in `PRESET_ORDER`.
  - `GameActivity.java`: `B4S_FRAME_CAP`/`B4S_FRAME_RATE` from `frameCap`.
  - `HomePage.java`: the preset row's line.
- `docs/DEVELOPMENT.md`: `B4S_PRESET=tinggi`, `B4S_SHADOWS`, `B4S_FPS_LIMIT`.

**New:**

- `app/src/main/assets/boot/patches-noshadow.bin`, also in `build/out` for `sync_assets.sh`;
- this file.

**Not changed:** native code, the loader, the module, third_party/FEX.

## 5. Phone checks (for the main session; the owner decides the look)

**Setup:**

- Install `build/apk-test/b4s-0.1.3-shadow.apk`.
- Close the other apps and turn on Do Not Disturb.
- One session, 120 s of battle per run, `COOL=40`.
- The bench writes env.txt, so the saved settings do not matter. Clear env.txt afterwards.

```sh
# shadows: Kualitas with and without, then reverse (heat / order effect)
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sh-kq        120 B4S_PRESET=kualitas B4S_FPS_LIMIT=30
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sh-kq-off    120 B4S_PRESET=kualitas B4S_FPS_LIMIT=30 B4S_SHADOWS=0
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sh-kq-off-2  120 B4S_PRESET=kualitas B4S_FPS_LIMIT=30 B4S_SHADOWS=0
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sh-kq-2      120 B4S_PRESET=kualitas B4S_FPS_LIMIT=30
# the pass must be gone (per-pass GPU time, not fps)
SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh sh-kq-off-prof 120 B4S_PRESET=kualitas B4S_SHADOWS=0 BB_GPU_PROFILE=2
# Ringan + shadows off (the lightest combination; Ringan was never measured)
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sh-ringan-off 120 B4S_PRESET=ringan B4S_SHADOWS=0
# 60 fps mechanics on the X6 (expect battle still 22-28, single seconds above 30)
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh fps60-kq 120 B4S_PRESET=kualitas B4S_FPS_LIMIT=60
# Tinggi on the X6: the look and that it runs (expect well under 30 fps)
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh tinggi 120 B4S_PRESET=tinggi B4S_FPS_LIMIT=30
SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh tinggi-off 120 B4S_PRESET=tinggi B4S_SHADOWS=0
```

### What to read in `build/phone-logs/<label>/`

**game.log, device line:**

- `graphics preset: Kualitas (patches-540p-shadow512.bin); shadows off (+ patches-noshadow.bin) from env.txt
  B4S_SHADOWS`;
- `frame rate: 60 fps cap (B4S_FRAME_CAP=60; …) from env.txt B4S_FPS_LIMIT`.

**game.log, `Patches:` line:**

| Run | Expected |
|---|---|
| Kualitas, shadows off | `Patches: 30 writes, 296 bytes from …/files/patches/patches-540p-shadow512+noshadow.bin` |
| Ringan, off | `41 writes, 327 bytes` |
| Tinggi, on | `14 writes, 180 bytes from …/boot/patches-720p.bin` |
| Tinggi, off | `28 writes, 286 bytes` |

**game.log, `recomp:` line.** The layer's only functions are the shadow constructor and setter (the 512
variants).

- Kualitas, Seimbang and Ringan patch them already, so the line reads the same as in a run of the preset without
  the layer.
- Tinggi gains those two in "use a variant".
- "match none" must not grow. The canary cave `0xc328e0` is left to FEX by the cave rule, as in every run.

**Bench summary:**

- draws/frame: Osaka with shadows off **−110 to −120** (1,590 → ~1,470);
- fps and lowest;
- GPU thread µs/draw × draws (`Frame stats`).
- **Decision:** shadows off as a suggestion for the 7s Gen 2 if `sh-kq-off`/`-2` gain ≥ 1 fps or ≥ 2 ms of GPU
  command thread time per frame over `sh-kq`/`-2`, and the owner accepts the look.

**prof run:**

- `GPU profile by target set` has **no `pass 512x512 [R32Sfloat]`** row;
- `shader/pipeline compiles` > 0 only in the first battle.

**fps60-kq, perf lines:**

- battle `… at 60 fps` with presented fps above 30 in light seconds;
- preparation screen `at 30 fps` and ≤ 30;
- `game speed` ~100 % throughout;
- `governor` lines if the thermal governor is on.

**tinggi:**

- `Frame stats` / `GPU stats` fps well below Kualitas (GPU-bound);
- no crash;
- the menu movie target at 1280x720 (no "menu target" warning in logcat).

## 6. Screenshots for the owner to approve the look

The bench saves `menu.png`, `prep.png` (the battle preparation screen: grass, ground, character shadows) and
`battle.png` (the end of the measurement).

| Option | What to look at |
|---|---|
| Shadows off (`sh-kq-off`) | `prep.png` against `sh-kq`: no ground shadows under characters, buildings or trees; the ground evenly lit, **not black, no dark blotches, no frozen shadow**. `battle.png`: characters and ground lit. Small blob or projected shadows may remain (other classes). |
| Shadows off, story | **The flooded story stage** with Hanbei's dialogue (残り水位わずか), the 512 black-ground scene (shadow-512-black-ground.md), with Bayangan Mati: during and after the dialogue the ground must be lit. Also one story event cut (evm), which may use deferred shadows: no dark full-screen tint, no shadow left from an earlier cut. These need hand play: the bench does not reach them. |
| Tinggi (`tinggi`) | `menu.png`: sharper menu, cursor glows in place (2D effect fix). `prep.png`: sharp 2048² shadows, grass. `battle.png`: names and HP bars over their owners, the HUD in place, no blurred band at the right edge. Story stage: no black ground (2048²). |
| Tinggi + shadows off (`tinggi-off`) | as Tinggi, without ground shadows |
| 60 fps | no look change; a short screen recording of the main menu and of battle in light moments, to see whether 60 or the uneven 30-38 looks better than 30 on the panel |

## 7. Not verified

- Every fps, draw and ms figure for the new options. None has run on a phone; section 1.4's numbers are inferred
  from the Kualitas profile.
- Deferred-shadow scenes with shadows off (section 1.2), and story events with Bayangan Mati.
- Whether other shadow classes (projected/blob) draw in battle, and their cost.
- 60 fps on a strong phone (no such phone in the tests). Tinggi's speed anywhere.
- The memory saved by 512² maps under Tinggi with shadows off (inferred from the map sizes).
- The new default (30) for installs that never chose a frame rate: a behaviour change for those testers (section
  2.3).

## 8. Build

- **APK:** `build/apk-test/b4s-0.1.3-shadow.apk` (also `build/apk/b4s-0.1.3-shadow-android-arm64.apk`), version
  0.1.3-shadow, code 44, debug key.
  - Packaged on this PC with `tools/app/build_apk.ps1 -Mode apk` (log `build/apk_shadow.log`).
  - SHA-256: `48cbbfa4967e87492548cd56f4ca29793a987723bf2d0df0cb7f1aec797e385d` (53.8 MB, 18 bundled patch files).
- **libmain.so:** dev24, md5 `e7c7a4a8602a66338d3ddda1f0294d66` (HEAD 0804e35's native code; the jniLibs copy was
  dev24 and was left in place).
- **librecomp.so:** all6c, as before.
- **Java:** the APK also carries the other agents' uncommitted Java in the shared tree at build time
  (PKGFAST's `GameCacheSetting`).
