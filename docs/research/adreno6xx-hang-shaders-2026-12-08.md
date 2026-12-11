# Adreno 6xx: device lost at changing draws, every Turnip build (2026-12-08, offline)

**Symptom.** Three Adreno 6xx testers lose the Vulkan device after minutes of play, in menus and in battle:

- realme RMX3363 (Snapdragon 778G, Adreno 642L, which Turnip runs with its A635 "Adreno 7c+ Gen 3" entry, a6xx gen4);
- POCO F4 (Snapdragon 870, Adreno 650, a6xx gen3);
- Poco X3 NFC (Snapdragon 732G, Adreno 618, a6xx gen1), before its own getfiberid fix (`adreno6xx-menu-hang.md`).

The Poco X6 (Adreno 710, a7xx) never does.

Nothing here ran on an Adreno 6xx: the owner's phone is an a7xx. The analysis below uses the tester logs, the game's
shaders translated offline, Turnip/ir3 run over the freedreno drm-shim, the driver binaries and Mesa's history. The
cause is the best-supported hypothesis, not a confirmed one. The fix is built as a switch with a fallback, and the
tester run below decides it.

## Result

- **The shaders are not the trigger.** Every program named in the twelve device-lost reports is translated and
  checked:
  - no loop of any kind (no backward branch in GCN, no `OpLoopMerge` in SPIR-V, 0 loops in ir3);
  - no waterfall or `readfirstlane` loop, no subgroup operation left in the pixel shaders (`-nfsg`);
  - no image gather, atomic, store or 64-bit operation, no depth export, and in most of them no discard;
  - the stuck draws differ in every report: the 12 groups name 21 vertex shaders and 45 pixel shaders. The ones that
    recur (VS 64c9bb88, 6634d438, e7ba7e0a; PS 6840e53a) are among the most common programs of the game.
  - `B4S_FRAG_SUBGROUP=off` and `TU_DEBUG=nolrz` changed nothing on the 642L.
- **The hangs behave like a driver or firmware fault that depends on time, not on a draw.** They come after 1.8 to
  17 minutes, at a different place each time, on the same scene that ran fine for minutes before.
- **Every Turnip build the testers used predates Mesa's KGSL and a6xx hang fixes of November and December:**

  | Driver | Mesa | IB1 rollover fix (KGSL `FORCE_32BIT`, 2026-11-12) | D32S8 stencil-toggle quirk (2026-12-02) |
  |---|---|---|---|
  | bundled: Vauzi v4.6 | 6384fd6037, 2026-11-08 | no | no |
  | TurnipZ v0.5.0 | 052b2a04bc (fork) | no | no |
  | Mainline Turnip v32 | 9c7e022677, 26.3-devel | no | no |
  | K11MCH1 R8 | 5ac41be677, 2026-01-08 | no | no |
  | **Vauzi v4.8 regular** | **aef7195d4f, 2026-12-05** | **yes** | **yes** |

  Checked in the binaries themselves: only v4.8 has the strings that came with these fixes (`GPUOBJ_INFO failed`,
  `perfcntrs pass cs`, `QCTDD05884411_stencil_toggle`).
