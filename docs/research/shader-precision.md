# Pixel shader precision: NoContraction, the NaN rules without legacy, FP16 (2026-12-07, offline)

Agent SHADERPREC. An external review made three claims about the shader translator
(`runtime/gpu/shadps4/shader_recompiler`). This note checks each one, adds opt-in switches for them, and gives
the offline numbers and the phone A/B to run.

- **All switches are off by default.** With none set, the SPIR-V is byte-identical to HEAD's (checked below).
- **Caches never mix.** Each switch adds its own suffix to the pipeline cache folder.
- **Not run on a phone.** Every number here is offline: Turnip's ir3 compiler over the freedreno drm-shim.

| Switch | Values (default first) | Cache folder suffix | Changes |
|---|---|---|---|
| `B4S_FS_CONTRACT` (new) | unset/`0` = off, `1`, `all` | `-fsc` (1), `-fsca` (all) | pixel shader arithmetic without NoContraction (section 1) |
| `B4S_SHADER_NANSAFE` (exists) | unset/`1` = `legacy,rsq,minmax,clamp` (0x59) | `-sh<set>` for any other set | the GCN NaN rules (section 2) |
| `B4S_FS_RELAXED` (new, experiment) | unset/`0` = off, `1` | `-fsr` | RelaxedPrecision (16-bit on Turnip) on colour-only pixel shader math (section 3) |

- Suffixes add up in this order: `<serial>-sh58-nfsg-fsc-fsr`.
- The first start with a new combination recompiles its shaders, as for any `-sh` set.
- With a precision switch on, `game.log` has one line:
  `Shaders: pixel shader precision B4S_FS_CONTRACT=1 B4S_FS_RELAXED=0 (own cache folder; ...)`.
- Vertex shaders never change with the new switches: all 252 recipe VS stay byte-identical. The game has no compute
  shaders: its packages hold none, and the PC recipe has 487 graphics keys and no compute key.

## Results at a glance

**How it was measured.**
- **Translation:** `b4s-shaderc` (`tools/shader/shaderc`) built from this tree, profile `turnip-a710`, over the PC
  release's recipe (2,578 modules: 2,326 FS, 252 VS) and the full GCN pack.
- **Compilation:** each module compiled by Turnip (Mesa `cc47bb0`, the commit LIFT used on rn4qsla) for the Adreno
  710 chip id over the drm-shim, using LIFT's `tustats`. The VK_KHR_pipeline_executable_properties statistics were
  then read.
- **Where:** rn4qsla was offline 11:30–12:10, so Mesa was built in this PC's WSL the same way.
- **Check:** the default set against `NANSAFE=0` gives +19.22 % FS and +8.92 % VS instructions. That is LIFT's
  +19.2 % / +8.9 % (shader-offline.md), so this Turnip build matches rn4qsla's.

"Waves" is the number of pixel shaders whose ir3 "Max Waves Per Core" goes up / down. On a7xx the half registers
share the full register file, so "Half-registers used" is always 0 and 16-bit values show as fewer registers.

**All 2,326 recipe pixel shaders, against the default (0x59, no new switch):**

