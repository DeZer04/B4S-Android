# PS3 version, P0 results (2026-11-25)

The question: would a port of the **PS3 version** (BLJM61248) run better on the Poco X6 than
the PS4 port? The agreed plan has three stages:

- **P0:** analysis on the PC (this document).
- **P1:** a CPU gate on the X6.
- **P2:** an RSX renderer, only if P1 wins.

Tools and data are in `F:\basara_work\ps3` (outside this repo):

| Folder | Contents |
|---|---|
| `tools/` | The scripts used here |
| `disc/BLJM61248/` | The playable disc layout |
| `eboot/EBOOT.elf` | The decrypted EBOOT |
| `rpcs3/` | RPCS3 v0.0.43-20662 with firmware 4.93 |
| `recomp/EBOOT/` | The ps3recomp loader output |

## Verdict so far

**The PS3 version runs correctly** in RPCS3 on this PC, Osaka battle included, at a locked 60 fps.

**Its CPU load under emulation is about 4 fast x86 cores** when the threads are free to spread.
Pinned to 4 E-cores, it still holds 47 fps (below). ARMSX3's own guidance puts the floor at a
Snapdragon 8 Gen 1.

**It is lighter on the GPU side:**
- 720p, with RSX-era assets and shaders.
- Data is 17.4 GiB instead of ~28 GiB.

That matters, because on the X6 the PS4 port is limited by the renderer and the GPU, not by game
code. The game code under FEX is about half a core; see `phase3-renderer.md`.

**Porting it means rebuilding everything the PS4 port already has.** That covers:
- 4.5M PPC instructions;
- the SPU programs and SPURS;
- the RSX renderer;
- about 135 missing HLE functions.

**Update, same-PC comparison.** On the same PC and the same battle moment, the PS3 version
needs about half the GPU work (40 W against 74 W). Pinned to 4 E-cores, it still runs faster even
emulated: 47 fps against the PS4 port's 37. See "Same battle, both versions, same PC" below.

Recommendation: no port work yet, but the PS3 path is now worth the cheap P1 test. Run ARMSX3
(the Android build of RPCS3) on the X6 in the same Osaka battle. That shows directly where the PS3
version stands against the PS4 port's 19 fps.

## The game files

The user supplied `Sengoku Basara 4 Sumeragi [BLJM61248]-[GO] Part1..7.pkg`. These are debug
PKGs, about 19 GB in total.

| Part | Contents |
|---|---|
| 1-5 | Game data, content ID NPJB61248 |
| 6 | Metadata and `LIC.EDAT` |
| 7 | The official v1.02 patch, plus costume and BGM DLC (BLJM61248) |

- All parts are complete. The SHA-1 footers match, except Part 6, which has no footer; that is
  normal for its packager.
- The EBOOT is the disc v1.02 build, resigned as NPDRM with a **free** license, so no `.rap` is
  needed. The DLC EDATs are free-license too.

Two problems had to be fixed to boot it:

1. **Disc check.** The EBOOT checks `/dev_bdvd/PS3_GAME/USRDIR` ten times, 0.5 s apart, then calls
   `_sys_process_exit(1)`.
   - Fix: move the install into a disc layout, `disc/BLJM61248/{PS3_DISC.SFB, PS3_GAME}`, with the
     "DG" PARAM.SFO from Part 6.
   - Boot it with `rpcs3 --no-gui .../PS3_GAME/USRDIR/EBOOT.BIN`.
2. **SDAT data.** The packager wrapped 7,895 of the 7,898 data files as SDAT (`NPD` magic, flag
   `0x01000000`). The disc EBOOT opens them as plain files.
   - The first failure was `system\shader\ShaderPackage`. The game then loops forever at `0xe59358`
     (`cellSysutilCheckCallback` + `sys_timer_usleep(10000)`), found with RPCS3's GDB server.
   - Fix: `tools/decrypt_sdat_tree.py` runs `rpcs3 --decrypt` on every file (one `--decrypt` per
     path) and replaces it in place. 17.4 GiB took 18 minutes, with no failures.
   - The official v1.02 patch files are plain.

## Static analysis of the EBOOT (v1.02)

**Code:**
- `.text` is 17.2 MiB, 4.51M PPC instructions, 4.3 % of them VMX.
- For comparison, the PS4 r-x segment is 18.7 MiB.

**Functions:**
- 36,494 OPD functions, about 53k counting `bl`-only targets.
- ps3recomp's largest port, Uncharted, has 14,104.

**Imports:**
- 491 from 35 firmware modules.
- ps3recomp's `ppu_loader.py` agrees with these counts.

**SPU code:** 28 embedded SPU ELFs, 767 KiB in total.