- **The leading suspect is the IB1 4 GiB rollover bug.**
  - Turnip's own comment: "All known firmwares have a bug where preemption can cause the wrong IB contents to be
    fetched if there is 32B rollover (i.e. the IB crosses a 4GB boundary)".
  - Turnip has long allocated its command-stream buffers with `TU_BO_ALLOC_NO_32B_ROLLOVER` to avoid it. On KGSL
    that becomes `KGSL_MEMFLAGS_FORCE_32BIT`, which is bit 32, while `kgsl_gpumem_alloc_id` has a 32-bit flags field.
    So the flag was silently dropped and the workaround never applied on Android until df911094d362 (MR 46114,
    2026-11-12).
  - A hang then needs two chance events: a command buffer whose memory straddles a 4 GiB GPU address, and a
    preemption (the compositor's higher-priority context) while the GPU runs it.
  - That fits every observation: Adreno only through KGSL, random time and draw, every older driver, no shader
    dependence, nothing that the LRZ or subgroup switches touch.
  - KGSL does preempt on these GPUs: the SM8250 kernel (POCO F4, LineageOS `drivers/gpu/msm/adreno-gpulist.h`) lists
    the A650 with `ADRENO_PREEMPTION`, like most a6xx entries.
  - Why the X6 is spared is not known. The likeliest reason is that a7xx KGSL schedules through the GMU rather than
    by ringbuffer preemption.
- **The other a6xx fixes that came in the same window** are in v4.8 too:
  - the stencil-toggle hang on D32S8 in EARLY_Z_LATE_Z (gen1-3);
  - a650 register reads that saw stale values (CP_REG_RMW, WFI added, 1c87c6018706);
  - descriptor sets misaligned after `vkResetDescriptorPool` (cd38201df6d9);
  - the GRAS_MODE_CNTL hang on a650 (761d5c8a54f9; already in v4.6).

  Our draws do not reach the documented D32S8 hazards with an upstream driver: of the hang-group pixel shaders, only
  two can discard, and the game has a single depth-exporting shader. So they are secondary suspects here.
- **TurnipZ on the 642L is a separate fault.** Both TurnipZ sessions stopped about one minute in, at the same group of
  full-screen 2D quads of the main menu (#105857 and #109489, `vs 2ed6c486 / ps 093b44cd` and the post chain after
  it), with or without fragment subgroups. The bundled driver runs that menu for minutes. TurnipZ is a performance
  fork tuned for the 650: don't use it on the 642L.
- **Fix (this build):**
  - With the bundled Turnip chosen, an Adreno 6xx (KGSL chip id `0x06xxxxxx`) now loads a second bundled driver,
    Vauzi v4.8 regular (upstream Mesa of 2026-12-05 plus one gralloc patch, the same maker and variant as the
    bundled v4.6).
  - **Switch:** `B4S_A6XX_DRIVER=auto|bundled|on`:
    - `auto` (default): Adreno 6xx only;
    - `bundled`: the old driver everywhere;
    - `on`: any GPU, to check the build on the X6.
  - **Scope:** the X6 and every non-6xx phone keep v4.6 by construction, and a driver the player picked is left
    alone.
  - **Two diagnostics:**
    - one log line with what KGSL reports (chip id, GMEM size, the model, and whether the kernel preempts);
    - at a device loss, the driver's own last logcat lines in game.log. Turnip says there why it stopped: a failed
      submit, or a KGSL timestamp wait with EDEADLK when the kernel invalidated the context. The tester logs never
      had them.

## Evidence

### The device-lost reports (tester zips, duplicates removed)

`B4S_CRUMB_EVERY=16`: the STUCK draw is the first of a group of 16, and the culprit can be any of them (or a copy,
clear or barrier between them).

| Phone | Session | Driver | Preset | Time | STUCK draw (first of 16) |
|---|---|---|---|---|---|
| 642L | dev41 13:01 prev | bundled v4.6 | Ringan, shadows off | 12.9 min | vs 2ed6c486 / ps 093b44cd |
| 642L | dev41 13:01 | bundled v4.6 | Seimbang, shadows on | 13.4 min | vs bb1e22cb / ps 4b61aa64 |
| 642L | dev45 13:41 | bundled v4.6 | Ringan, shadows on | 2.3 min | vs 2f81eb49 / ps 1c4e6c1f |
| 642L | dev45 15:00 prev | bundled v4.6, `B4S_SRT_FAST=ops` | Seimbang | 1.8 min | vs e7ba7e0a / ps b4712b30 |
| 642L | dev45 15:00 | bundled v4.6, `B4S_SRT_FAST=ops` | Seimbang | 1.9 min | vs c89c7098 / ps a54e687a |
| 642L | dev45 16:15 | TurnipZ, `TU_DEBUG=nolrz` | Seimbang | ~1 min | vs 2ed6c486 / ps 093b44cd (menu) |
| 642L | dev45 16:25 | bundled v4.6, `TU_DEBUG=nolrz` | Seimbang | 3.7 min | vs 6634d438 / ps e6c95e86 |
| 642L | dev45 16:49 prev | TurnipZ, `B4S_FRAG_SUBGROUP=off` | Seimbang | ~1 min | vs 2ed6c486 / ps 093b44cd (menu) |
| 642L | dev45 16:49 | bundled v4.6, `B4S_FRAG_SUBGROUP=off` | Seimbang | 2.8 min | vs 64c9bb88 / ps a8719443 |
| 650 | dev38 15:22 | bundled v4.6 | Tinggi 720p | ~6.5 min | vs 64c9bb88 / ps f25c12fd |
| 650 | dev40 19:29 | bundled v4.6 | Tinggi 720p | ~8 min | vs ac745711 / ps a54e687a (9 instances) |
| 650 | dev40 09:13 | bundled v4.6 | Tinggi 720p | 16.6 min | vs e7ba7e0a / ps e155d349 |

**Notes on the reports:**
- **K11MCH1 R8** on the 642L failed with ErrorOutOfDeviceMemory at the first buffer (not comparable).
- **TurnipZ on the 650:**
  - Sessions of 21, 34 and 44 minutes ran without a device loss.
  - One session had a 3 s stall that recovered.
  - One froze at the end of a match (a label wait, see `gpu-stall-transition-2026-12-08.md`).
- **The 618 (Mainline v32) after its getfiberid fix:** 27, 6.5 and 11.7 minutes without a loss.

**The candidate groups:**
- The 3D groups mix skinned character draws:
  - the vertex shaders read data from textures with `image_sample_l`, most likely bone matrices (e7ba7e0a 12 samples,
    c89c7098 12, 29d86971 6, 263c6c10 6, 6634d438 3);
  - those draws are in 8 of the 10 groups with the bundled driver;
  - the two that have none are the 642L's 16:49 group (all VS 64c9bb88) and the 650's dev38 group.
- **Menu groups (TurnipZ):** 16 full-screen quads of the menu's post chain (2D shaders d5df186b, 19c9b9b5 and
  9458a404 with ps e9fa0a39, b5016644, 03733291, 9d863704, 3a063f9c, 53bd1f5b, 5c913a50, c12e5b8f and d8c44622).