| Setting | Instructions | ALU (cat2-4) | Registers | Waves up / down |
|---|---|---|---|---|
| `B4S_FS_CONTRACT=1` | −5.7 % | −7.0 % | +6.4 % | 288 / 439 |
| `B4S_FS_CONTRACT=all` | −6.2 % | −7.5 % | +6.6 % | 286 / 445 |
| `B4S_FS_RELAXED=1` | +1.4 % | +0.1 % | −7.8 % | 627 / 213 |
| `B4S_FS_CONTRACT=1 B4S_FS_RELAXED=1` | −4.4 % | −6.8 % | −2.2 % | 646 / 396 |
| `B4S_SHADER_NANSAFE=rsq,minmax,clamp` (0x58) | −10.5 % | −8.1 % | −6.0 % | 662 / 156 |
| 0x58 + `B4S_FS_CONTRACT=1` | −19.1 % | −18.4 % | −10.7 % | 953 / 172 |
| 0x58 + `B4S_FS_RELAXED=1` | −9.1 % | −8.0 % | −12.8 % | 941 / 276 |
| 0x58 + `B4S_FS_CONTRACT=1 B4S_FS_RELAXED=1` | −18.3 % | −18.9 % | −17.9 % | 1,195 / 292 |
| `B4S_SHADER_NANSAFE=all` (0x79, the Mali tester's) | +0.25 % (3 shaders) | +0.2 % | ±0 | 0 / 0 |
| `B4S_SHADER_NANSAFE=0` (no NaN rules, reference) | −16.1 % | −14.1 % | −6.8 % | 714 / 143 |

**The 126 pixel shaders of the Osaka battle dump's programs** (recipe permutations of the 236 programs in
`ndraw-passes-20261203`), against the default:

| Setting | Instructions | ALU | Registers | Waves up / down |
|---|---|---|---|---|
| `B4S_FS_CONTRACT=1` | −3.4 % | −6.8 % | +1.0 % | 0 / 7 |
| `B4S_FS_CONTRACT=all` | −4.0 % | −6.9 % | +1.0 % | 0 / 7 |
| `B4S_FS_RELAXED=1` | +0.35 % | +0.1 % | −6.7 % | 15 / 0 |
| `B4S_FS_CONTRACT=1 B4S_FS_RELAXED=1` | −3.6 % | −6.7 % | −4.2 % | 9 / 1 |
| 0x58 | −2.9 % | −4.0 % | −2.4 % | 13 / 3 |
| 0x58 + `B4S_FS_CONTRACT=1` | −7.6 % | −12.7 % | −3.9 % | 17 / 1 |
| 0x58 + `B4S_FS_CONTRACT=1 B4S_FS_RELAXED=1` | −7.5 % | −12.5 % | −8.5 % | 23 / 1 |
| 0x79 (`all`) | +8.3 % | +12.5 % | ±0 | 0 / 0 |

- **Vertex shaders:** 0x58 removes 5.3 % of the 252 recipe VS instructions and 6.3 % of the 136 Osaka VS
  (legacy is used there too). The new switches leave them unchanged.
- **What to try first on the phone:** `rsq,minmax,clamp` with `B4S_FS_CONTRACT=1`, if the hair stays clean
  without legacy. That gives a fifth fewer instructions offline and 953 shaders gain a wave level.
- **Contraction alone, with legacy on:** fewer instructions, but more registers, and 439 shaders lose a wave
  level. Only the phone can say which wins.

## 1. NoContraction on every float operation (claim 1: true)

### What the code does
- `emit_spirv_floating_point.cpp` `Decorate()` (lines 21-24 before this change) puts `NoContraction` on every
  `FAdd`, `FSub`, `FMul`, `FDiv` and `Fma`, 32 and 64 bit, in every stage.
- Over the recipe that is 864,635 decorations: 835,995 in pixel shaders and 28,640 in vertex shaders.
- GCN's `v_mad_f32` rounds the product (`v_fma_f32` is the fused one). So the separate exact multiply and add
  match the PS4 bit for bit, and so does the fixed order.

### What it costs in Mesa
- Mesa does not read NoContraction as "no FMA" only. `vtn_alu.c:485` turns it into `nir_fp_exact`.
- `nir.h:1654` defines `nir_fp_exact = nir_fp_no_contract | nir_fp_no_reassoc | nir_fp_no_transform`. So it also
  blocks reassociation and every rewrite that holds for real numbers.
- Turnip and PanVK both use this front end.

