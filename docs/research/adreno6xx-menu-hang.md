# Adreno 6xx: device lost at the main menu's first 3D draw (2026-12-07, offline)

**Symptom.** A tester's Poco X3 NFC (Snapdragon 732G, Adreno 618 = a6xx gen1, Android 12, KGSL) loses the
Vulkan device at the main menu scene's first 3D frame, every time. The breadcrumbs always name the same draw:
`indexed draw vs 0000000064c9bb88 ps 00000000bfb438c9, 41 indices x 1 instances`. The Poco X6 (Adreno 710,
a7xx) runs that draw in every menu and battle log.

**Sources.**
- The tester's logs (dev30 and dev31 "Kirim Log" zips, kept outside the repo), and the dev31 `hang_shader_*.bin` dumps.
- The game's shader packages (BBGCN002 pack on rn4qsla, `tools/shader/spk_pack.py`) and the PC release's
  recipe (`pc_recipe.zip`).
- The Osaka nDraw pass dump (`build/recomp/passes/pass28.txt`) and the X6 GPU profiles in `build/phone-logs/`.
- Mesa main (27.0-devel, cc47bb0) built on rn4qsla, with Turnip run over the freedreno drm-shim.

Nothing here ran on an Adreno 6xx. The cause below is the best-supported hypothesis, not a confirmed one.

## Result

- **The shaders cannot hang by themselves.** Both are short, straight-line programs with no loop and no
  data-dependent branch. Details:
  - **Pixel shader:** spherical-harmonics ambient light × one texture × vertex colour.
  - **Vertex shader:** a plain transform.
  - **ir3 for the a618:** the same as for the a710 apart from register allocation: 0 loops, no
    half-precision registers, no spills.
  - **Rank:** among the 2,326 pixel shaders of the PC recipe, compiled for the a618, this one is in the simplest
    11 % by instructions, preamble, constants and registers.
  - **What this rules out:** a loop cap, a NaN-rule variant or a precision change cannot help.
- **What is special about the draw is its sampler.** It is the first draw of the session that samples with
  an **anisotropic** filter (AnisoLinear min filter, linear mips, 16x). In all 9 hang sessions, the renderer's
  one-time line `Sampler: game uses min filter 3, mip filter 2, anisotropy 16x` is printed 2-5 log lines before
  the breadcrumbs. On the X6 that single draw costs 0.9-1.0 ms at 640x360 and 2.2-2.6 ms at 1080p, far too
  much for 39 triangles of a plain shader. That is what 16x anisotropic taps over a surface seen at a grazing
  angle cost.
- **The skip moved the hang to the next anisotropic draw.** dev32 skips bfb438c9 (e7b7b05). The skipped draw
  returns before its samplers are bound, so the `min filter 3` line moved too: it is printed by the next menu
  draw (vs b210e174, ps d7a84cda, also 41 indices). That draw is the one that hangs, 5 lines later
  (`#14317 STUCK`). So the hang follows the first anisotropic sampler, whichever shader uses it.
- **Hypothesis:** Turnip on an Adreno 618 hangs the texture pipe on this anisotropic sample. Possible
  triggers: the hardware texture prefetch that ir3 makes of it, the texture's format or size, or the texture
  coordinates' derivatives. All three are inferred.
- **Fix (this change):** anisotropic filtering is off on an Adreno 6xx unless `B4S_MAX_ANISO` says otherwise
  (`texture_cache/sampler.cpp`, `AnisoCap`). Other GPUs are unchanged.
- **The stop-gap is now off:** `B4S_A6XX_SKIP_PS` (e7b7b05) skipped the draw on a6xx. Since 1b71339 it
  defaults to `none` and stays as a test switch (hex hash list, or `force`).

## Evidence

### The hang sessions
All on the same phone (`M2007J20CG`, Adreno 618, Android 12), app 0.1.3-dev30/dev31:

| log | driver | env.txt / preset | stuck draw | anisotropic-sampler line before the breadcrumbs |
|---|---|---|---|---|
| d30 game | bundled Turnip, Mesa 27.0-devel 6384fd6037 | none; Super Ringan, B4S_FPS30 | #16768 bfb438c9 | 3 lines |
| d30c game-prev | Mainline Turnip v32, Mesa 26.3-devel 9c7e022677 | none | #12345 bfb438c9 | 2 lines |
| d30c game | Mainline Turnip v32 | TU_DEBUG=sysmem,nolrz | #11325 bfb438c9 | 2 lines |
| d30d game-prev | Mainline Turnip v32 | B4S_SHADER_NANSAFE=0 (cache `-sh00`) | #13207 bfb438c9 | 2 lines |
| d30d game | Mainline Turnip v32 | B4S_SHADER_NANSAFE=all (`-sh79`) | #13760 bfb438c9 | 5 lines |
| d31 game-prev / game | Mainline Turnip v32 | NANSAFE=all | #11966 bfb438c9 | 5 lines |
| d31b game-prev / game | Mainline Turnip v32 | Kustom 480p (no --menu-res, 1080p menu scene), NANSAFE=0 | #13985 bfb438c9 | 5 lines |
| d32 game | Mainline Turnip v32 | dev32: bfb438c9 skipped | #14317 **d7a84cda** (vs b210e174) | 5 lines (printed by this draw) |

