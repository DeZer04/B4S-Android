# Kualitas bayangan: the shadow map size as a runtime layer (2026-12-09, agent SHADOWRES, offline)

**Why.** Players say shadows look pixelated ("bayangan terlihat seperti pixelate") on 540p and the lighter presets.
Every preset below Tinggi uses 512² shadow maps. The game's own size, kept only by Tinggi, is 2048².

**What.** A new row in Pengaturan › Grafis, under "Bayangan": **Kualitas bayangan**, with Otomatis, Rendah (512²),
Sedang (1024²) and Tinggi (2048²). The app builds a small patch layer for the chosen size and lays it over any preset's
file, as it does for "Layar lebar". One layer serves every preset; there are no N presets × 3 sizes files.

**Status.**
- Built into `1.1.1-dev6` (code 118), both editions; APK paths in section 9.
- Nothing here has run on a phone. Every ms figure for 1024² is an estimate.
- No new native code: librecomp `af64190e…` and libmain `4514f960…` are unchanged. Section 4 says why.

"Verified" means checked here (eboot v1.02, the module's tables, the checker). "Inferred" means estimated from
measured profiles.

## 1. The setting

| Choice | Map side | Layer laid over the preset | Note shown (Indonesian) |
|---|---|---|---|
| **Otomatis** (default, both editions) | the preset's own: Tinggi 2048, every other preset 512 (Kustom: from its file name) | none | "Ikut preset: Tinggi memakai 2048², preset lain 512²." plus "Preset ini: 512²." |
| Rendah (512²) | 512 | only over a 1024 or 2048 file | "Paling ringan; tepi bayangan kasar (terlihat berpiksel), terutama di 540p ke bawah." |
| Sedang (1024²) | 1024 | `patches-shadow1024.bin` | "Tepi bayangan jauh lebih halus. Sekitar +1,5–2 ms GPU per frame dibanding Rendah (Poco X6)." |
| Tinggi (2048²) | 2048 | `patches-shadow2048.bin` over a 512 preset | "seperti di PS4 … sekitar +8 ms GPU per frame … memori GPU lebih besar. Untuk HP flagship." |

- **Bayangan Mati wins.** With shadows off, no shadow-size layer is added. `patches-noshadow.bin` keeps the unused maps
  at 512, as before. The row then says "Bayangan Mati: pilihan ini tidak dipakai."
- **env.txt:** `B4S_SHADOW_SIZE=512|1024|2048` (or `auto`/`otomatis`) wins over the saved choice, and the row says so.
  `B4S_SHADOW_BIAS=on|off` controls the caster bias (section 6).
- **Saved as** `shadow_size`, an index into `AppFiles.SHADOW_QUALITY_SIZES = {0, 512, 1024, 2048}`. B4S Lite has the
  same row and the same default, Otomatis, which is 512 on all of Lite's presets.
- **Setelan disarankan** puts it back to Otomatis, and counts as applied only with Otomatis. These are separate lines in
  `applyRecommended` and `recommendedApplied`.
- **Restart:** changing it with a game in the background asks to close it (`settingChangedNeedsRestart`), as
  Bayangan does.

## 2. How the size is patched today (verified)

`make_patches.py --shadow-size 512|1024` writes two **code** sites of uShadow's `mMapSize` (+0xac). The writes go into
instructions, not data:

| Site | Function | v1.02 bytes | Written |
|---|---|---|---|
| `0xb48a12` (4 B) | uShadow constructor `0xb487f0`: the imm32 of `mov dword [r12+0xac], 0x800` at `0xb48a0a` | `00 08 00 00` | the size, little-endian |
| `0xb4a151` (6 B) | mMapSize setter `0xb4a140`: `add esi, 0x1f; and esi, -32` (rounding to 32) | `83 c6 1f 83 e6 e0` | `be <size> 90`: `mov esi, size; nop`, so any value given stays the chosen size |

- **No data alternative.** The default lives in an instruction immediate, and the setter's behaviour is code. There is
  no data slot that holds the size. So the writes need the module to hold lifts of the patched functions (section 4).
- **The setter has no direct callers.** No `call`/`jmp` in the image targets `0xb4a140`, so only the property list
  reaches it (scene data, property copies).
- **Point shadows are not affected through the constructor.** uPointShadow's constructor writes 512 straight into
  +0xac (`0xb5b5ab`, not through the setter), so its maps stay 512 unless data goes through the setter.
  shadow-512-black-ground.md noted that a forced 1024 setter would enlarge point shadows; that happens only if data sets
  mMapSize on them.
- **The bias block** (opt-in, section 6): `--shadow-bias-scale both` replaces 41 B at `0xb4b21a` in the ShadowCast setup
  `0xb4b0d0`. The new code multiplies `[mShadowDepthBias, mShadowSlopeScaledDepthBias]` by a read-only constant:
  - `(4, 4, 0, 0)` at `0x109702c` for 512;
  - `(2, 2, 0, 0)` at `0x1066130` for 1024.

  Both constants are in segment 0 (R+X), so nothing can write them at run time.

## 3. The layer: `AppFiles.shadowPatch(size, bias)` = `make_patches.py --shadow-layer`

The layer is a G3PATCH2 file at base 0x400000. It holds 2 writes, or 3 with the bias:

| Layer | Writes (image offset: bytes) | Size |
|---|---|---|
| `patches-shadow512.bin` | `0xb48a12: 00 02 00 00`, `0xb4a151: be 00 02 00 00 90` | 66 B |
| `patches-shadow1024.bin` | `0xb48a12: 00 04 00 00`, `0xb4a151: be 00 04 00 00 90` | 66 B |
| `patches-shadow2048.bin` | `0xb48a12: 00 08 00 00`, `0xb4a151: 83 c6 1f 83 e6 e0` (the game's own bytes, over a 512 preset) | 66 B |
| `patches-shadow512-bias.bin` | the 512 pair + `0xb4b21a`: 41 B, constant `0x109702c` | 123 B |
| `patches-shadow1024-bias.bin` | the 1024 pair + `0xb4b21a`: 41 B, constant `0x1066130` | 123 B |

- **Order** (`AppFiles.patchLayers`): preset file, then the shadow layer (or `patches-noshadow.bin`), then "Layar lebar",
  then `patches-cheats.bin`, then `patches-litehud.bin`. The loader applies writes in order, so the layer's size wins
  over the preset's.
- **When there is a layer** (`AppFiles.shadowLayer`): only with shadows on, and only when the size in force differs from
  the preset's own (`presetShadowSize`: "shadow512" in the file name means 512, "shadow1024" means 1024, anything else
  2048) or the bias is on. Otomatis without the bias therefore gives exactly the file of today.
- **The 2048 layer writes the original bytes back.** They are 10 bytes of instruction encoding, already in git as
  `SHADOW_SETTER_PAT` / `SHADOW_CTOR_PAT` in make_patches.py. No game data is added.
- **Layered file name:** in the app's files, e.g. `files/patches/patches-540p-shadow512-mobile+shadow1024+cheats+litehud.bin`
  (`layeredPatchFile`).
- **Generator:** `make_patches.py <game> <out> --shadow-layer --shadow-size 512|1024|2048 [--shadow-bias-scale both]`
  gives the same bytes.

## 4. Module variants: none needed (verified)

The staged librecomp `af64190e…` (95 variants at 44 offsets) already holds a lift of every function the layer can
produce:

| Function | Original (FNV-1a) | 512 | 1024 | Source |
|---|---|---|---|---|
| `0xb487f0` constructor | `93e1b8d4` (used by 2048) | `46de9926` | `702255c8` | 12-02 `--shadow-size` files |
| `0xb4a140` size setter | `5dace198` (used by 2048) | `8b6890ed` | `b64f515b` | same |
| `0xb4b0d0` ShadowCast setup | `87df9a6f` (bias off) | `16b92fb8` (x4 both) | `b598dff2` (x2 both) | the 12-02 `-biasfix` files |

- **"depth" bias mode** (depth bias only) has no variant. `0xb4b0d0` would then run under FEX, once per caster pass,
  which is why the layer offers "both" only.
- **New librecomp: no.** Module `af64190e8872c3cf084e2b9aa27617c1e4f6931549e72dd6c8b531a523ade55b`, all 95 variants as
  staged, including `g_aec2d0` (wide menus).
- **New libmain: no.** libmain `4514f960aba7dc0f816264960847936b8c0041806914bd22feab6d03526c173e`. The layer is Java
  and data only.

## 5. GPU cost per size (Poco X6, Adreno 710)

| Size | Shadow caster passes | Source |
|---|---|---|
| 512² | **~2.5 ms** (1.6-2.6 ms over profiles; 118 caster draws a frame at Osaka) | measured: gpu-time.md §1 row 5 (2.60 ms), shadows-60fps-720p.md §1.4 (1.6-2.2 ms) |
| 1024² | **~4 ms, about +1.5-2 ms over 512²** | inferred (below); optimize-plan-2026-12-09.md §3 gives ±4.2 ms, adreno-tbr-audit.md ~3.5-4.5 ms |
| 2048² | **~11 ms, about +8.5 ms over 512²** (13.0 ms with reopened passes in `20261202-gpuprof`) | measured: graphics-presets.md §4, adreno-tbr-audit.md |

- **How 1024² is estimated.** 512² → 2048² is 16x the pixels for 4.4x the time. Fitting `t = a + b × pixels` through
  the two measured points gives a ≈ 1.9 ms (caster vertices, setup) and b ≈ 2.2 ms per Mpx. At 1024² that is ≈ 4.2 ms.
- **The CPU side does not change.** The caster draws are the same for every size, so the GPU command thread does not
  change.
- **Memory (inferred).** The maps (R32F colour, D32S8 depth, R32F blur temp, cascades stacked) grow with the area:
  1024² takes 4x the memory of 512², and 2048² takes 16x. That is tens of MB at 2048², hence "untuk HP flagship".
- **Who should use 1024².** optimize-plan-2026-12-09.md §3 says to offer it only where the phone holds its fps cap with
  headroom: Adreno 8xx, Xclipse 960, and the G720 without Layar lebar. On the X6 at Seimbang, +2 ms takes it closer to
  the 33.3 ms budget.

## 6. The caster bias: in the layer, off by default (decision)

**Checked offline and safe in the mechanical sense:**
- the bytes (capstone; only xmm0 used, as before; the only branch into the range is `je 0xb4b243` at its end);
- the constants are `(k, k)` in a read-only segment;
- the module's "both" variants are native (section 4);
- no other layer writes the code or the constants (section 7).

**Not checkable offline:** whether it fixes the 512² black ground of story events, and what it does elsewhere.

- **It is not limited to story events.** shadow-512-black-ground.md assumed that only event SDL data sets the bias, so
  that Free Battle keeps 0.
  - The eboot says otherwise: `0x14f4b0` (reached through `0x14f270` from the vtable slot `0x12ee4d0` → `0x1550d0`; mode
    1 unless `[+0x219]`) looks for the uLightSpaceShadows of mShadowGroup 0 and 1.
  - It gives group 1 a view distance of 1000, **depth bias 1.0 and slope bias 2.0** (rodata `0x10b1b9c`, `0x10b1ba0`),
    and group 0 a view distance of 3000/6000.
  - Wherever such a scene runs (likely battles), the patch would take group 1's bias to 4.0 / 8.0 at 512².
  - Players report no dark-ground problem in battle today.
- **The slope term may be over-scaled.** If the caster shader derives the slope from depth derivatives, that term
  already grows with the texel. "both" would then over-bias sloped surfaces: shadows detached at contact points, light
  leaks. The caster shaders were not inspected. "depth" (constant term only) has no module variant.

**Decision:**
- `AppFiles.SHADOW_BIAS_DEFAULT = false`. **Update 2026-12-11:** `true`, on by default at 512² and 1024² after the owner's
  report of glitchy shadows there (shadow-smooth-2026-12-11.md); `B4S_SHADOW_BIAS=off` is now the A/B arm.
- `B4S_SHADOW_BIAS=on` in env.txt adds the bias to the layer, for 512² and 1024² only, for the phone A/B. With it on and
  Otomatis on a 512 preset, the layer is `patches-shadow512-bias.bin`.
- The layer, the device line and the checker handle both states. Turning it on by default is one constant, once the A/B
  in section 8 shows:
  - the event ground lit;
  - no visibly detached shadows at the characters' feet in battle.

## 7. Checks (`tools/app/check_shadow_layer.py`, new; run 2026-12-09)

```sh
python -I tools/app/check_shadow_layer.py F:/PS4/CUSA01159/uroot --boot build/out/boot-linked.bin \
    --module build/app-native/jniLibs/arm64-v8a/librecomp.so --regen [--layered DIR]
```

| Check | Result |
|---|---|
| `AppFiles.shadowPatch` (javac/java on the PC) vs `make_patches --shadow-layer`, 512/1024/2048 × bias off/on | 6 of 6 **identical** |
| Layered files the app would load: 6 presets × Otomatis/512/1024/2048 × bias off/on × Layar lebar off/on, + Bayangan Mati; Kustom's 5 other files (no patch included) without wide; all with cheats + litehud | **130 files**. Final image: size imm, setter and bias block as chosen in every one |
| `check_patches.py --module` (librecomp af64190e) on those 130 | **130 of 130 OK** |
| Shadow functions `0xb487f0`, `0xb4a140`, `0xb4b0d0` | native wherever written. The layer puts no function under FEX that the same stack without it runs natively (only the canary cave `0xc328e0` and the cheats' hooks, as before) |
| Overlap: the layer's writes + both bias constants (16 B) vs "Layar lebar" (14 writes), `patches-cheats.bin` (8), `patches-litehud.bin` (5) | **none** |
| Overlap vs the preset and Kustom files | only at the two size sites (on purpose: the layer wins). No file writes the bias block or the constants |
| `--regen`: the bundled preset files from their commands (`PRESET_COMMANDS`) | 8 byte for byte (Kualitas, Seimbang, Tinggi, 540p-shadow1024, 540p-views, 540p, 480p, noshadow) |
| `--regen`: Ringan, Super Ringan, Ultra Ringan | the **same writes in another order**: the 1.0 water swap (`--water-reflection-quarter`) was made in place in those files, so the final image is the same. Seen before this change too, and not caused by it |
| make_patches.py: outputs of every other switch | unchanged (the new code is its own branch; the regen above runs through it) |

## 8. Phone test (owner)

Install `b4s-1.1.1-dev6-android-arm64.apk`. Use the bench, Seimbang, 30 fps cap, apps closed. Run each arm twice, in
reverse order the second time. X6: `SERIAL=6018c441`; X7 Pro: `SERIAL=JRTOTCPF5THQW865`.

```sh
# A/B/C: the shadow pass time and the edges (BB_GPU_PROFILE=1 per pass; 2 adds "by target set")
SERIAL=<serial> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sq-512  120 B4S_PRESET=seimbang B4S_SHADOW_SIZE=512  BB_GPU_PROFILE=1
SERIAL=<serial> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sq-1024 120 B4S_PRESET=seimbang B4S_SHADOW_SIZE=1024 BB_GPU_PROFILE=1
SERIAL=<serial> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh sq-2048 120 B4S_PRESET=seimbang B4S_SHADOW_SIZE=2048 BB_GPU_PROFILE=1
# then -2 in reverse (2048, 1024, 512); the fps arms again without BB_GPU_PROFILE (the profile serialises passes)
# the bias in battle (feet contact, no detached shadows):
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sq-512-bias  120 B4S_PRESET=seimbang B4S_SHADOW_SIZE=512  B4S_SHADOW_BIAS=on
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sq-1024-bias 120 B4S_PRESET=seimbang B4S_SHADOW_SIZE=1024 B4S_SHADOW_BIAS=on
```

**Read per run** (`build/phone-logs/<label>/`):

- **game.log device line:**
  - `graphics preset: Seimbang (patches-540p-shadow512-mobile.bin) from env.txt B4S_PRESET; shadows on; shadow maps
    1024x1024 (Kualitas bayangan 1024 from env.txt B4S_SHADOW_SIZE, + patches-shadow1024.bin; caster bias as the game's)`.
  - With the bias: `…, + patches-shadow1024-bias.bin; caster bias x2 from env.txt B4S_SHADOW_BIAS)`.
  - 512 at Seimbang has no layer: `shadow maps 512x512 (Kualitas bayangan 512 from env.txt B4S_SHADOW_SIZE, the preset's
    own; …)`.
- **`Patches:` line:**
  - `… from …/files/patches/patches-540p-shadow512-mobile+shadow1024+cheats+litehud.bin`;
  - with 512 and no bias, `…patches-540p-shadow512-mobile+cheats+litehud.bin` as before;
  - the layer adds 2 writes (3 with the bias) to the count.
- **`recomp:` line:** "match none (FEX)" must not grow against `sq-512`. The 1024 and bias variants are in the module.
- **`BB_GPU_PROFILE`:**
  - the shadow rows read `pass 512x512 [R32Sfloat]`, `pass 1024x1024 [R32Sfloat]` or `pass 2048x2048 [R32Sfloat]`;
  - sum their ms per frame: 512² ~2.5, 1024² ~4 expected, 2048² ~11;
  - on the X7 Pro (Mali-G720) nothing is measured yet.
- **Screenshots:** `prep.png` (grass, ground shadows on the preparation screen) and `battle.png`. Compare the shadow
  edges between 512, 1024 and 2048: the stair-stepping should be clearly finer at 1024. Note fps and lowest (Seimbang
  holds 30 on the X7 Pro with 512 today).
- **Story event (hand play, the bench does not reach it):**
  - Use the flooded story stage with Hanbei's dialogue (残り水位わずか), the 512² black-ground scene of
    shadow-512-black-ground.md.
  - Take a screenshot during and after the dialogue at 512, 512 + `B4S_SHADOW_BIAS=on`, 1024, 1024 +
    `B4S_SHADOW_BIAS=on`, and 2048 (the reference).
  - Questions to answer: does 1024 alone light the ground; does the bias light it at 512; and does the bias detach
    shadows in battle (`sq-*-bias` `battle.png`, characters' feet)?
  - If the bias lights the ground without visible detachment, set `SHADOW_BIAS_DEFAULT = true`.

## 9. Files

- **Changed:**
  - `app/src/main/java/io/github/dezer04/b4s/AppFiles.java`: `SHADOW_QUALITY_*`, `shadowQualityChoice`,
    `shadowSizeFromEnv`, `presetShadowSize`, `shadowSize`, `shadowBiasFromEnv`, `shadowBias`, `shadowLayer`,
    `shadowQualityDescription`, `shadowPatch`; one line each in `presetDescription`, `patchLayers`, `layerBytes`,
    `applyRecommended`, `recommendedApplied`.
  - `app/src/main/java/io/github/dezer04/b4s/SettingsPage.java`: `shadowQualityChoice()` and its row after "Bayangan".
  - `tools/bbprobe/make_patches.py`: `shadow_layer`, `--shadow-layer`.
  - `app/src/main/assets/teks/yang-baru.txt`: 1.1.1, Ditambah.
- **New:**
  - `tools/app/check_shadow_layer.py`;
  - this file.
- **No change:** the bundled boot files, `runtime/`, librecomp, libmain.
- **APKs** (`-Mode apk -Version 1.1.1-dev6 -Code 118 -Edition both`, debug key, librecomp af64190e, libmain 4514f960):
  - `build/apk/b4s-1.1.1-dev6-android-arm64.apk`, SHA-256
    `c36538969af99ea364acb5e5d0d4cff0d80b8c15b23a82c1710525e39a0b4322`;
  - `build/apk/b4slite-1.1.1-dev6-android-arm64.apk`, SHA-256
    `e76e70581a182f1ee1302ec32ac34e3fe92259fe600bf75646184cd7550e53f9`.
  - Both hold librecomp `af64190e…` and libmain `4514f960…` (checked in the APKs).

## Not verified

- Every frame-time figure for 1024² (inferred), and anything on the X7 Pro's Mali.
- How 1024² and 2048² look in game. That 1024² keeps the story-event ground lit.
- Whether the bias fixes the black ground, and how it looks in battle (off by default for that reason).
- GPU memory at 2048² on low-RAM phones (inferred tens of MB; Tinggi already runs it on the strongest phones).