### The programs (GCN from the game's packs, `tools/shader/spk_pack.py`; disassembly `gcndis`)

All 66 programs named in the groups were taken from the BBGCN002 pack, which is the same code as the
`hang_shader_*.bin` dumps.

| Feature | Programs with it (of 66) |
|---|---|
| backward branch (loop) | 0 |
| `v_readfirstlane` | 0 |
| image gather, image store or atomic, buffer store or atomic, LDS | 0 |
| depth export (EXP to MRTZ) | 0 |
| `image_sample_l` in a vertex shader (vertex texture fetch) | 9 of 21 VS |
| `s_wqm_b64` in a pixel shader | 42 of 45 PS |
| `v_readlane_b32` (SGPR spills into VGPR lanes, resolved at translation) | 17 PS |

**SPIR-V** (`b4s-shaderc`, the PC release's recipe):
- **Coverage:** 48 of the 66 programs, with the a710 profile and the no-fragment-subgroup (`-nfsg`) profile that the
  650 and the 642L with `off` use.
- **Pixel shaders:** no `OpLoopMerge`, `OpKill`, `OpImageGather`, atomic, `OpImageWrite` or stencil export.
- **Discard:**
  - Only f3557453 and 2902e39e of the hang-group pixel shaders use `OpDemoteToHelperInvocation`.
  - Over the whole recipe, 879 of 2,326 pixel shaders can discard.
  - One pixel shader of the whole recipe writes `FragDepth` (a9961175).

### ir3 on the a6xx generations (Turnip over the drm-shim, Mesa cc47bb0 of 2026-12-03)

The 31 hang-group pixel shaders were compiled with VS 64c9bb88, a triangle strip, D32S8 and one RGBA8 target.

| | a618 / a640 (gen1/2) | a650 (gen3) | a635 = 642L (gen4) | a660 (gen4) | a710 |
|---|---|---|---|---|---|
| shaders with 48 registers | 16 of 31 (4 waves) | 16 of 31 (2 waves) | 0 (16 at most) | 0 | 0 |
| shaders spilling to private memory (`stp`/`ldp`) | 7 | 7 | 0 | 0 | 0 |
| loops | 0 | 0 | 0 | 0 | 0 |
| `getfiberid` (`-nfsg` SPIR-V) | 0 | 0 | 0 | 0 | 0 |

- **Spills:** 0182621d, 4b7a3535, 53ab6754, 9c55efcb, a8719443, c514c77f, e155d349 (20 to 87 spill stores each). The
  same happens with and without `requiredSubgroupSize`.
- **Where the a6xx generations differ (likely):** gen1-3 lack `has_isam_v` and `has_ssbo_imm_offsets`, which gen4
  has, so every buffer read needs its own address registers. These pixel shaders read their constants that way.
- **Why the spills are not taken as the cause:**
  - The 642L (gen4) hangs without any spill.
  - The 618 (gen1) spills the same way and runs.
  - They are a performance note for the 650 and 618 (2-4 waves per SP).
- **Turnip reports `requiredSubgroupSizeStages` = FRAGMENT | COMPUTE** on every generation. The renderer passes
  `requiredSubgroupSize` 64 to the vertex stage too (`vk_graphics_pipeline.cpp`).
  - That is invalid usage, but harmless on Turnip: ir3 never doubles the wave size of geometry stages.
  - Left as it is so the X6's pipelines don't change.

### Device setup on the a6xx phones (game.log)

- **Sparse:** no sparse buffers on any of the three (dense arenas of 64 MiB). The X6 has sparse buffers, but the
  Mali-G57 tester that plays fine runs on dense arenas too, so this alone is not it.
- **Features:** robustness2 (robustBufferAccess2, nullDescriptor) is on. `VK_EXT_graphics_pipeline_library` is
  offered and not used. Color-only attachment feedback loops (never depth).
- **GPU name:** the 642L shows up as "Adreno 7c+ Gen 3" (chip id 0x06030500, A635 entry: GMEM 512 KiB, 2 CCUs). Turnip
  takes the real GMEM size from KGSL. The new KGSL line records it, and also says whether the 642L kernel preempts.

## Upstream

The Mesa history from 2026-09 to 2026-12-08 under `src/freedreno` (GitLab API), as it touches a6xx hangs.

| Commit | Date | What | In v4.6 | In v4.8 |
|---|---|---|---|---|
| 761d5c8a54f9 | 10-21 | a6xx GRAS_MODE_CNTL = 2: a650 hangs in Halo MCC and Ark (#16389) | yes | yes |
| 1c87c6018706 | 11-09 | WFI before CP_REG_RMW/REG_TO_SCRATCH (a650 read stale registers) | no | yes |
| df911094d362 | 11-12 | KGSL: pass `FORCE_32BIT` (IB1 4 GiB rollover workaround never applied) | no | yes |
| cc656a6ce1ec | 11-12 | rollover avoidance only for IB1 BOs | no | yes |
| cd38201df6d9 | 11-19 | descriptor sets misaligned after `vkResetDescriptorPool` | no | yes |
| 09a0d20517e4 | 11-19 | descriptor set use-after-free | no | yes |
| 15d4459ec6d6 | 12-02 | QCTDD05884411: two EARLY_Z_LATE_Z draws on D32S8 that differ in stencil test hang (gen1-3) | no | yes |
| d4fa0bb9b6f6 | 12-07 | DRAW_INDIRECT_MULTI with an empty draw hangs a630_sqe firmware in GMEM (618, 640) | no | no |

**Open and newer items:**
- **MR 46926 (open):**
  - Narrows the old D32S8 discard workaround after fuzzing on A630 and A660: "All A6XX may hang in sysmem with
    EARLY_Z_LATE_Z, D32_SFLOAT_S8_UINT, FS that may kill fragments, and stencil test without depth test".
  - Some community builds dropped that workaround entirely for speed (Banners-Turnip release notes). Builds that do
    hang on alpha-tested stencil-only draws.
- **Newer builds:** Banners-Turnip publishes daily builds of Mesa main (20261208 = 1b3cfd4). It patches the D32S8
  workaround, so v4.8 regular is the cleaner choice.

## The change

`runtime/b4s/vk_driver.c` (dev46 base; new blocks marked "B4S, 2026-12-08"):
- **`kgsl_chip_id()`** opens `/dev/kgsl-3d0` once, before any driver loads.
  - It reads `KGSL_PROP_DEVICE_INFO` and logs `KGSL: chip id 0x..., gpu id ..., GMEM ... KiB, model ..., preemption
    ...`, from `/sys/class/kgsl/kgsl-3d0/{gpu_model,preemption}` where readable.
  - It returns 0 on a phone without KGSL (Mali).
- **`a6xx_driver()`**, `B4S_A6XX_DRIVER=auto|bundled|on`:
  - **When:** only when `B4S_GPU_DRIVER` is the bundled `files/gpu_driver/libvulkan_freedreno.so`, and, under `auto`,
    on chip id `0x06xxxxxx`.
  - **Where it comes from:** the APK carries the a6xx driver as `lib/arm64-v8a/libvulkan_freedreno_a6xx.so`, so the
    package manager puts it in nativeLibraryDir.
  - **Where it loads from:** it is copied to `files/gpu_driver/a6xx/libvulkan_freedreno.so` (again when the APK's copy
    is newer or of another size), where libadrenotools loads drivers from, with its own driver-cache (redirect)
    folder.
  - **Fallbacks:** without the file in the APK, or if the copy fails, the bundled one is used, with a log line.
- **`b4s_vulkan_driver_log()`** runs `logcat -d -t 600 --pid=<own pid>` once at a device loss. It prints the last 40
  lines that are not the runtime's own (tag `B4S/...`) under "Driver log at the device loss".
  - It is called from `Vulkan::Breadcrumbs::ReportDeviceLost` (`vk_breadcrumbs.cpp`) after the breadcrumbs and
    checkpoints.

**Unchanged:** the shader recompiler, the pipeline state, the Java launcher (it still names the driver "bundled
Turnip"; game.log has the real one: the KGSL line, the a6xx driver line, and `Mesa 27.0.0-devel (git-aef7195d4f)` in
the GPU line).

**Launcher follow-up (owner's decision, not done):**
- either v4.8 for every GPU after an X6 check;
- or an "Adreno 6xx" entry in the driver list.

## Build and checks

- **Build:**
  - rn4qsla `~/ag/a6xx47/dev46a6`, from `b4s_audio46_base.tar` + `b4s_dev46_overlay.tar` + this overlay;
  - NDK r28c, under the shared build lock;
  - libmain md5 `0cc16c63f413275dc92952fd3b752671` (dev46's is `42aac94e…`). No new warning in the two files.
- **APK:** the dev46 APK with libmain replaced and `lib/arm64-v8a/libvulkan_freedreno_a6xx.so` added (Vauzi v4.8
  regular, `Turnip-710-720-722-v4.8.zip` sha256 `89de4fd8…69fe`, .so sha256 `9180c38a…3336`). It is zipaligned and
  signed with the debug key (the same certificate as dev46, c0bebd10…): `build/apk/b4s-0.1.3-dev46-a6xx47-android-arm64.apk`, sha256 `1c16b680bb6b4a610cba23f73b6b74d455b86269debbf7e14ef1ff3ed28ec46c`.
- **Poco X6 (a710) regression check:** pending. The owner had the phone while this was written.
  - The script is ready: `poco_check.sh` in the session scratchpad's `a6xx47/`. It takes the lock, runs two
    `menu_bench.sh` arms (default, which must keep v4.6 and only add the KGSL line; and `B4S_A6XX_DRIVER=on`, v4.8 on
    the a710), then restores the dev46 APK and env.txt.
  - With the default, nothing changes on the X6 by construction: the a6xx path needs chip id `0x06xxxxxx`.

## Tester steps

**realme RMX3363 (642L)**, and the same for the POCO F4 (650):

1. **Install** the APK over dev46 (the data stays).
2. **Driver:** in the launcher, choose "bundled" (not TurnipZ).
3. **env.txt:** exactly one line, `B4S_CRUMB_EVERY=1` (remove `B4S_FRAG_SUBGROUP=off` and `TU_DEBUG`).
4. **First start:** the shaders are created again for the new driver (a longer first start).
5. **Play** the preset of the last runs (Seimbang, shadows off): at least 10 minutes in the menus, then battles, 30
   minutes or more in all. With v4.6 the 642L never passed 15 minutes.
6. **Kirim Log**, also when nothing went wrong. game.log must show:
   - `KGSL: chip id 0x06030500 ...` (the preemption field matters);
   - `the APK's a6xx Turnip ... instead of the bundled one`;
   - `Mesa 27.0.0-devel (git-aef7195d4f)`.
7. **If it still loses the device:** the log now names the exact draw and has the "Driver log at the device loss"
   block. A control run with `B4S_A6XX_DRIVER=bundled` and `B4S_CRUMB_EVERY=1` follows (the old driver, exact
   markers).

**Reading the result:**
- **No loss in 30+ minutes, where v4.6 always lost the device:** the driver fixes are it. Make v4.8 (or newer) the
  a6xx default in the launcher.
- **Still lost with v4.8:**
  - Compare the driver log (EDEADLK, a fault), the KGSL preemption field and the exact draw.
  - The next suspect is the IB1 address range itself. A Mesa build with `TU_DEBUG` / IR3 flags, or a forced sysmem
    run (`TU_DEBUG=sysmem`), separates GMEM from the rest.

## What remains uncertain

- **No confirmation on an a6xx:** that the rollover bug is what hangs these phones. Whether the 642L's kernel
  (SM7325) preempts is not known yet (the new KGSL line will say). The 650's kernel source has preemption on.
- **No hardware data:** the logs have no kernel fault information: no `dmesg` without root, no GPU snapshot.
- **The X6's immunity** is explained by a guess (GMU scheduling on a7xx), not a measurement.
- **The X6 check of v4.8 itself** (`B4S_A6XX_DRIVER=on`) is pending.
- **The TurnipZ menu hang on the 642L** is not explained. It is a fork without source.
- **The 618/640 (gen1/2) DRAW_INDIRECT_MULTI fix** of 2026-12-07 is not in v4.8. If the game issues indirect draws with
  zero vertices, those phones need a newer build.

## Tools and files

- **Logs:** tester zips in `F:\log sumeragi\tester\<GPU - device>\`.
- **On rn4qsla, `~/ag/a6xx47/`:**
  - `gcn/`: the 66 programs from the pack, with `gcndis` listings;
  - `feat.py` / `feat.txt`: the GCN feature scan;
  - `expscan.py`: export targets;
  - `spv/` and `spvn/`: the recipe SPIR-V, a710 and `-nfsg`;
  - `dis/`: `spirv-dis` of the whole `-nfsg` recipe;
  - `ir/<gpu>/`: ir3 statistics and assembly for a618, a640, a650, a635, a660 and a710;
  - `stats.py` / `regs.py`: the tables above;
  - `dev46a6/`: the build.
- **In the session scratchpad:**
  - `a6xx47/mesa_up/`: Turnip sources at 6384fd6037 and at main;
  - `a6xx47/drv/`: the community driver zips;
  - `a6xx47/vauzi48/`: the v4.8 zip;
  - `a6xx47/repack_add.py`: the APK repack with an added library.
- **Game data:** everything derived from it (GCN, SPIR-V, the hang dumps) stays on rn4qsla or in the scratchpad,
  never in git.
