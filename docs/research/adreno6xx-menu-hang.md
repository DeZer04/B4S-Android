# Adreno 6xx: device lost at the main menu's first 3D draw (2026-12-07, offline)

**Symptom.** A tester's Poco X3 NFC (Snapdragon 732G, Adreno 618 = a6xx gen1, Android 12, KGSL) loses the
Vulkan device at the main menu scene's first 3D frame, every time. The breadcrumbs always name the same draw:
`indexed draw vs 0000000064c9bb88 ps 00000000bfb438c9, 41 indices x 1 instances`. The Poco X6 (Adreno 710,
a7xx) runs that draw in every menu and battle log.

**Sources.**
- The tester's logs (dev30-dev32 "Kirim Log" zips, kept outside the repo), and the dev31 `hang_shader_*.bin` dumps.
- The Mali-G57 tester's dev30 log, for the dense-arena comparison.
- The game's shader packages (BBGCN002 pack on rn4qsla, `tools/shader/spk_pack.py`) and the PC release's
  recipe (`pc_recipe.zip`).
- The Osaka nDraw pass dump (`build/recomp/passes/pass28.txt`) and the X6 GPU profiles in `build/phone-logs/`.
- Mesa main (27.0-devel, cc47bb0) built on rn4qsla, with Turnip run over the freedreno drm-shim.

Nothing here ran on an Adreno 6xx. The cause below is the best-supported hypothesis, not a confirmed one.
An earlier version of this note blamed the anisotropic sampler. The tester's dev32 runs falsified that, and
the evidence for it is kept below.

## Result

- **Cause (probable):** ir3 emits `getfiberid` into these pixel shaders, an instruction the Adreno 618 does not
  have.
  - **Turnip's own limit:** the a618 is an a6xx gen1. Mesa (`freedreno_devices.py`) sets `has_getfiberid` only
    from a6xx gen4 and on a7xx. So Turnip offers subgroup operations on the a618 in **compute shaders only**:
    vulkaninfo over the drm-shim gives `subgroupSupportedStages = COMPUTE`; the a710 gives all stages.
  - **Our shaders ignore that limit.** The translator emulates GCN's `s_wqm_b64` with Ballot, a quad
    expansion and InverseBallot, which `InverseBallotEliminationPass` turns into the lane id
    (`SubgroupLocalInvocationId`).
  - **ir3 compiles it anyway.** It lowers the lane id to `load_subgroup_invocation` → `getfiberid`, and
    `ir3_compiler_nir.c` only `assert`s `has_getfiberid`. Asserts are compiled out in release drivers, so the
    instruction reaches the a618.
- **Every observation fits:**
  - **Before the hang:** the menu's 2D, post-process and clear pixel shaders the phone ran first have no
    `getfiberid`.
  - **The two hanging draws:** bfb438c9 and d7a84cda both have one. d7a84cda is the draw that hung once the
    first was skipped (dev32).
  - **Later draws:** the next 3D scene shaders have one too (9d080857, 9e305135, e155d349, …).
  - **Overall:** of the PC recipe's 2,326 pixel shaders, compiled for the a618, 2,079 contain `getfiberid`.
  - **Switches that changed nothing:** NaN rules, anisotropy (cap 1x), UBWC, GMEM/sysmem, LRZ, the render size,
    and two Turnip builds. The ir3 path is the same in all of them.
  - **The other GPUs:** the X6's a710 has `getfiberid`.
- **The shaders are otherwise innocent:** short, straight-line programs with no loop.
  - **What this rules out:** a loop cap, a NaN-rule variant or a precision change cannot help.
- **Fix (1ea8103, 2026-12-07):** on a device whose `subgroupSupportedStages` lacks the fragment stage, pixel
  shaders are translated without subgroup operations: `s_wqm_b64` is the identity on its mask.
  - **Switch:** `B4S_FRAG_SUBGROUP=auto|off|on`, default `auto`.
  - **Cache:** such devices get a cache folder of their own (suffix `-nfsg`).
  - **The X6 is unchanged:** its SPIR-V is byte-identical.