| Programs | Purpose |
|---|---|
| 20 `spu_physics_*` | MT nPhysics |
| `spu_execute2_task` | SPURS job runner |
| 4 zlib inflate/deflate | Archive decompression |
| MultiStream ATRAC + 2 DSP effects | Audio, on raw SPU threads, not SPURS |

**Media:** movies are PAMF (libvdec / cellDmux / cellPamf); audio is ATRAC3 (cellAtrac).

**ps3recomp HLE coverage** (name-derived NIDs from `libs/` and the runtime's explicit
registrations): **356 of 491**.
- 75 of the gaps are online functions that can be stubbed.
- The offline gaps:

| Library | Missing |
|---|---|
| cellFiber | 7 of 8 |
| cellSpurs | 12 (taskset2, LFQueue, job chain) |
| cellAtrac | 7 |
| cellRec / cellJpgEnc / cellPhotoUtility | All |
| cellResc | 3 |
| cellDmux / cellPamf | 3 each |
| Others | A few |

## RPCS3 on the PC

The setup:
- **PC:** i5-13400, 6P + 4E, 16 threads.
- **Settings:** RPCS3 defaults (PPU and SPU LLVM, Vulkan, 720p), windowed, performance overlay on.
- **Measurement:** per-thread CPU time from the threads' names (`tools/thread_cpu.ps1`), in
  10 s windows.
- **Scene:** Free Battle, Osaka, Ashikaga Yoshiteru, light combat. 15 samples are in
  `F:\basara_work\ps3\tools\battle_log\osaka-2026-11-25.txt`.

| Thread (host x86) | % of one core, average | Max |
|---|---|---|
| PPU `main_thread` | 62.5 | 73 |
| PPU `nativeFiber Thread` | 17.1 | 19 |
| Other PPU threads (sound, collision, decode...) | ~20 | |
| 5 SPURS app kernels (`xf_appli`) | 166 total | ~204 total |
| MultiStream SPURS kernel | ~14 | |
| `rsx::thread` | 98 | 99 |
| **Total** | **~4.0-4.6 cores** (overlay: 27-29 % of 16 threads) | |

- **Frame rate:** 60 fps in battle and menus, 30 fps in cutscenes. The overlay showed the
  guest RSX busy 65-67 % of the time in battle.
- **Caveats:**
  - Light combat only, with few enemies on screen.
  - The SPURS and RSX threads include RPCS3's own busy-waiting. "SPU loop detection" was off,
    which is the default. So the SPU figure is an upper bound on real SPU work.

## Same battle, both versions, same PC

The PS4 port here is the release `basara_pc.exe` (v2.1.2), with x86 game code running natively and
the shadPS4-based renderer.
- It ran from `F:\basara_work\ps3\ps4cmp` with its own `basara.ini`: 60 fps limit,
  `patch_60fps=0`, 1080p render and output.
- It was driven by `BB_PAD_FILE` (`tools/ps4pc.ps1`) along the phone benchmark's route.
- Start it from bash (`> run.log 2>&1`). Started through PowerShell `Start-Process` with
  redirected output, it idles forever at 0 % CPU after GPU init.

The PS3 game ran in RPCS3, defaults plus "SPU loop detection" on. Loop detection made no
difference to the SPU load.

Both runs used the same moment: Osaka start, Ashikaga Yoshiteru, Normal, at Hanbei's opening line
(screenshots `s13.png`/`p14.png` in `tools/battle_log/`).

| | PS4 port (native x86) | PS3 in RPCS3 (emulated) |
|---|---|---|
| fps, all 16 threads | 60 (limit) | 60 |
| Game threads | main 24 %, 5 job threads 34 %, rendering/decode/update 50 % → **~1.1 cores** | PPU main 60 %, fiber 14 %, others ~16 % → ~0.9; SPU 186 % → **~2.8 cores** |
| Renderer threads | command processor 35 %, Vulkan recorder 32 %, draw prep 22 %, present 9 % → **~1.0 core** | `rsx::thread` 98 % → **~1.0 core** |
| GPU (RTX 3060 Ti) | 27 % busy, **74 W** | 33 % busy, **40 W** |
| **fps on the 4 E-cores only** (affinity `0xF000`) | **37** | **47** (28.7-54.5 over 10 s) |

What the table says:

- **The PS3 version needs less GPU.** At 40 W against 74 W, it does roughly half the GPU work, and
  that includes RPCS3's own emulation overhead.
  - This matters most: on the X6 the PS4 port is limited by GPU work (~38.5 ms a frame) and by its
    renderer threads.