- **What the sessions rule out:**
  - GMEM/sysmem and LRZ;
  - the two Turnip builds;
  - the NaN rules;
  - the menu render size.
- **The draw before it finishes:** the stuck draw follows `draw vs 2ed6c486 ps 093b44cd, 4 vertices` (the
  pass's clear quad), and the breadcrumbs show that one finished.
- **Which draw printed the line:** the sampler line is printed when a draw that uses the sampler is bound. The
  bfb438c9 draw samples exactly one texture with one sampler. That the line belongs to this draw rather than one
  of the 170-240 draws recorded after it is inferred, but the line appears once per session, always just before
  the loss.
- **Earlier sampler kinds don't enable anisotropy.** Before this line the session printed only
  `min filter 0, mip filter 1` (point) and `min filter 1, mip filter 2` (bilinear). Their ratio field reads 16x,
  but with a non-anisotropic min filter the runtime enables no anisotropy, unless the mag filter is anisotropic.
  The print does not show the mag filter.
- **No forcing on Android:** the Android default forces no anisotropy (`BB_ANISO` 0, basara.ini
  `anisotropy` 0), so nothing before this draw sampled anisotropically (inferred).

### The guest code
- **Identity:**
  - `hang_shader_00000000bfb438c9.bin` (dev31) matches the pack's code for ps bfb438c9: 480 bytes, md5
    `5708492f…`.
  - `hang_shader_0000000064c9bb88.bin` matches vs 64c9bb88: 636 bytes, md5 `029b2b43…`.
  - Both end in their `OrbShdr` footers (at +544 and +704).
  - So the game files give the exact shader the phone ran.
- **Where the shaders are used:**
  - ps bfb438c9 is in `root`, m024, m036 and m037.
  - vs 64c9bb88 is in 54 packages.
  - The same pair is also drawn in battle (Osaka pass dump, pass 28).
- **Bindings (pass 28):**
  - PS: CB slots 0-4 (288, 32, 128, 160 and 16 bytes), texture slot 0 and sampler slot 0.
  - VS: CB slots 0-2.
  - Vertex layout: position R32G32B32 float, two 8-bit snorm ×4, a half2 texcoord and two 8-bit unorm ×4, in one
    32-byte stream.
- **Pipeline key** (PC recipe, `g_0x877bd60873a67849.key`, VS permutation 0):
  - topology: triangle strip, so 41 indices give 39 triangles;
  - depth: D32 float + S8 with depth clamp on;
  - colour: one R8G8B8A8 unorm target;
  - no blending.

**Pixel shader** (GCN, disassembled with the runtime's own decoder, `gcndis` below):
- `s_wqm_b64 exec`.
- Three normal components are interpolated, and `v_cmp_eq_i32 vcc, 0, v2` tests front-facing.
- `s_and_saveexec` flips the normal for back faces (`v_max_f32 -x, -x`).
- One `image_sample` with the interpolated UV (implicit LOD, in uniform control flow).
- Normalize: `v_sqrt`, `v_max 1e-6` and `v_rcp`.
- 9-coefficient SH evaluation from CB0 (`s_buffer_load_dwordx8` ×3, dwordx4).
- × texture × vertex colour × CB scalars.
- `v_cvt_pkrtz_f16_f32` and one compressed export.
- 61 instructions, no branch.

**Vertex shader:**
- `s_swappc` into the fetch shader.
- World transform (3x4 from CB) and view-projection (4x4).
- Normal and tangent normalized with `v_rsq_clamp`.
- Texcoord pass-through, and eleven parameter exports.
- No branch.

### Translation (b4s-shaderc built from HEAD 72f9b9e, profile turnip-a710)
- The a618's Turnip has the same features as the a710 preset: subgroup size 128, int8/16/64, float16 and no
  barycentrics. So the phone gets the same SPIR-V.
- **SPIR-V for the default set (0x59), `NANSAFE=0` and `all`:** identical apart from the three `NMax`/`FMax`
  of the normal flip. All three are byte-identical to the 2026-12-03 outputs.
- **What the SPIR-V contains:**
  - **Control flow:** one `OpSelectionMerge` (the back-face flip), no `OpLoopMerge`, no `OpImageQuery*`, no
    `RelaxedPrecision` and no 16-bit float.
  - **WQM emulation:** `s_wqm_b64` becomes the usual ballot/inverse-ballot sequence. 2,093 of the recipe's
    2,579 modules have it, so it is not special.
  - **Texture:** one `OpImageSampleImplicitLod`, after the merge.

### ir3 on the a618 and the a710
**Method.** `tuc` (below) creates a graphics pipeline from the VS + FS SPIR-V with this draw's state:
- triangle strip, D32S8 with depth clamp, one RGBA8 target;
- `requiredSubgroupSize` 64, as `vk_graphics_pipeline.cpp` sets.

It reads `VK_KHR_pipeline_executable_properties` (statistics and IR3 assembly), with Turnip over the drm-shim:
`FD_GPU_ID=618` for the a618, `FD_CHIP_ID=0x07010000` for the a710.

| FS, default set | a618 | a710 |
|---|---|---|
| instructions (nops) | 146 (29) | 125 (13) |
| full / half registers | 19 / 0 | 11 / 0 |
| max waves per core | 10 | 16 |
| loops | 0 | 0 |
| spills (STP/LDP) | 0 | 0 |
| preamble instructions | 157 | 73 |
| texture prefetch | 1 (`@tex ... opc=sam`, bindless) | 1 |
| NANSAFE=0 / all | 146 instructions, 0 loops | 125 instructions, 0 loops |

- **Main body:** after the preamble (`shps`/`getone` … `shpe`), both are straight-line ALU with no branch.
- **The texture sample:** on both GPUs ir3 turns it into an FS texture prefetch, which the hardware issues
  before the shader starts. So the shader's own instructions contain no texture fetch, and no derivative
  is taken in non-uniform control flow.
- **The differences are generational only:**
  - The a6xx has a smaller register file, hence fewer waves.
  - The a6xx builds the inverse ballot from shifts and `sel`, where the a7xx uses `getbit`.
  - The preambles differ in size.
- **The VS:** 81 instructions on the a618, 0 loops.

**Distribution over the recipe's 2,326 pixel shaders** (same VS, same state):

| a618 | bfb438c9 | min | median | max | shaders below it |
|---|---|---|---|---|---|
| instructions | 146 | 1 | 486 | 1487 | 256 |
| preamble instructions | 157 | 0 | 580 | 14470 | 256 |
| const file (vec4) | 20 | 0 | 40 | 120 | 257 |
| registers | 19 | 0 | 48 | 48 | 257 |
| texture prefetches | 1 | 0 | 1 | 4 | 212 (1,019 have exactly 1) |
| loops | 0 | 0 | 0 | 0 | none of the 2,326 has a loop |

### Why the sampler
- The draw is the first anisotropic sample of the session (above).
- **Its cost on the X6 fits anisotropic sampling.** The pass with only this draw costs 0.9-1.0 ms at
  640x360 (`20261207-sr-*-gp*` logs). The pass with the 7-draw scene geometry costs 0.35-0.4 ms, and the
  clear quad pass 0.2 ms. A 39-triangle strip with this shader is only that expensive if each pixel takes
  many texture taps: 16x anisotropic with linear mips is up to 32 bilinear taps, which fits a ground plane
  seen at a grazing angle (inferred).
- **What fits the sampler explanation:**
  - The sampler is fixed-function state, the same in every NaN-rule variant.
  - The hang does not move with GMEM/sysmem, LRZ or the render size.
  - Two Turnip builds behave the same.
- **What it does not explain:** why the a618 hangs. Mesa has no anisotropy workaround for a6xx
  (`tu_sampler.cc`: ratio → `A6XX_TEX_SAMP_0_ANISO`, the same as for a7xx), and VK-CTS anisotropy tests pass on
  Mesa's a618 CI. So the trigger is likely a combination; the candidates are listed in the Result.
- **Not ruled out:** something in the texture itself, such as UBWC (`TU_DEBUG=noubwc`), or something else in
  the draw's state. The tester steps below separate these.

## The fix
`runtime/gpu/shadps4/video_core/texture_cache/sampler.cpp`, `AnisoCap()`:
- **Cap rule:**
  - When `B4S_MAX_ANISO` is set, it caps every GPU's anisotropy at its value, as before (1 = none).
  - When it is unset and the device name's model after "Adreno" is 600-699, the cap is 1: anisotropy off, with
    one log line, `<device> (Adreno 618): anisotropic filtering off (B4S_MAX_ANISO=<n> sets a cap; ...)`.
  - When it is unset on any other GPU there is no cap, so the X6/Adreno 710 is unchanged.
- **Scope:** the sampler cache is the only place guest samplers are created, so every draw (PM4 and nDraw) is
  covered.
- **What "capped at 1" does:** the sampler keeps `anisotropyEnable` with `maxAnisotropy = 1`. Turnip then
  programs ANISO_1 and a plain linear filter, which is the same as anisotropy off.
- **Cost on a6xx:** surfaces at grazing angles (ground, walls) look blurrier than with the game's 16x. A tester
  run with `B4S_MAX_ANISO=4` / `8` shows whether a partial cap is safe; if so, raise the a6xx default.
- **Skip default:** `B4S_A6XX_SKIP_PS` (vk_rasterizer.cpp) defaults to `none` since the cap (1b71339). It
  stays as a test switch: a comma-separated hex list of pixel-shader hashes, or `force`.
- **Build:** `build/a6xx/libmain.so` is HEAD 1b71339's runtime (the cap plus skip `none`), built on rn4qsla by the
  hotfix pattern. md5 `b99b2b85aebf215534de31cb0d4a725c`, sha256 `ba4e2f20…faf3`.

**Workarounds rejected:**
- **A loop cap in translated shaders:** there is no loop in this shader. ir3 finds none in any of the
  recipe's 2,326 pixel shaders either.
- **A NaN-flag variant:** already tested on the phone (0 and all), with no change.
- **Disabling RelaxedPrecision / 16-bit on a6xx:** the SPIR-V has no RelaxedPrecision, and ir3 uses no half
  registers for it.
- **Skipping the draw:** the stop-gap of e7b7b05 (`B4S_A6XX_SKIP_PS`). It hid part of the menu background, this
  pair is also drawn in battle (Osaka pass 28), and on dev32 the hang simply moved to the next anisotropic draw.

## Tester steps (Adreno 6xx phone, a build from 1b71339 on)
Run each as its own start. Put the lines in `/sdcard/B4S/env.txt`, open the main menu (the 3D scene behind it),
and send "Kirim Log".

1. **The fix:** no lines (empty env.txt).
   - Expected: no device loss, and the menu's 3D background is complete.
   - `game.log` has the line `... (Adreno 618): anisotropic filtering off`.
2. **Control:** `B4S_MAX_ANISO=16`. This confirms the cause; expect the old hang.
3. **A safe partial cap:** `B4S_MAX_ANISO=4`, then `B4S_MAX_ANISO=8`.
4. **Only if step 1 still hangs:** `TU_DEBUG=noubwc`. As a last resort, also add
   `B4S_A6XX_SKIP_PS=bfb438c9,d7a84cda`.

**On dev32** (the skip, without `AnisoCap`), the same test needed `B4S_A6XX_SKIP_PS=none` plus `B4S_MAX_ANISO=1`.

**Results:**
- If step 1 passes and step 2 hangs, the cause is confirmed.
- If step 3 passes at 4 or 8, make that the a6xx cap in `AnisoCap`.

## Tools and files (offline)
- **On rn4qsla, `~/ag/a6xx/`:**
  - `gcn/`: the two programs from the pack, and `ps.dis` / `vs.dis`.
  - `spv-{def,f0,all}/`: b4s-shaderc output for the PC recipe.
  - `ir/`: per-GPU statistics and IR3 assembly.
  - `batch/`: all 2,326 recipe FS for a618 and a710.
  - `tuc.cpp`: the Vulkan pipeline-statistics tool, built against the system loader.
  - `src/B4S-Android/tools/shader/shaderc/gcndis.cpp`: the GCN listing tool, built next to b4s-shaderc in
    `build-shaderc/`.
- **Commands:**
  - `FD_GPU_ID=618 LD_PRELOAD=<mesa>/build-tu/src/freedreno/drm-shim/libfreedreno_noop_drm_shim.so
    VK_ICD_FILENAMES=<mesa>/build-tu/src/freedreno/vulkan/freedreno_devenv_icd.x86_64.json ./tuc vs.spv fs.spv
    out/prefix --sg64`
  - Use `FD_CHIP_ID=0x07010000` for the a710.
  - With `@list` instead of `fs.spv`, a list of `fs.spv prefix` lines is compiled in one device.
  - The Mesa tree is `~/ag/recomp/lift/mesa`.
- **Game data:** everything derived from the game (GCN, SPIR-V, the hang dumps) stays on rn4qsla or in the
  session scratchpad, never in git.
- **ir3 debug flags are not a test here.** `IR3_SHADER_DEBUG` flags do not change Turnip's
  `pipelineCacheUUID`, so with a warm `pipeline.bin` they have no effect on pipelines already in the driver
  cache.