### Upstream shadPS4
- **The unconditional decoration** came with 6ceab6dfac (2024-07-04, PR #231, "Implement most integer image atomics,
  workgroup barriers and shared memory load/store", a squash with commits like "Work" and "Fixup a few things"). Before
  it the FP emitters had none. Neither the commit nor the code says why.
- **The reason is written down in PR #5455** (b61f6c577e, 2026-10-20, "Add fast_shader_math setting to relax float
  rules"). It is an opt-in setting, off by default. With it:
  - fragment and compute shaders drop NoContraction;
  - every stage stops requesting SignedZeroInfNanPreserve.
- **Vertex and other pre-raster stages keep NoContraction** "so position math stays the same across pipelines
  (depth prepass + EQUAL test still match)".
- **#5455's measurements:** one game, Apple M1 Pro on KosmicKrisp. Most of the gain there came from the preserve mode.
  Dropping NoContraction in vertex shaders as well gave nothing more.
- **This port keeps SignedZeroInfNanPreserve.** Without it NIR could fold `x * 0` and drop the NaN rules' work.

### The switch: `B4S_FS_CONTRACT`
- **`1`:** pixel shader arithmetic without NoContraction, except two kinds of instructions, which keep it
  (`B4sMarkExact` in `emit_spirv.cpp`).
  - **Everything that decides depth, coverage or control flow, transitively:** what a depth, stencil or alpha-to-mask
    export, a discard, a branch condition or a memory write depends on. A depth pre-pass and the colour pass of one
    surface then still compute the same depth and the same alpha-test result.
  - **The sums directly under a sqrt, rsq, rcp, log2, pow or a divisor,** and the products added in them. With
    GCN's separate multiply and add, `1 - x*x - y*y` is exactly 0 at the rim of a unit circle. A fused form can be
    slightly negative there, and the sqrt then gives NaN (black pixels, like the hair bug).
  - These keep 72,532 of the 835,995 pixel shader decorations (8.7 %). Against `all` that costs 0.5 % instructions.
- **`all`:** every pixel shader operation without NoContraction, as #5455 does for the fragment stage.
- **Legacy mad (both values):** `v_mad/mac_legacy_f32` is emitted as `zero ? addend : a * b + addend` instead of
  `(zero ? 0 : a * b) + addend` (`V_MAD_LEGACY_F32`), so the multiply and the add can fuse. It is the same value
  except for the sign of a zero.
  - Without this form (measured with a test build only): −4.6 % instructions, +0.8 % registers, and the sum of
    max-waves −1.2 %.
  - With it: −5.7 %, +6.4 % and +0.0 %. So it stays.
- **Vertex, geometry and compute stages are never touched.** Position invariance (and `B4S_SHADER_INVARIANT`,
  which relies on it) is unchanged.

### Risks
- **Results differ from the PS4 by rounding.** It is usually 1 ulp before the 8-bit or 16-bit store, so it shows in
  maybe a few pixel values. Hash or noise functions such as `fract(sin(x) * 43758.5)` change their pattern.
- **NaN from cancellation in patterns `1` does not cover:** a fused `a*b - c*d` with equal products feeding
  something other than the listed functions. `all` covers none. Check the NaN view (below) before using it in play.
- **`all` only:** alpha-tested and depth-writing pixel shaders lose the cone. Depth pre-pass and colour pass may then
  disagree at alpha edges (z-fighting speckles or holes).
- **Register pressure:** with legacy on, `1` adds 6.4 % registers. 439 of the recipe's pixel shaders and 7 of the
  126 Osaka ones lose a wave level. With `rsq,minmax,clamp` the registers go down instead (−10.7 %).
- **Mali (PanVK):** the same NIR front end, so contraction is allowed there too. It is not measured here (no
  Panfrost statistics tool on hand).

## 2. The NaN rules without legacy (claim 2: plausible, needs the phone)

### The parts (`b4s_shader_flags.h`, `frontend/translate/vector_alu.cpp`, `emit_spirv_floating_point.cpp`)

| Part (bit) | Default | What it does | GCN uses (recipe + dump) |
|---|---|---|---|
| legacy (0x01) | on | `v_mac_legacy_f32` / `v_mad_legacy_f32`: the product is +0 when either source is 0, also against Inf or NaN (compare, or, select). `v_mul_legacy_f32` always does this, with or without the part. | 32,406 + 24,637 uses in ~2,190 programs |
| rsq (0x40) | on | `v_rsq/v_rcp/v_log _clamp` give ±max_float instead of ±Inf, so `normalize(0)` stays 0. `v_rcp/v_rsq _legacy` give ±0. NaN stays NaN. | `v_rsq_clamp_f32`: 16,203 in 2,188 programs |
| minmax (0x08) | on | `v_min/max/min3/max3/med3` return the operand that is not NaN (IEEE_MODE 0): NMin/NMax | 43,113 `v_max_f32` |
| clamp (0x10) | on | the clamp output modifier maps NaN to 0 (DX10_CLAMP) | 1,126 |
| cvt (0x20) | off | f32 → i32/u32 give 0 for NaN and saturate. It cannot make a colour NaN. | 3 recipe shaders |

- **The default is `legacy,rsq,minmax,clamp` = 0x59, cache folder `<serial>`.**
- **dev8's `B4S_SHADER_NANSAFE=1` (2026-12-03, the run that fixed Hanbei's hair) was all five parts.** Today that
  is `all` = 0x79 (a43bd4e had one flag; bcc4dcc split it and left cvt out of the default).
  - 0x59 has been the default since bcc4dcc, and no regression has been reported.
  - But no deliberate check of the hair with 0x59 or with 0x58 is recorded.
