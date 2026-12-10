# Turnip Gen8 (Adreno 8xx) and sparse binding: the device losses, and dense arenas by default (2026-12-10)

**Status: built, not run on a phone. With Turnip on an Adreno 8xx the buffer cache now leaves sparse buffers unused
by default and takes the dense arenas (the Mali's and Adreno 6xx's path), as `B4S_NO_SPARSE=1` did. The evidence that
sparse binding causes the losses is one clean 35.7-minute session against several lost ones: suggestive, not proof.
`B4S_NO_SPARSE=0` (env.txt) turns sparse binding back on; `B4S_NO_SPARSE=1` still turns it off on any GPU.**

Marks: **[M]** measured (logs, tallies), **[V]** verified here (source, build output, host test), **[I]** inferred.

## 1. Short answer

- **The case:** a GitHub tester (issue #2, POCO F7, Adreno 825, SM8735) lost the Vulkan device after 3.7 min with
  Turnip Gen8 V37 and after 28.6 min with Turnip v27.0.0-R3, both at Tinggi + shadows + 60 cap. With
  `B4S_NO_SPARSE=1` in env.txt and V37, same settings, he played 35.7 min with no stall or loss, battle median 42 fps
  (p10 34) [M].
- **Mechanism, as far as the logs go:** every Turnip build on an Adreno 8xx offers sparse buffers and the renderer uses
  them: one 4 GiB sparse arena, a KGSL virtual buffer object (VBO), with 16 KiB blocks bound by `vkQueueBindSparse`
  on the graphics queue ahead of the submissions that need them. Both F7 losses were KGSL fault recoveries in an
  ordinary draw, with sparse binds going on through the session. No loss was reported from `vkQueueBindSparse` itself,
  and the logs cannot place a bind right before a hang (§3).
- **Gate:** sparse off by default when the driver is Turnip (`VK_DRIVER_ID_MESA_TURNIP`) and the GPU is an Adreno 8xx
  (KGSL chip id `0x44xxxxxx`, or "Adreno ... 8nn" in the device name). Every Turnip build on an 8xx runs the gen8
  backend, so this covers V37, V39, v27 R3, Mainline v32, Stable v2, A8XX v29, TurnipZ and the bundled one. Turnip on
  an Adreno 7xx (≥ 754 tester minutes with sparse, no loss) and Qualcomm's own driver keep sparse binding (§4).
- **Cost:** memory. Dense arenas hold every 64 MiB guest page the GPU touches whole: about +0.5-0.6 GiB of device
  memory (system RAM on these SoCs) against sparse residency (Mali/Poco measurement, memory-adaptive.md §1.2) [I].
  No fps cost is visible in the logs, but there is no clean A/B: V37 at the same settings gave 40 / p10 34 sparse
  (3.7 min) and 42 / p10 34 dense (35.7 min) in the game's 60 fps mode [M] (§5).
- **One line in game.log** says what was decided and why (§6).

## 2. The evidence

### 2.1 POCO F7 (Adreno 825, KGSL chip `0x44030000`), every session in the tester folder

Durations: 1.1.0 logs have a perf line a second [M]; for dev47-dev49.1 the `_STATUS.txt` durations are used, as
those builds logged less often.

| When | Build | Driver | Preset, cap | Arenas | Session | End |
|---|---|---|---|---|---|---|
| 12-08 18:38 | dev47 | Turnip Gen8 V39 (Mesa 27.0.0-devel 2648b2059f) | Tinggi, 60 | sparse | ~37 min | 1 stall 10.8 s, then **device lost**, stuck draw vs `1716b4f5` |
| 12-08 19:08 | dev48.1 | V39 | Tinggi wide, 60 | sparse | ~1 min | 2 stalls (5.8 s, 10 s), closed by the tester |
| 12-08 20:01 | dev48.1 | V39 | Tinggi + shadows, 30, framegen | sparse | ~2 min | 7 stalls up to 10.7 s, **device lost**, stuck draw vs `1e383b16` |
| 12-08 20:27-20:35 | dev49.1 | Turnip Gen8 V37 (Mesa 26.3.0-devel a995eaeda4) | Tinggi / Kualitas, framegen | sparse | 10.4 + 7.6 + 10.8 + 7.2 min | clean |
| 12-09 10:03 | 1.1 | V39 | Tinggi 30; Ringan + shadows 60 | sparse | 8.8 + 4.5 min | clean |
| 12-09 10:09 | 1.1 | V37 | Kualitas + shadows wide, 60 | sparse | 1.9 min | clean |
| zip 12-09 22:13, previous session | 1.1.0 | Qualcomm 891.11 (512.800.71) | Tinggi + shadows, 60 | sparse | 19.6 min | clean |
| zip 12-09 22:13 | 1.1.0 | Turnip v27.0.0-R3 (Mesa 27.0.0-devel c5ef4bdfab) | Tinggi + shadows, 60 | sparse | 28.6 min | **device lost**, stuck draw vs `64c9bb88` / ps `8474b770` |
| zip 12-10 01:42, previous session | 1.1.0 | Qualcomm 891.11 | Tinggi + shadows, 60 | sparse | 7.9 min | clean |
| zip 12-10 01:42 | 1.1.0 | V37 | Tinggi + shadows, 60 | sparse | 3.7 min | **device lost** at a BASARA attack after FEVER, stuck draw vs `6a182917` / ps `1a18c09d` |
| zip 12-10 15:42 (GitHub) | 1.1.0 | V37 + `B4S_NO_SPARSE=1` | Tinggi + shadows, 60 | **dense** | **35.7 min** | **clean, 0 stalls** |

The three 1.1.0 Turnip sessions at the same settings: 60-mode fps median / p10 47 / 34 (v27, sparse), 40 / 34 (V37,
sparse), 42 / 34 (V37, dense) [M].

### 2.2 Other Adreno 8xx phones

| Phone | Driver | Arenas | What happened |
|---|---|---|---|
| Xiaomi 15 (dada, a830, chip `0x44050001`) | V39 | sparse | device lost at ~2 min while loading a stage: the GPU finished a pass and never started the next draw (copies, clears or barriers between; `vk_scheduler.cpp` submit) [M] |
| Xiaomi 15 | V37 | sparse | 16.9 min clean (12-09), then 3-6 min sessions on dev8/dev11 (Tinggi, 1080p, 2K), all clean [M] |
| Xiaomi 15 | Mainline Turnip v32 | sparse | 10-12 min sessions clean; one 8.6 min session with an 11.7 s stall [M] |
| Xiaomi annibale (a830, SM8750) | Stable Turnip v2 (Mesa 26.2.3) | sparse | device lost at 1.2 min, stuck in copies/clears/barriers [M] |
| Xiaomi annibale | system Qualcomm 512.800.75 | sparse | device lost at 7.7 min, 2 stalls, stuck in copies/clears/barriers; the census shows no allocation across a 4 GiB line and a largest allocation of 1 GiB (Qualcomm's driver makes its arenas otherwise) [M] |
| Xiaomi annibale | custom "Qualcomm Adreno 840" package (reports the same 512.800.75 build) | sparse | 40.6 min clean [M] |
| Galaxy S25 (a830) | Mesa Turnip v27.0.0-A8xx | sparse | 4 min, 3 stalls of 9-11 s, recovered [M] |
| vivo I2508 (a829, chip `0x44030a20`) | Mainline v32 | sparse | device lost at 0.7 min, stuck draw [M] (`_STATUS.txt` files this 05:31 session under V39; its log says v32) |
| vivo I2508 | V39 / V37 | sparse | V39: 3 min clean; V37: 5.2 min clean, twice [M] |

All Turnip on Adreno 8xx with sparse arenas, summed over the tester zips' game.log files (lower bounds: older builds
log less often): 33 sessions, ≥ 241 min, 6 device losses, 13 stalls [M]. V37 alone: 15 sessions, ≥ 74 min, 1 loss [M].
Dense: 1 session, 35.7 min, none.

### 2.3 The control: Turnip on Adreno 7xx

The same renderer, the same 4 GiB sparse arena, Turnip on an a710/a720/a730/a735 (bundled Vauzi, TurnipZ, Mainline
v32, even V39): 110 sessions, ≥ 754 min, **0 device losses, 0 stalls** [M]. Whatever goes wrong is particular to the
Adreno 8xx stack: Turnip's gen8 backend, or the newer KGSL of those SoCs, or both [I].

## 3. What the logs show about the mechanism

- **V37 offers sparse binding and the renderer uses it** [M]: the sparse sessions have no "No sparse buffers" line, and
  the KGSL census at the V37 loss lists one 4,194,304 KiB allocation with flags `0x4000c0000`: bit 34 is
  `KGSL_MEMFLAGS_VBO` (libadrenotools' `kgsl.h`), the alignment field 12 (4 KiB). That VBO is the buffer cache's
  sparse arena: Turnip keeps the 4 GiB arena pages (`buffer_cache.cpp`, the probe for smaller ones skips Turnip). v27
  has the same (id 149, 4 GiB, same flags) [M]. Binds go to the graphics queue (family 0, one queue) [M/V]. Turnip
  has no compute-only queue family, so the readback queue (which the dense path turns off) exists in neither case [I:
  its line is LOG_INFO, filtered out on Android].
- **Sparse activity before the losses** [M]: the a6xx watch's timeline #3 is the buffer cache's `memory_semaphore`,
  which only `SubmitPendingArenaBinds` advances, once per `vkQueueBindSparse` batch [V]. At the V37 loss it read 51:
  50 bind batches in 225 s. At the v27 loss, 141: 140 batches in 1,720 s. So binds ran through both sessions, one
  every 4-12 s on average. The log has no time per bind, so whether one came right before the hang is unknown.
- **How the losses look** [M]:
  - The GPU started a draw and never finished it. Every time it was another ordinary indexed draw (vs `64c9bb88`, vs
    `6a182917`, vs `1716b4f5`, vs `1e383b16`), not one shader.
  - The device was declared lost 143 ms (V37) and 156 ms (v27) after the GPU last finished a submission: a fault or
    hang KGSL detected and recovered from, not a 2 s timeout.
  - Turnip's own message never reached logcat. The only Mesa trace is "Access denied finding property
    vendor.mesa.vk.abort.on.device.loss".
  - On the a830s the losses came between draws (copies, clears, barriers), where the buffer cache's uploads into the
    arena are [I].
  - None was reported from the `vkQueueBindSparse` call (`buffer_cache.cpp:3517`); all from a queue submit, a frame
    wait or a timeline wait.
- **The 4 GiB line** [M/I]: in both F7 losses the arena's VBO crosses a 4 GiB GPU address line (`0x41_0000_0000`;
  VBO at `0x401aa9e000` and `0x4018ee3000`). The line falls ~3.6 GiB into the arena, at guest address
  ~`0x10E5000000`. The game's memory sits at 64-67 GiB (`0x1000000000`-`0x10C0000000`), so draws most likely never
  read across it [I]. The a6xx "IB crosses 4 GiB" theory (a6xx-13min-2026-12-08.md) was already rejected for the
  a642L. This stays a weak candidate.
- **What the dense path changes** [V]:
  - no sparse buffer, so no VBO and no `vkQueueBindSparse`;
  - 64 MiB arenas fully bound at creation, merged by a GPU copy when a binding crosses a page edge (2 merges in
    35.7 min on the F7: "arena 0x1044000000-0x104c000000 (128 MiB) replaces 1 arenas", "... replaces 2 arenas");
  - no VRAM idle eviction, so no unbinds or rebinds while playing.

  Nothing else should differ on Turnip: no readback queue either way [I]. The arena copy and the dense path's draw
  bindings are the ones every Mali and Adreno 6xx session runs.
- **Not established:** whether the fault is in Turnip's gen8 sparse code, in the a8xx KGSL VBO bind ranges, or a race
  between a bind and the GPU's use of the range. One clean dense session against a loss rate of roughly one per
  40-60 min with V37 sparse on the F7 (1 loss in ~42 min) is weak: at that rate a clean 35.7 min comes by chance with
  P ≈ 0.4-0.55 [I].

## 4. The gate

`vk_instance.cpp`, `SparseOff()`, called once in `Instance::CreateDevice` after the features are read. It is stored
as `Instance::sparse_off`; `IsSparseBufferSupported()` returns false when it is set [V].

| `B4S_NO_SPARSE` | Turnip + Adreno 8xx | any other GPU/driver |
|---|---|---|
| unset (or not 0/1) | **off** (dense arenas) | on where offered |
| `1` | off | off (as before: a test) |
| `0` | on | on where offered |

- **Adreno 8xx:** KGSL chip id `0x44xxxxxx` (a825 `0x44030000`, a829 `0x44030a20`, a830 `0x44050001`; the a7xx
  phones read `0x07…`/`0x43…`) from `b4s_kgsl_chip()`, or "Adreno" + optional " (TM)" + a three-digit 8nn in the
  device name ("Adreno (TM) 825", "Turnip Adreno (TM) 830", "Adreno (TM) 829 (v32)"). Either suffices.
- **Turnip:** `VK_DRIVER_ID_MESA_TURNIP`. Every Turnip build on an 8xx (V37, V39, v27 R3, Mainline v32, Stable v2,
  A8XX v29, TurnipZ, the bundled one) is the gen8 backend, and each of V39, v27 R3, Mainline v32 and Stable v2 lost
  the device at least once with sparse on.
- **Left out:**
  - Turnip on Adreno 7xx: no loss in ≥ 754 min.
  - Qualcomm's driver on 8xx: one loss on annibale's system driver, but 40.6 min clean on the custom "840" package
    (the same 512.800.75 build) and 27.5 min clean with 891.11 on the F7. Its arenas are made another way (no 4 GiB
    VBO). `B4S_NO_SPARSE=1` can test it.
- **Launcher:** it sets no `B4S_NO_SPARSE` anywhere, so nothing changes there. env.txt passes through as before.

## 5. Cost

- **Memory [I]:** on the Mali (dev27, Osaka battle) the dense arenas held ~700 MiB: 11 arenas of 64 MiB, one of them
  replaced by a merge and kept. The Poco X6's sparse arenas held 128 MiB of residency chunks (31 MiB used) for the
  same scene (memory-adaptive.md §1.1-1.2). So the Adreno 8xx phones, all 8-16 GB, should carry about +0.5-0.6 GiB.
  The F7 sessions did not log memory (`B4S_MEM_STATS` off). The NO_SPARSE session started with 5.7 GB available and
  logged no trim or memory-pressure line in 35.7 min [M].
- **fps [M]:** no cost visible, but no A/B either (§2.1: dense 42 / p10 34 against sparse 40 / 34 with V37 at the
  same settings, different session lengths and scenes).
- **Uploads, hitches [I]:** the same guest bytes are uploaded either way. Dense adds a whole-arena GPU copy per merge
  (128 MiB arenas twice in 35.7 min) and keeps replaced arenas (`B4S_FREE_REPLACED_ARENAS` off). Sparse instead binds
  16 KiB blocks and evicts idle ones after 60 s.
- **PGO:** the change touches `Instance::CreateDevice` (run once) and adds two file-local functions. The per-frame
  path is not touched, so the frozen profile goes stale only there.

## 6. The log lines

One line from `SparseOff`, then the existing ones of the dense path:

```
GPU: sparse binding: off (Turnip Gen8 on Adreno 825: GPU hangs with sparse binds; dense arenas; B4S_NO_SPARSE=0 turns it on)
GPU [Render.Vulkan] <Warning> vk_instance.cpp:... CreateDevice: No sparse buffers: buffer cache arenas are fully backed
GPU: no sparse buffers: dense arenas of 64 MiB, blocks of 1024 KiB
```

The other cases:
- `GPU: sparse binding: on`;
- `... on (B4S_NO_SPARSE=0; the default with Turnip Gen8 on Adreno 825 is off)`;
- `... off (B4S_NO_SPARSE=1)`;
- `... off (the driver offers no sparse buffers)` (Mali, Adreno 6xx).

Without a model in the name the GPU reads `KGSL chip 0x44050001`.

Host test (`sparse_gate_test.cpp`, the two functions cut from `vk_instance.cpp` and compiled with clang 18 on
rn4qsla; it is in `build/out-nosparse/` beside the libraries): 14 name cases and 14 gate cases. It covers the a825,
a829 and a830 by chip and by name, the a710/a720/a735, Qualcomm's driver on an a830, Mali, `=0`, `=1` and a value
that is not 0/1. **TEST OK (0 failures)** [V].

## 7. Builds

Built on rn4qsla (`~/ag/nosparse`, `tools/app/build_native_linux.sh`, NDK r28c, `CPU=v82` and `CPU=v80`, under
`flock -x ~/ag/b4s-ps4.buildlock`), from commit `c1bf618`. librecomp is not rebuilt; use the current module. Copies
with `SHA256SUMS` are in `build/out-nosparse/{arm64,armv80}` of the worktree (not in git).

| File | Size | sha256 |
|---|---:|---|
| `arm64/libmain.so` (v8.2) | 21,254,528 | `522362691bf2899120ea11a6f9e3f2e84514b089019bb2d4782c128303692880` |
| `arm64/unstripped/libmain.so` | 166,138,528 | `2b720c2af5e9c41ad4cdb4161ccfa1e34ac4418503c0b7495ef016c0dd9583f5` |
| `armv80/libmain.so` (ARMv8.0) | 21,284,672 | `a6376798510f2117d34a9b838ca33345ee351275bb148ec6a501ecd3c9bcc06e` |
| `armv80/unstripped/libmain.so` | 166,196,584 | `769e0e3f9e3ba4494c842b67345d8824501fe839653282989884f6f71540a037` |

- 247 s (v8.2) and 241 s (v8.0) with ccache, 280 warnings each as before, none in `vk_instance.cpp` [V].
- The hook libraries were rebuilt too (sources unchanged; in the folders with their sums).
- Both stripped libraries hold the decision strings [V]:
  - `sparse binding: off (Turnip Gen8 on %s: GPU hangs with sparse binds; ...)`;
  - `sparse binding: on`;
  - `sparse binding: %s (B4S_NO_SPARSE=%c%s%s)`;
  - `... off (the driver offers no sparse buffers)`.
- APK: stage these over the current `build/app-native` libmain (v8.2) and the ARMv8.0 folder's (v8.0). The
  module stays as it is.

## 8. Risks

- **The cause may be elsewhere.** If the losses keep coming on the 8xx with dense arenas, the gate costs ~0.5 GiB for
  nothing. The log line makes that visible, and `B4S_NO_SPARSE=0` turns it back.
- **Dense on Turnip gen8 is tested once** (F7, V37, 35.7 min). V39, v27, v32 and Stable v2 on dense have not run.
- **Memory on 8 GB 8xx phones:** +0.5-0.6 GiB of pinned memory where the game's own memory competes. The 8xx testers
  so far have 12-16 GB.
- **Arena merges:** each is a 64-128 MiB GPU copy, a possible hitch. It happened twice in 35.7 min on the F7.
- **Detection:** a future 8xx whose chip id is not `0x44…` and whose name has no "Adreno 8nn" would keep sparse.
  An Adreno 7xx that reads `0x44…` would lose it. Both are visible in the log line.

## 9. Test plan

**POCO F7 (GitHub #2, Machand12):**
1. Install the new APK and **remove `B4S_NO_SPARSE=1` from env.txt**. Use Turnip Gen8 V37, Tinggi + shadows, cap 60:
   the settings of the 3.7-minute loss.
2. Pass for one session:
   - game.log has `GPU: sparse binding: off (Turnip Gen8 on Adreno 825: ...)` and `GPU: no sparse buffers: dense arenas`;
   - at least 30 min with battles (BASARA/FEVER attacks), no `GPU macet` and no device lost;
   - battle median about 40-42 fps.
3. One session with `B4S_MEM_STATS=1` in env.txt. Its "Memory split" lines give the dense arenas' MiB, the real cost.
4. If he is willing: one session with V39, the driver that failed most, on the default. Optionally one with
   `B4S_NO_SPARSE=0` as a control (it may lose the device; only with his consent).

**Xiaomi 15 (dada, a830; V37 sparse was clean for him):**
1. New APK, V37, his usual preset (Tinggi, cap 60 or 30). Check the line (`... on Adreno 830 ...`).
2. Pass:
   - 20+ min with no loss;
   - fps as on 12-10 (dev8 Tinggi at 60: median 54-57; at 30: 30);
   - no new hitches.

   With `BB_FRAME_STATS=1 B4S_MEM_STATS=1` once, for the Ringkasan and Memory split lines.
3. Optional: V39, which lost the device at 2 min with sparse on.

**Any Adreno 7xx (Poco X6 or a tester):** the line reads `GPU: sparse binding: on`, and fps and memory are unchanged.

## 10. Open questions

- Is sparse binding really the cause? This needs more long dense sessions on the 8xx: F7 with V37 and V39, dada,
  annibale, vivo I2508.
- Where is the fault: Turnip's gen8 sparse code, KGSL's VBO bind ranges on the 8xx kernels, or a bind racing the GPU?
  A Turnip log at the loss (`TU_DEBUG`, or a build that prints `vk_device_set_lost` to logcat), or a KGSL snapshot,
  would say.
- Would a smaller sparse arena (no 4 GiB VBO) or no idle eviction (`BB_VRAM_IDLE_SECONDS=0`) be enough, keeping
  sparse's memory saving? Either would make a cheap A/B on the F7.
- Qualcomm's driver on the 8xx: annibale's system-driver loss (copies/clears/barriers, sparse on) is unexplained.
  `B4S_NO_SPARSE=1` there would separate it.