- **Its CPU cost is higher in total but parallel.**
  - Emulated, it uses about 3.8 cores against 2.1, mostly SPU work spread over five SPURS threads.
  - On a tight budget (4 E-cores) it still comes out ahead, 47 fps against 37. The PS4 port's
    renderer threads (GCN command processing and recording) are the heavier load there:
    52 % + 52 % on E-cores.
- **Not measured:** heavy combat, and the ARM side (RPCS3's ARM64 JIT against FEX). An A78 at
  1.9-2.4 GHz is roughly 0.65-0.7 of a Gracemont E-core here, so the X6's four big cores are
  about 2.7 of these E-cores.

## P1 on the X6: ARMSX3 (RPCS3 for Android), 2026-11-26

**Setup:**
- ARMSX3 1.7.2 (`com.armsx3.play`), firmware 4.93.
- The decrypted disc folder in `/sdcard/PS3/games/BLJM61248`, added through SAF. No patch folder: adb can't write ARMSX3's `dev_hdd0`.
- ARMSX3 defaults: PPU and SPU LLVM, 720p at 100 %, async shaders.
- Samples come from `tools/x6_sample.sh`: screenshots for the FPS overlay, `top -H`, board temperature, CPU caps, KGSL gpubusy.
- Logs and shots are in `F:\basara_work\ps3\x6\`.

**Costs before playing:**
- First boot: about 45 min to compile 174 PPU modules on the phone.
- Later boots: about 3 min to build the SPU cache (3,943 modules).

| Driver | Result |
|---|---|
| Stock Qualcomm 512.615.99 | Renders correctly. Title 40 fps (phone hot, CPU 68 °C). **Osaka battle 5-6 fps steady**; 19 fps walking at the gate before the first fight; 3.5 fps during first-time shader compiles. |
| Turnip "PurpleVK" (MrPurple T30, Mesa 26.3-devel) | **Heavy rendering corruption** (noise blocks over every frame), so unusable. Turning `adrenoFbFetch` off made no difference. |

In battle on the stock driver:
- `rsx::thread` was at 97 % and the GPU 84-87 % busy (KGSL).
- SPU threads ran at about 40 % each, PPU main at about 40 %.
- The big cores were capped at 1.5 GHz by heat (board 45-47 °C).
- Even at a full 2.4 GHz this would be about 9-10 fps.

**Not tried:** Turnip Vauzi v4.6 (`/sdcard/PS3/drivers/`, needs ARMSX3's driver manager), and a cooled phone on the stock driver.

**Tuned run (same day).** Per-game overrides were written in place to `files/armsx3-settings.json`. The original is saved as `F:\basara_work\ps3\x6\armsx3-settings.orig.json`.
- Settings: stock driver, `ps3ResolutionScale` 75 (540p, like the PS4 benchmark), `ps3RelaxedZcull`, `ps3GpuTurbo`, `ps3SpuLoopDetection`, `frameSkip` 0.
  - The user's earlier override had `frameSkip` 1, so the 5-6 fps figure above was already frame-skipped.
- **Osaka battle, fighting around Shima Sakon: 17.8-22.5 fps, about 20 on average** (6 samples in `x6/battle3`).
  - Big cores were capped at 1.9 GHz, board 44 °C.
  - Three RSX shader-compile workers were still at 83-90 %, so the shader cache was still filling.
- `ps3MultithreadedRsx` together with `ps3SpuBlockSize` Mega crashed ARMSX3 while loading the battle. The process died with no log line, under memory pressure.

**Revised conclusion.** Tuned, the emulated PS3 version **matches the PS4 port** (19.1 fps) on the X6, through an emulator with full RSX emulation.
- So the game itself is not heavier on PS3. A native PS3 port (static PPU/SPU recompile plus a native RSX renderer) could plausibly beat both.
- Its cost is still the full PS3 runtime. The PS4 port is already running and has its own renderer and GPU headroom left.

**Conclusion:** on the Poco X6, emulating the PS3 version is far below the PS4 port (19 fps). The cost is in RSX emulation (CPU thread and GPU), not in game code.
- A PS3 port could only win with its own native RSX renderer. That is the largest and least proven piece of work, and nothing measured on the X6 shows it would beat the PS4 path.
- Recommendation: **stay with the PS4 port**. Keep the PS3 data and tools for later.

## What this means for the X6

The X6 has 4 Cortex-A78 cores at up to 2.4 GHz, in practice 1.9 GHz under the power policy,
plus 4 A55. One A78 there is roughly 0.4-0.45 of a Raptor Cove P-core.

**PPU.** The main thread at 60 fps needs about 1.4-1.6 A78 cores under RPCS3-quality code.
- At 30 fps that is about 0.7-0.8.
- A static recompile would lower this, but big-endian memory and CR/XER handling keep a sizeable
  overhead.

**SPU.** About 1.8 P-cores is roughly 4 A78 cores at 60 fps, or about 2 at 30 fps, before
removing the busy-waiting.
- This competes with PPU and rendering threads for the same 4 big cores.

**GPU.** This is likely the PS3 version's real advantage: 720p, simpler shaders, smaller textures.
- RSX translation (fragment and vertex programs) has to be written, though.
- RPCS3 is GPL-2.0-only, so its renderer can't be reused in this port.

**PS4 port today:** 19 fps in the same battle.
- Limited by the renderer threads (command processor 22 %, Vulkan recorder 21 %) and by GPU work
  (~38.5 ms a frame).
- Game code under FEX is only about 24 % (half a core).

## Next steps

1. **P1 through ARMSX3** (`F:\basara_work\ps3\armsx3\ARMSX3-1.7.2-a15-armv8.2-sdk35.apk`,
   GPL-2.0, Android build of RPCS3).
   - Install it on the X6 with Turnip, add firmware 4.93, and copy `disc/BLJM61248` (17.4 GiB).
     Check free space first.
   - Run the Osaka battle.
   - This is a JIT emulator, so its fps is a floor for a PS3 port. Anything near or above
     19 fps means the PS3 path deserves a closer look.
2. **The same battle in the PS4 PC port** (`basara_pc.exe`) on this PC, measured with the same
   per-thread sampler, for a host-to-host comparison.
3. **Turn on "SPU loop detection"** and measure again, to separate real SPU work from polling.

## Notes on the tools

**Input:** RPCS3 receives input through key messages posted to the game window, so the user's
keyboard is never taken (`tools/ps3key.ps1`).
- Letter keys don't arrive that way, so `config/input_configs/global/Default.yml` maps the pad
  to non-letter keys:
  - Cross = Ins, Circle = Del, Square = Home, Triangle = End;
  - L1/R1 = PgUp/PgDn, L2/R2 = F5/F6;
  - left stick = F1-F4;
  - Start = Enter.
- Keys sometimes stick "down". `tools/ps3release.ps1` releases them all.
- Menus auto-repeat on holds over ~250 ms; use 80-100 ms presses.

**Screenshots:** `PrintWindow` captures of the window can lag behind while it sits behind other
windows.

**Config:** RPCS3 keeps the game window's fullscreen state in
`GuiConfigs/CurrentSettings.ini [GSFrame]`. It is now `Windowed`.

**ps3recomp's own Python tools:** running them needs the user's approval in this setup. The
user ran `ppu_loader.py` themselves.

## Native port (ps3recomp), first boots on PC (2026-11-26)

No phone tests (the user's call), so the port is built for Linux x86_64 in WSL Ubuntu-24.04: clang 18, null RSX, the disc data under `/mnt/f`. The lifted chunks are built at `-O1` (`PORT_RECOMP_OPT`). A full build takes ~45 min at `-j2`, because each chunk needs ~2.2 GB RAM. The binary is 368 MB.

**Where the boot gets to.** The lifted PPU code:

1. runs the CRT;
2. creates ~24 PPU threads;
3. initializes four SPURS instances (`xf_ms_`, `xf_at3p_`, `xf_sound_`, `xf_appli_`), seven job chains, GCM, audio, pad, NP (offline) and the sysutil callbacks;
4. loads `BasaraShaderPackage.mfx`, `root.arc` and the system textures;
5. runs ~1,150 zlib SPU tasks;
6. draws clears and quads, and flips 3 frames.

It then waits on SPURS event flag 0x14995D00 (SPU→PPU, mask 0xFF). No job chain has been run yet.

**Fixes needed to get there:**

| Problem | Fix |
|---|---|
| The lifter read a pointer table in rodata as code; 10 of its "call targets" were never emitted | Trap stubs (`port/b4s_unlifted.cpp`) |
| Job-runner SPU image: indirect target 0x1D718 was not discovered | Extra entry (`PS3RECOMP_SPU_EXTRA_FUNCS`) |
| GCM `GET_REPORT` with `REPORT_LOCATION_MAIN` (0xBAD68000) was written at IO 0+offset, over the command buffer, so the FIFO walker hit "CALL to unmapped IO" and the frame fence never came | Offset is now relative to IO 0x0E000000, where the game maps its report area |
| Five cellSpurs imports had no handler: `GetSpuThreadId`, `JoinTask2`, `GetTasksetId`, `TasksetGetSpursAddress`, `JobChainGetSpursAddress` | Implemented |

**Known open items:**

- The MultiStream audio SPU task branches into `flashATRAC.pic` (firmware ATRAC decoder, read from dev_flash and loaded into LS at runtime). It is not lifted, so the audio thread waits forever.
- The main-loop wait on 0x14995D00 above.