- **The Mali tester's `B4S_SHADER_NANSAFE=all`** adds cvt. That changes 3 recipe shaders (+0.25 % over the recipe,
  +8.3 % over the Osaka set on ir3) and puts the cache in `-sh79`. Unless that tester sees NaN artefacts without it,
  they can drop the line.

### What legacy costs on top of the rest
- **0x59 against 0x58:** legacy adds 11.8 % pixel shader instructions (−10.5 % without it), 6.4 % registers and
  5.6 % vertex shader instructions. 662 pixel shaders gain a wave level without it.
- **The Osaka battle set:** −2.9 % pixel and −6.3 % vertex shader instructions without it.
- **Where the cost comes from:** most is the compare/or/select per legacy mad. The compares also need 39 k `cov`
  conversions: 42,790 against 3,829 without legacy.
- **The doc's +12.6 % for legacy** (shader-offline.md) was measured against no rules at all. On top of the rest it
  is +11.8 %.

### Does rsq alone fix the hair?
- **What we know:** the mechanism shader-offline.md names (inferred, not traced to the hair's shader) is
  `normalize(v) = v * rsq(dot(v, v))` at v = 0. Without the rules that is 0 · Inf = NaN, and FMax/FClamp do not
  remove it.
- **What rsq alone covers:** rsq_clamp gives max_float, and 0 · max_float = 0. So that case needs no legacy.
- **What legacy covers that rsq does not:** a 0 times Inf or NaN that comes from somewhere else, such as a plain
  `v_rcp_f32`, `v_log_f32`, `v_exp_f32` or a NaN in a texture, inside a legacy mad. Whether the hair has such a case
  is not known; only the phone A/B can tell.

## 3. RelaxedPrecision / FP16 (claim 3: implemented as an experiment)

### Driver support (Mesa cc47bb0)
- **Turnip honours it:** `tu_shader.cc:42-43` sets `.mediump_16bit_alu = true`. `vtn` then runs every
  RelaxedPrecision ALU operation in 16 bits: GLSL.std.450 ones too (`vtn_glsl450.c:196`), derivatives not.
  `f2fmp` / `f2f32` conversions go at the edges.
- **PanVK does not:** `panvk_vX_shader.c` sets no `mediump_16bit_alu`, so on Mali via PanVK the switch only changes
  the cache folder.
- **Vendor drivers** (Qualcomm's own, Arm's own) usually use RelaxedPrecision for FP16. They are not tested.

### The switch: `B4S_FS_RELAXED=1` (`B4sMarkRelaxed` in `emit_spirv.cpp`)
- **Candidates:** pixel shader add, sub, mul, fma, min, max, clamp, saturate, neg and abs (32 bit).
- **Uses:** a candidate is relaxed only if every use is one of these three:
  - another relaxed instruction;
  - the colour export of a target with at most half precision: unorm, snorm or srgb with up to 10 bits per channel
    (8_8_8_8, 5_6_5, 2_10_10_10, ...), or a float target with 16-bit or 11/10-bit channels;
  - a vector that only goes into a pack to at most 16 bits (`v_cvt_pkrtz_f16_f32`'s PackHalf2x16, unorm/snorm 4x8,
    10_10_10_2, 10_11_11).
  It is the largest such set, found by removing candidates until it is stable.
- **So these are never relaxed:** depth, texture coordinates, addresses and array indices, comparisons, discard and
  branch conditions, integer conversions, transcendentals, 32-bit float targets, and anything before a derivative.
- **Operands:** a candidate stays out when an operand is a value half precision cannot hold. That is a constant
  beyond 65504, or the result of a reciprocal, rsq, division, exp2, pow, log2 or ldexp, also through a select.
  - This matters for the NaN rules: rsq_clamp's max_float would become Inf in 16 bits, and 0 · Inf gives NaN again.
  - The first version without this rule had 291,184 decorations and gave the same −7.8 % registers.
- **What it decorates:** 278,234 RelaxedPrecision in 1,428 of the 2,326 pixel shaders.
- **With NaN clamp/minmax on,** clamp and saturate are two ops (NMax then NMin). Both get the decoration.

### Measured
- **Recipe:** +1.4 % instructions (14 k more `cov` conversions at the 16/32-bit edges), −7.8 % registers. 627
  pixel shaders gain a wave level and 213 lose one.
- **Osaka set:** +0.35 % instructions, −6.7 % registers; 15 of 126 gain a wave level, none lose one.
- **Together with contraction and 0x58:** registers −17.9 %, waves 1,195 up / 292 down.

### Risks (why it is an experiment, not a candidate default)
- **Range:** an fp32 operand the analysis cannot bound (a uniform, an interpolated world position or view depth, a
  float texture) turns into Inf above 65504, and Inf - Inf or 0 · Inf into NaN. View depth in this game's units can
  exceed that (fog maths).
- **Precision:** 11-bit mantissa. Expect banding in fog, sky gradients, HDR scene colour (16F target, then
  tonemapped) and specular highlights.
- **Small values:** the smallest normal fp16 value is 6.1e-5. Smaller products (very dark lighting terms
  multiplied together) lose precision or become 0.

### What a default version would need (design, not done)
1. **A range analysis instead of the operand blacklist.** Keep a value relaxed only when its sources are bounded:
   - texture samples of unorm/snorm/BCn formats (the image's format is known at translation:
     `info.images[i].GetSharp(info)`);
   - vertex colours;
   - constants that fit in 16 bits;
   - min/max/saturate results.
   Uniforms and interpolants would only count once something bounds them.
2. **A per-draw option for 8-bit targets only** (UI, post-process to the back buffer), where banding is impossible
   to see. Skip 16F scene targets.
3. **Phone checks:** NaN view, a sky/fog gradient screenshot pair, GPU time per pass (`BB_GPU_PROFILE`).

## Phone A/B (Poco X6, Turnip; not run)
Every arm compiles its shaders on its first start (expect a slower first load). Use the same spot and camera for
screenshots: a Hanbei close-up (the hair), grass or foliage edges, water, fog or sky, and a battle for fps.

| Arm | env.txt | Cache folder | Look for |
|---|---|---|---|
| A | (nothing) | `CUSA01159` | reference |
| B | `B4S_SHADER_NANSAFE=rsq,minmax,clamp` | `-sh58` | **the hair: black spots back?** If not, legacy can leave the default (−10.5 % FS instructions). |
| C | `B4S_FS_CONTRACT=1` | `-fsc` | NaN spots, alpha-edge speckles; fps/GPU time |
| D | B + C | `-sh58-fsc` | as B and C; the best offline (−19 % FS instructions) |
| E | D + `B4S_FS_RELAXED=1` | `-sh58-fsc-fsr` | banding (fog, sky, highlights), NaN spots; GPU time |
| NaN view | add `B4S_SHADER_NANVIS=1` to B, C, D or E | `-sh5a` / `-sh5b...` | magenta pixels = a NaN or Inf colour export: the quickest NaN check |

- Control (optional): `B4S_SHADER_NANSAFE=0` should bring the black spots back, which shows the spot is visible
  where you look.
- On Mali (PanVK) arms B-D apply the same way; E changes nothing there but the folder.

## Validation (offline)
- **Byte identity:** with no new switch, `b4s-shaderc` from this tree and from HEAD give byte-identical output,
  `failures.txt` included. That holds for the default set, for `B4S_FS_CONTRACT=0 B4S_FS_RELAXED=0`, and for 0x58.
- **spirv-val** (`--target-env vulkan1.3`) is clean: 2,578 of 2,578 for each of `1`, `all`, relaxed, `1` + relaxed,
  0x58 + `1`, 0x58 + `all`, 0x58 + relaxed, 0x58 + `1` + relaxed, 0x79 + `1` and 0x00 + `all`.
- **Turnip compiled every module** of every setting (2,578 of 2,578, no failure).
- **What changes:**
  - `1` changes 2,298 pixel shaders, `all` 2,313, relaxed 1,428.
  - No vertex shader changes.
- **libmain:** see the end of this note.

## Files
- `shader_recompiler/b4s_shader_flags.h`: `B4sPrecisionFlag`, `B4sPrecisionFlagsFromEnv`, `B4sPrecisionFlags`
  (read once, logs one line), the suffixes in `B4sShaderCacheSuffix`.
- `backend/spirv/spirv_emit_context.h`: `b4s_contract`, `b4s_exact`, `b4s_relaxed`, `b4s_relax_inst`.
- `backend/spirv/emit_spirv.cpp`: `B4sMarkExact`, `B4sMarkRelaxed`, `B4sUnboundedForHalf`, `B4sPrecision` (per
  program, before the body is emitted); `Traverse` sets `b4s_relax_inst`.
- `backend/spirv/emit_spirv_floating_point.cpp`: `Decorate` skips NoContraction under the switch; `Relax` on the
  candidate ops.
- `frontend/translate/vector_alu.cpp`: the legacy mad's select after the add under `B4S_FS_CONTRACT`.
- `tools/shader/shaderc/main.cpp`: prints the precision set and the cache suffix. The switches come from the
  environment, as on the device: `B4S_FS_CONTRACT=1 b4s-shaderc ...`.
- The cache folder code (`cache_storage.cpp`, `vk_pipeline_cache.cpp`) already calls `B4sShaderCacheSuffix`, so it
  needed no change.

**Measurement scripts** (not in git; agent scratchpad). The generated SPIR-V and the GCN pack stay in WSL
`~/shaderprec`, outside the repo.
- `local_build.sh`: shaderc, HEAD and this tree.
- `local_mesa.sh`: Turnip and the drm-shim at cc47bb0, without root.
- `local_spv.sh`, `local_stats.sh`, `local_round2.sh`: the settings, spirv-val and `tustats`.
- `sp_sum.py`, `sp_deco.py`: the summaries.

**libmain:**
- **Build:** HEAD e9a4215's `runtime/` with these five translator files on top, on rn4qsla with NDK r28c, in the
  shared tree under the build lock. The tree was restored afterwards.
- **File:** `build/shaderprec/libmain.so`, md5 `15e62bc83c35146132339a5770b3c24e`.
- **Contents:** it holds the `B4S_FS_CONTRACT` / `B4S_FS_RELAXED` strings.
- **Not run on a phone.** Not in an APK.