- **Withdrawn:**
  - the a6xx anisotropy cap (1b71339), now reverted;
  - the draw skip, whose default has been `none` since 1b71339.
- **New test switch:** `B4S_NO_SPARSE=1` runs the a618's dense buffer arenas on a GPU that has sparse buffers.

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
| d32b game | Mainline Turnip v32 | dev32: B4S_A6XX_SKIP_PS=none, **B4S_MAX_ANISO=1** | #15797 bfb438c9 | 2 lines |
| d32c game-prev / game | Mainline Turnip v32 | dev32: B4S_A6XX_SKIP_PS=none, **TU_DEBUG=noubwc** (game-prev: 128 s before the menu) | #55180 / #11279 bfb438c9 | n/a |

- **What the sessions rule out:**
  - GMEM/sysmem and LRZ;
  - the two Turnip builds;
  - the NaN rules;
  - the menu render size;
  - anisotropy;
  - UBWC.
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

### getfiberid: the a618's shaders compared
Compiled with Turnip/ir3 for the a618, with the same VS and state as below, over the PC recipe:
- **Pixel shaders containing `getfiberid` (and `movmsk.w64`):** 2,079 of 2,326.
- **The menu's pixel shaders, as the X6 profiles name them:**
  - **None:** the clear quad 093b44cd, the 2D/post shaders e9fa0a39, 528e73bf, d281c2ff, 9686d143, 9d863704,
    53bd1f5b, 49b5e3db, 3a063f9c, b97856c4, eef1fbf5, 5c913a50 and the rest of the small ones.
  - **One each:** bfb438c9, d7a84cda, 9d080857, 9e305135, e155d349, ce0a7228, e1e048d4, efb6c833, d4e5bb18,
    944b1a5a and 28731539, the 3D scene's lit materials.
- **The draws named in the breadcrumbs:**
  - The first draw with such a shader is the one that never finishes.
  - The draws before it in the same pass (the clear quad) finish.
- **Where it comes from in our SPIR-V:** `OpGroupNonUniformBallot`, `OpGroupNonUniformInverseBallot` and
  `SubgroupLocalInvocationId`, from the `s_wqm_b64 exec, exec` at the top of the GCN code. It only survives
  where the shader uses the WQM'd mask as a value: here, `s_and_saveexec` for the back-face flip.
- **What Turnip says about the a618** (vulkaninfo, Mesa main, `FD_GPU_ID=618` vs `FD_CHIP_ID=0x07010000`):
  - **Subgroups:** `subgroupSupportedStages` COMPUTE only (a710: all six stages); no QUAD operations;
    `subgroupQuadOperationsInAllStages` false.
  - **Storage:** `storageBuffer8BitAccess` / `storageBuffer16BitAccess` false (the a710 has both).
  - **Other limits:** `maxBoundDescriptorSets` 4 (7), `wideLines` false.
  - The renderer checked none of these. The 8/16-bit storage capabilities are only declared in the modules, not
    used by these two shaders.
- **Not observed directly:** what the a618 does when it meets `getfiberid`. A device loss on the first draw
  with an unknown instruction is consistent with every log.

### Dense arenas (a618, Mali-G57) and sparse arenas (X6)
- **The a618 and the Mali-G57 tester (PanVK) both lack sparse buffers.** Both logs read "dense arenas of 64 MiB,
  blocks of 1024 KiB" and "arena 0x1040000000-0x1048000000 (128 MiB) replaces 1 arenas" at the same point.
  - So arena sizes and guest addresses are the same, and the Mali-G57 plays battles on them.
- **The X6 uses sparse 4 GiB arenas with 16 KiB blocks.**
- **What differs on the a618's side:** the Turnip limits above. Turnip reports `maxStorageBufferRange` 128 MiB
  on a6xx (`max_storage_buffer_range_bytes = 1 << 27`) and `minStorageBufferOffsetAlignment` 4.
- **Kept as a test:** `B4S_NO_SPARSE=1` runs the X6 on dense arenas, so this path can be checked on the X6.

### Translation (b4s-shaderc built from HEAD 72f9b9e, profile turnip-a710)
- The a618's Turnip has the same features as the a710 preset: subgroup size 128, int8/16/64, float16 and no
  barycentrics. So the phone gets the same SPIR-V.
- **SPIR-V for the default set (0x59), `NANSAFE=0` and `all`:** identical apart from the three `NMax`/`FMax`
  of the normal flip. All three are byte-identical to the 2026-12-03 outputs.
- **What the SPIR-V contains:**
  - **Control flow:** one `OpSelectionMerge` (the back-face flip), no `OpLoopMerge`, no `OpImageQuery*`, no
    `RelaxedPrecision` and no 16-bit float.
  - **WQM emulation:** `s_wqm_b64` becomes the usual ballot/inverse-ballot sequence. 2,093 of the recipe's
    2,579 modules have it. That sequence is what turns into `getfiberid` (above).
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
- **The a6xx has a smaller register file,** hence fewer waves.
- **The inverse ballot:** the a6xx builds it from shifts and `sel` (the a7xx uses `getbit`), after `movmsk.w64`
  and **`getfiberid.u32`**. The a618 lacks the latter.
- **The preambles differ in size.**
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

### Anisotropy: why it looked likely, and why it is ruled out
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
- **Falsified (d32b):** with `B4S_MAX_ANISO=1` the same draw hangs. Turnip turns `maxAnisotropy` 1 into
  ANISO_1 with a plain linear filter (`tu_sampler.cc`: `util_last_bit(MIN2(1 >> 1, 8))` = 0).
  - The `Sampler:` line still prints because it reports the game's request.
  - The anisotropic sampler only marks the 3D scene's materials, which are also the first shaders with
    `getfiberid`.
- **UBWC is ruled out too (d32c).**

## The fix
`runtime/gpu/shadps4/shader_recompiler/` and the renderer (commit 1ea8103):
- **`b4s_shader_flags.h`:**
  - **The switch:** `B4sFragSubgroupMode`, read from `B4S_FRAG_SUBGROUP`:
    - `auto` (default): without subgroup operations when the device's `subgroupSupportedStages` lacks the fragment
      stage;
    - `off`: without, on any GPU;
    - `on`: with, on any GPU (the old translation).
  - **The state:** a process-wide `B4sNoFragSubgroups()`, set by `B4sSetNoFragSubgroups()`.
  - **The cache folder:** `B4sShaderCacheSuffix` adds `-nfsg` while it is on. The Profile has no spare byte
    (64 bytes, all used), so the mode is keyed by the folder. The tester's existing cache, with the old SPIR-V,
    is never reused.
- **`frontend/translate/scalar_alu.cpp`, `S_WQM_B64`:** in a pixel shader without subgroup operations, the result
  is its source mask.
  - **Why that is correct:** in Vulkan every running fragment invocation, helpers included, is already in its
    quad's WQM set, so each lane's bit is the same.
  - **The result:** `InverseBallotEliminationPass` folds `InverseBallot(Ballot(x))` to `x`, so no Ballot or
    lane id is left.
- **`vk_instance.h`:**
  - `IsFragmentSubgroupSupported()` reads `vk11_props.subgroupSupportedStages`.
  - `B4S_NO_SPARSE=1` makes `IsSparseBufferSupported()` false, a test for the dense arenas on the X6.
- **`vk_pipeline_cache.cpp`:**
  - It sets the mode before the cache folder is named.
  - It logs one line: `Shaders: pixel shaders without subgroup operations (B4S_FRAG_SUBGROUP=auto; the GPU does
    not offer them in fragment shaders): s_wqm_b64 as the identity, cache folder suffix -nfsg` (or `with ...`).
- **`texture_cache/sampler.cpp`:** back to the e7b7b05 version. `B4S_MAX_ANISO` caps any GPU when set, and
  there is no cap when unset.
- **`tools/shader/shaderc/main.cpp`:** the `--profile turnip-a618` preset, which has no fragment subgroups.

**Verified offline** (b4s-shaderc from this source, the PC recipe's 2,579 modules):
- **turnip-a710 (the X6):** all 2,579 SPIR-V files are byte-identical to before, and so is `failures.txt`. The
  same holds for turnip-a618 with `B4S_FRAG_SUBGROUP=on`.
- **turnip-a618 (or `B4S_FRAG_SUBGROUP=off` on the a710 profile):** 2,093 pixel shaders change. All 2,579
  modules pass `spirv-val --target-env vulkan1.3`, and bfb438c9 and d7a84cda have no subgroup operation left.
- **Compiled with Turnip ir3 for the a618:** none of the 2,326 pixel shaders contains `getfiberid` or `movmsk`
  (2,079 did). bfb438c9 is now 93 instructions and d7a84cda 110.
- **Left over:** 7 pixel shaders keep some other subgroup instruction in SPIR-V, and none of them produces
  `getfiberid`. No vertex shader of the recipe uses subgroup operations.

**Build:** `build/a6xx/libmain.so` is the runtime of 1ea8103 (66356e2 plus these changes), built on rn4qsla by the hotfix pattern.
md5 `915a294e5e0340e8b2f326ec54def35a`, sha256 `32afba6a…bf1f`.

**Workarounds rejected:**
- **A loop cap in translated shaders:** there is no loop in this shader. ir3 finds none in any of the
  recipe's 2,326 pixel shaders either.
- **A NaN-flag variant:** already tested on the phone (0 and all), with no change.
- **Disabling RelaxedPrecision / 16-bit on a6xx:** the SPIR-V has no RelaxedPrecision, and ir3 uses no half
  registers for it.
- **An anisotropy cap:** falsified (d32b).
- **Skipping draws:** the hang moves to the next shader with `getfiberid` (d32). The game would lose its 3D
  scene's lit materials.
- **ir3 debug flags:** `IR3_SHADER_DEBUG=nopreamble` removes the preamble (checked offline: FS 146 → 229
  instructions, no `shps`/`getone`/`stc`) but keeps `getfiberid`. `nodescprefetch` and `noearlypreamble` change
  nothing on the a618.

## Tester steps (Adreno 618, dev34 = this libmain)
Run each as its own start. Put the lines in `/sdcard/B4S/env.txt`, open the main menu (the 3D scene behind it),
and send "Kirim Log".

1. **The fix:** empty env.txt.
   - Expected: no device loss, and the menu's 3D background is drawn.
   - `game.log` has `Shaders: pixel shaders without subgroup operations (B4S_FRAG_SUBGROUP=auto; the GPU does
     not offer them in fragment shaders) ...`.
   - The first start translates the shaders again into the new cache folder.
2. **Control:** `B4S_FRAG_SUBGROUP=on`. This should hang as before, which confirms the cause.
3. If 1 passes, play a battle. The same lit materials are drawn there (Osaka pass 28).

**On the X6:**
- `B4S_FRAG_SUBGROUP=off` runs the new translation (look for back-face or helper-pixel differences).
- `B4S_NO_SPARSE=1` runs the a618's dense arenas.
- With both unset, nothing changes on the X6.

## Tools and files (offline)
- **On rn4qsla, `~/ag/a6xx/`:**
  - `gcn/`: the two programs from the pack, and `ps.dis` / `vs.dis`.
  - `spv-{def,f0,all}/`: b4s-shaderc output for the PC recipe.
  - `spv2-{a710,a618,a618on,a710off}/`: the same with the fix, for the a710 and a618 profiles and both switch
    values.
  - `vi-a618.txt`, `vi-a710.txt`: vulkaninfo over the drm-shim.
  - `ir/`: per-GPU statistics and IR3 assembly.
  - `batch/`: all 2,326 recipe FS for a618 and a710 (`a618-new`: with the fix).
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
- **ir3 debug flags need a fresh cache.** `IR3_SHADER_DEBUG` flags do not change Turnip's `pipelineCacheUUID`,
  so a test with them also needs one, for example
  `BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-t1` (env.txt wins over GameActivity's value).
