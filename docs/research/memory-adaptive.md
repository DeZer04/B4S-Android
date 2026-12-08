# Memory on 8 GB phones: where the Mali's Vulkan memory goes, and a governor that adapts (2026-12-07, agent MEMADAPT)

On 8 GB phones the stutter comes from memory pressure. The Helio G99 tester (Infinix X6837, Mali-G57 MC2, PanVK
faux123) had ~6 GB of 7.7 GB swap in use, 100-4,000 major faults per second in battle and a frame over 100 ms about
once a second. dev30's low-memory textures (`B4S_TEX_MEM`, docs/research/mali-texture-memory.md) saved 1,145 MiB of
images there, but Android still sent `onTrimMemory` 30 times in 10 minutes (16× RUNNING_LOW, 7× RUNNING_CRITICAL).

This round accounts for the Vulkan memory that is not images, and adds a runtime memory governor
(`B4S_MEM_ADAPT=1`, off by default) and a static low-memory profile (`B4S_MEM_PROFILE=low|auto`, off by default).

**Short answer:**

- **The ~1.1 GB beyond images on the Mali, by size** (dev27, native code on, Osaka battle):
  - dense buffer arenas: ~700 MiB (11 arenas of 64 MiB, one of them replaced by a merge and kept);
  - the stream ring: 128 MiB;
  - upload staging: 128 MiB (8 blocks of 16 MiB made at start);
  - free space inside VMA's 64 MiB blocks: ~100-150 MiB;
  - the VRAM staging ring: 32-48 MiB;
  - everything else: ~8 MiB.
- **The arenas are the big item now.** Without sparse buffers each 64 MiB guest page the GPU binds gets a fully
  backed 64 MiB buffer. The Poco X6 binds the same scene with 128 MiB of residency chunks, 31 MiB of it used. After
  the texture fix the arenas are about half of the Mali's Vulkan memory.
- **On the Mali, Vulkan memory is pinned system RAM.** It shows as ~2.5 GB of `RssFile`. The game's own memory
  is what gets swapped: 1.85 GB swapped by smaps in battle, the guest memory 671 MB and the malloc heaps 429 MB.
  Each MiB of Vulkan memory freed is a MiB of the game that does not have to live in zram.
- **What can shrink** (section 2):
  - smaller arena pages on no-sparse devices: an estimated −300 to −500 MiB, to be measured;
  - upload staging −96 MiB;
  - the stream ring −64 to −96 MiB;
  - idle textures, 0 to −170 MiB (the Poco holds 135-165 MiB of images unused for 20 s);
  - VMA block slack, maybe −50 MiB;
  - a spare residency chunk −32 to −64 MiB (sparse devices only).
  - Readback rings, copy buffers and pipeline caches hold no Vulkan memory worth taking.
- **The governor** (`B4S_MEM_ADAPT=1`):
  - Every 2 s it reads available memory, swap growth, the process's major faults, PSI where readable, and the
    renderer's own totals. It picks a level: normal, tight, short or critical.
  - It goes up at once, and comes down one level per 10 calm seconds.
  - From tight on, it arms the texture collector's idle rule with a shorter idle time (15/5/3 s instead of 20),
    and trims the staging rings to 64/32/16 MiB.
  - From short on, it gives back the residency chunk allocated ahead.
  - It never takes anything drawn in the last seconds, never writes GPU-written images back, and never moves
    the collector's pressure or critical marks.
  - It logs one line per level change and a summary every 30 s.
- **Both switches are off by default.** Nothing has run on a phone, and on the Mali a texture that comes back
  costs real time: image creation took up to 490 ms per stats window in dev27, most of it in the kernel. Section 6
  has the test plan.
- **Build:** libmain md5 `b31797fe0c7dbb741f49ee0db6e470cc`, HEAD 1e076ee plus this patch, in `build/memadapt/`.

## 1. The accounting

### 1.1 The Mali, battle (dev27b, native code on, Super Ringan 360p, Osaka)

One consistent snapshot, game.log line 23419 of `tlog-d27b` (the `Memory split: GPU memory` line and the `Memory:`
line next to it). The pieces come from `b4s_gpu_memory_split` (buffer_cache.cpp) and the code named.

| piece | MiB | what it is (code) |
|---|---|---|
| **Vulkan memory** | **2,422** | vkAllocateMemory less vkFreeMemory (VMA's callbacks, residency chunks) |
| images | 1,307 | the texture cache's Vulkan images. The guest data is 223 MiB: the driver keeps BC decompressed (x5.9) |
| device-local buffers | 752 | dense arenas (704) + the VRAM staging ring (48) + BDA/fault placeholders (0.1) |
| stream ring | 128 | `StreamBufferSize()`, `B4S_STREAM_MB` (buffer_cache.cpp) |
| upload staging | 128 | `StagingBufferPool`, 8 prewarmed 16 MiB HostUncached blocks (`B4S_STAGING_PREWARM_MB`) |
| readback | 0 | the HostCached ring is never used |
| free space in VMA blocks | 99 | holes left in VMA's 64 MiB blocks (`BB_VMA_BLOCK_MB`) by freed images < 4 MiB and staging blocks |
| other | ~8 | presenter, swapchain-side images, null resources, GDS (64 KiB) |

- **Device-local is arenas.** At boot it reads 224 MiB: 3 arenas plus 2 VRAM-ring blocks.
  - It grows by 64 MiB steps to 544-656 in dev27 (FEX only) and 736-752 in dev27b.
  - The one merge both runs print (`GPU: arena 0x1040000000-0x1048000000 (128 MiB) replaces 1 arenas`) left its
    old 64 MiB arena alive. `GetDenseArena` keeps replaced arenas, because recorded commands may still name them.
- **The run's medians** (lines at ≥80 % of the peak):

  | run | total | images | device-local | stream | staging | other |
  |---|---|---|---|---|---|---|
  | dev27b | 2,285 | 1,127 | 736 | 128 | 128 | 149 |
  | dev27 | 2,148 | 1,119 | 608 | 128 | 128 | 170 |

  `other` is almost all free space inside VMA blocks (vmaBlocks − vmaUsed = 142/157).
- **The "1.24 GB nobody explained"** (2,370 − 1,126 MiB, from the native-on dev27 log) is these pieces:
  - ~700 dense arenas;
  - 256 of rings (stream and upload staging);
  - 100-150 of VMA slack;
  - 32-48 of VRAM ring;
  - ~8 small;
  - timing differences between the `Memory:` and the split lines (sampled at different moments).

### 1.2 The Poco X6, same battle (dev28-base, sparse arenas)

| total | images | buffers | residency | other |
|---|---|---|---|---|
| 787 | 312 (164 of them unused for 20 s) | 288: device-local 32 (VRAM ring), stream 128, upload staging 128 | 128 (97 unused) | 59 |

The two phones differ mainly in two places:

- **Images:** 1,307 against 312. dev30's `B4S_TEX_MEM` closes most of that gap.
- **Arenas:** ~700 MiB of dense arenas against 128 MiB of residency chunks, 31 MiB of them used. That is
  **~570 MiB** more on the Mali for the same guest data.

### 1.3 How it shows in the process (dev27b)

- **`/proc/self/status`:**
  - RSS 2.6-2.75 GB = RssFile 2.3-2.5 GB + anon ~70-80 + shmem 70-130;
  - VmSwap ~500 MB.
  - PanVK's buffer objects are mapped from the DRM device, so the Vulkan memory is the RssFile. It is pinned:
    the kernel cannot swap it.
- **smaps** (the `Memory split: N mappings` line):
  - Rss only 289 MB, swapped 1,851 MB;
  - the guest view 127 in RAM and 671 swapped;
  - malloc heaps 66 in RAM and 429 swapped.
  - The GPU's mappings do not appear in smaps on this driver; there is no kgsl.
- **The result:** the system keeps the game's working set in zram, and the game pays for it in major faults:
  600-3,000/s in the snapshot's minutes against ~0 on the Poco.

### 1.4 The texture collector on the Mali

- **The driver's budget:**
  - PanVK reports a 2,561 MiB heap and a budget of about heap usage + 370-910 MB, which is close to available
    memory, capped at 2,561.
  - The collector's marks come from that budget (`GarbageCollectImages`, integrated GPUs): trigger 70 %
    (1,792), pressure 85 % (2,176), critical 95 % (2,432).
  - The budget was under the cap only while usage was low (loads): 1,193-2,443 MiB.
- **dev27:** usage 2.2-2.4 GB sat above the pressure mark.
  - The collector evicted textures unused for 5 s: 3,339 images in dev27's reports, 1,560 in dev27b's.
  - The usage did not fall. The textures came back, and image creation in the stats windows added up to 5.7 s
    (dev27) and 3.2 s (dev27b).
  - That was churn, not relief.
- **dev30** (`B4S_TEX_MEM` low, ~0.8-1.1 GB fewer image bytes):
  - Usage falls under the 1,792 MiB trigger, so the collector does nothing at all. Textures of areas left behind
    stay until the trigger is reached.
  - That is what the governor's idle rule changes (section 3).

## 2. What can shrink on a low-RAM or no-sparse device

| item | Mali now | lever | saving | risk | status |
|---|---|---|---|---|---|
| dense arenas | ~700 MiB | smaller arena pages (`B4S_ARENA_MB=32` or `16`; default 64) | est. −300 to −500 | Bindings that cross a page edge merge arenas. The merged arena is new, and the replaced ones stay allocated (see below). More merges also mean more whole-arena GPU copies. | **measure first** (§6, Poco with `B4S_NO_SPARSE=1`). The split line now prints the arenas and the replaced ones. |
| replaced dense arenas | 64 MiB | free them once the GPU finished the tick | 64 (more with smaller pages) | A draw bound before the merge may still name the old VkBuffer (§6.3). | `B4S_FREE_REPLACED_ARENAS=1`, off by default; not run on a phone yet (§6.3) |
| upload staging | 128 MiB | 32 made at start, kept 32-64 (`B4S_STAGING_PREWARM_MB`, `BB_STAGING_KEEP_MB`); the governor trims at runtime | −96 | A load needing more grows a 16 MiB block (~2 ms) | profile and governor |
| stream ring | 128 MiB | `B4S_STREAM_MB=64` (32 on the Mali) | −64 (−96) | A round of the ring must outlast the frames in flight. The Poco streams up to 705 MB/s (64 MiB = 0.09 s ≈ 5 frames at 60 fps). The Mali streams 60-100 MB/s. | profile (64) |
| idle textures | 0 now (dev27 evicted them; dev30's never collected) | the governor arms the idle rule (5 s when short) | 0 to −170 (the Poco: 135-165 MiB unused for 20 s) | Textures that come back are uploaded again: the churn guard doubles the idle time | governor |
| VMA slack | 99-157 MiB | `BB_VMA_BLOCK_MB=32` (16 MiB blocks then get their own memory) | ~−50 (estimate) | More, smaller vkAllocateMemory calls | profile |
| VRAM staging ring | 32-48 MiB | `BB_STAGING_KEEP_VRAM_MB` (32) | −16 to −32 | Detiling bursts allocate again | not changed |
| spare residency chunk (sparse only) | – (Poco: 64 of the 128) | not allocated ahead while short; given back | −32 to −64 | The next chunk is allocated when needed (a few ms) | governor; `B4S_RESIDENCY_MB=32` in the profile |
| readback ring, large staging buffers | 0 | – | 0 | – | nothing to take |
| pipeline caches, shaders | not Vulkan memory | – | – | – | see below |

**Pipeline caches and copy buffers:**

- **Pipelines and shaders:** the driver's pipeline objects and the pipeline cache live in the malloc heaps, which
  hold 446-495 MB on the Mali and 379-406 MB on the Poco.
  - On the Mali that memory is cold: 376-430 MB of it was swapped in battle.
  - The driver's own GPU allocations (shader binaries, pools) are the collector's usage minus our
    allocations: ~20 MiB (2,283 against 2,262).
  - The pipeline cache's initial data is freed after `createPipelineCache`.
  - Nothing worth trimming here.
- **Copy buffers:** the guest copies (`BbCopy`) are CPU memory. The large staging buffers ("Dedicated") were absent
  in battle: upload staging was exactly the 8 ring blocks.

## 3. The governor (`B4S_MEM_ADAPT=1`)

**Where it runs:**

- **The governor itself** is in `runtime/b4s/mem_pressure.c` (`gov_tick`). It runs every `B4S_MEM_ADAPT_PERIOD_S`
  (2) s on the perf monitor thread (`b4s_mem_tick`, called once a second by perf_android.c; that file is not
  changed).
- **The trimming** happens where the caches already trim, on the GPU command thread:
  - `TextureCache::GarbageCollectImages` and `StagingBufferPool::TickFrame`, both once per guest submission;
  - `BufferCache::Maintain`.
- **In between:** a handful of relaxed atomics (`VideoCore::MemGovern` in buffer.h), set through
  `b4s_gpu_mem_govern` and read through `b4s_gpu_mem_read` (buffer_cache.cpp).

### 3.1 What it watches

| input | source | note |
|---|---|---|
| available memory | `/proc/meminfo` MemAvailable | instant value |
| swap growth | `/proc/meminfo` SwapTotal − SwapFree, MB/s | smoothed (half the last 2 s window, half before). Swap *use* alone is not used: XOS "memory extension" keeps it high (6 GB) with or without the game |
| major faults | `/proc/self/stat` field 12 | per s, smoothed the same way |
| PSI memory "full" avg10 | `/proc/pressure/memory` | asked once; not readable by the app on either phone (`n/a`), kept for ROMs that allow it |
| the renderer's totals | `b4s_gpu_mem_read` | Vulkan memory, images, idle images, the collector's usage and marks, staging, stream ring, arenas, residency; images freed and made; staging trimmed |

### 3.2 Levels

A level holds when any rule holds, checked from critical down. The defaults (`B4S_MEM_ADAPT_*`, three values:
tight,short,critical) are:

| level | available under | major faults/s from | swap growth MB/s from | PSI full from |
|---|---|---|---|---|
| 1 tight | 1,600 MB | 30 | 4 | 2 % |
| 2 short | 900 MB | 120 | 12 | 5 % |
| 3 critical | 450 MB | 400 | 32 | 15 % |

- **Tight, by the game's own share:** Vulkan memory above 20 % of the RAM (`B4S_MEM_ADAPT_VK_SHARE`) while
  available memory is under 1.5 × the tight mark.
- **Up and down:** up at once; down one level after `B4S_MEM_ADAPT_RELAX_S` (10) calm seconds, then the next
  level after another 10.
- **The Poco with apps closed** (available 4.3 GB, ~0 major faults) stays normal.
- **The Mali in dev27** (available 584-1,077 MB, 100-4,000 faults/s) would sit at short or critical.

### 3.3 What each level asks

| | normal | tight | short | critical |
|---|---|---|---|---|
| texture idle time (s) (`_IDLE_S`) | 20 (`BB_GC_IDLE_SECONDS`) | 15 | 5 | 3 |
| texture budget | the driver's | usage / 0.8 | usage / 0.8 | usage / 0.8 |
| staging rings kept (MiB) (`_KEEP_MB`) | 512 (`BB_STAGING_KEEP_MB`) | 64 | 32 | 16 |
| idle submissions before a staging block goes | 3,000 | 1,500 | 600 | 300 |
| residency chunk ahead (sparse) | yes | yes | no, a ready one is given back | no |

**The texture budget:**

- With a budget set, the collector's idle rule starts at 70 % of it. The budget is `max(collector usage / 0.8,
  B4S_MEM_ADAPT_FLOOR_MB 512)`, applied again at each collection with the usage of that moment.
- The idle rule therefore runs as soon as the governor leaves normal. It frees textures unused for the idle time,
  10 per submission, never GPU-written ones.
- The pressure mark (85 % of the budget) stays above the usage (≥ 1.06 × usage). So the governor alone never sends
  the collector into its pressure or critical paths, which write GPU-written images back (a GPU wait) and evict by
  submission count.
- **A Bloodborne-style step-down adds nothing here.** Bloodborne-Android lowers its budget by 256/512 MB per 2 s,
  with the same "never below usage / 0.8" floor. After the first step that floor pins the budget at usage / 0.8,
  so this version sets it there directly.

**The churn guard:**

- If, in one 2 s window, the collector freed 8 or more images while at least half as many images were made, the
  idle time doubles: 5 → 10 → 20 s at most.
- It halves back after 30 s without that.
- One log line marks each change.
- This exists for the Mali, where a texture that comes back costs tens to hundreds of ms of image creation.

### 3.4 Why nothing in use is evicted

- **Textures:**
  - The collector frees only images whose last use is older than 16 submissions *and* the idle time. The governor
    never asks for less than 2 s.
  - It never moves the pressure or critical marks (above).
  - Freed images are destroyed through `DeleteImage`'s deferred operation, after the GPU finished the tick.
  - The driver's own marks still apply exactly as before.
- **Staging:**
  - `TrimRing`/`TrimLarge` drop only blocks idle for N submissions whose last tick the GPU finished
    (`scheduler.IsFree`), as they always did.
  - At least one block stays.
  - A ring that needs more grows again.
- **Residency:**
  - Only the spare chunk is affected: allocated ahead and never handed out, so nothing binds it.
  - It is freed on the GPU command thread (`Maintain`), the same thread that would take it (`AllocateResidency`).
- **Not touched:** the stream ring, the arenas, images bound this frame, GPU-written images.

### 3.5 Logging

- **At start (always):** `memory: governor on|off (B4S_MEM_ADAPT=1); <profile>`.
- **With the governor on:** one `Memory governor on (B4S_MEM_ADAPT=1): every 2 s; …` line with every threshold,
  and whether PSI is readable.
- **One line per level change:**

  ```
  [memory] Memory governor: level <n> (<name>) from <m> (<name>) after <s> s: <the rule that holds>. Available <MB>,
  swap <used> of <total> MB (<±MB/s>), <n> major faults/s, PSI …; Vulkan <MiB> (images, idle; staging, stream ring,
  dense arenas, residency; texture collector: usage, idle rule from, driver budget); asks: textures unused for <s> s
  freed from <MiB> of Vulkan memory on (budget <MiB>), staging rings kept at <MiB>, idle blocks gone after <n>
  submissions[, no residency chunk ahead]
  ```

- **The churn guard:** `Memory governor: textures come back after the collector freed them (…): textures now freed
  after <s> s unused`, and the reverse.
- **Every `B4S_MEM_ADAPT_REPORT_S` (30) s:** `Memory governor (30 s): level …; s at normal/tight/short/critical …;
  textures freed by the collector N, images made M; staging trimmed X MiB; residency chunks given back Y MiB; Vulkan
  …; available …, major faults/s, swap MB/s`.
- **New in the existing `Memory split: GPU memory` line** (with `B4S_MEM_STATS` / `BB_FRAME_STATS`):
  - `; dense arenas X MiB in N, of it Y in M replaced and kept` inside device-local (with
    `B4S_FREE_REPLACED_ARENAS=1`: `; dense arenas X MiB in N (Y in M pending free, F in K freed)`, §6.3);
  - `block slack: Z free in VMA blocks` inside other.

**Cost:** three small /proc reads every 2 s on the perf thread, and three relaxed atomic loads per guest submission.

### 3.6 Default: off

- **Not run on any phone.** The thresholds come from two phones' logs.
- **Churn risk:** the governor makes the collector free textures the Mali currently keeps (dev30 collects
  nothing). Every texture that comes back is a re-upload; under dev27's churn image creation cost up to 490 ms per
  stats window on PanVK (e.g. 226 ms, 192 of it in the kernel). The churn guard limits it, but only a phone run shows the net effect.
- **At normal it asks nothing.** It passes zeros, and every cache behaves as without it. So turning it on where
  memory is plentiful (the Poco with apps closed) should change nothing; §6 checks that first.
- **Proposal:** once the Mali run shows fewer major faults and no added image creation, the launcher sets
  `B4S_MEM_ADAPT=1` on phones with 8 GB or less (owner's decision).

## 4. Switches

| switch | default | effect |
|---|---|---|
| `B4S_MEM_ADAPT` | 0 | 1: the governor |
| `B4S_MEM_ADAPT_PERIOD_S` | 2 | seconds between evaluations |
| `B4S_MEM_ADAPT_RELAX_S` | 10 | calm seconds before one level down |
| `B4S_MEM_ADAPT_REPORT_S` | 30 | summary interval (0: none) |
| `B4S_MEM_ADAPT_AVAIL_MB` | 1600,900,450 | available memory under which tight, short, critical hold |
| `B4S_MEM_ADAPT_FAULTS` | 30,120,400 | major faults per second (smoothed) |
| `B4S_MEM_ADAPT_SWAP_MBS` | 4,12,32 | swap growth MB/s (smoothed) |
| `B4S_MEM_ADAPT_PSI` | 2,5,15 | PSI memory full avg10 % |
| `B4S_MEM_ADAPT_VK_SHARE` | 0.2 | Vulkan memory share of the RAM for tight (0: off) |
| `B4S_MEM_ADAPT_IDLE_S` | 15,5,3 | texture idle time per level (never above `BB_GC_IDLE_SECONDS`, never under 2) |
| `B4S_MEM_ADAPT_KEEP_MB` | 64,32,16 | staging rings kept per level |
| `B4S_MEM_ADAPT_FLOOR_MB` | 512 | the texture budget's floor |
| `B4S_MEM_PROFILE` | off | `low`: the sizes below; `auto`: `low` when MemTotal ≤ 8.5 GB |
| `B4S_FREE_REPLACED_ARENAS` | 0 | 1: dense arenas a merge replaced are freed once the GPU is done with them (§6.3) |

Existing switches the plan uses: `B4S_NO_SPARSE`, `B4S_ARENA_MB`, `B4S_STREAM_MB`, `B4S_STAGING_PREWARM_MB`,
`BB_STAGING_KEEP_MB`, `BB_VMA_BLOCK_MB`, `B4S_RESIDENCY_MB`, `B4S_GC_IDLE_MB`, `BB_GC_IDLE_SECONDS`,
`BB_GC_BUDGET_MB`, `B4S_MEM_STATS`.

## 5. Static defaults for phones with 8 GB or less (`B4S_MEM_PROFILE=low|auto`)

`mem_profile()` is a constructor in mem_pressure.c. It runs as libmain loads, after the launcher has set the
environment and before the GPU library reads these sizes. It sets each size only where the environment does not name
it, so env.txt wins. The startup line lists what it set.

| setting | default | profile | why |
|---|---|---|---|
| `B4S_STREAM_MB` | 128 | 64 | The Poco streams up to 705 MB/s: 64 MiB is 0.09 s a round, ~5 frames at 60 fps. 32 would be 2.7 frames, too close. |
| `B4S_STAGING_PREWARM_MB` | 128 | 32 | Battle uploads 1-4 MB a frame. The ring never grew past its 8 prewarmed blocks (memory-footprint.md); in steady state uploads wrap inside the current 16 MiB block, so the others sit idle |
| `BB_STAGING_KEEP_MB` | 512 | 64 | a load's growth is trimmed back |
| `BB_VMA_BLOCK_MB` | 64 | 32 | less free space held in partly used blocks |
| `B4S_RESIDENCY_MB` | 64 | 32 | sparse phones: chunk and spare half the size (battle uses ~30 MiB) |

- **Expected:** −160 to −270 MiB of Vulkan memory, with no change to what is drawn.
- **The one measurement so far:** the Poco's `20261206-d20-rings` run (stream 32, staging 32/32, residency 16, cut
  short) gave −118 MiB more, not the estimated −250, and no crash (memory-footprint.md). The profile's sizes are
  milder than that run's.
- **For no-sparse phones (the Mali, Adreno 6xx):** a smaller `B4S_ARENA_MB` is the largest single lever. It stays
  out of the profile until the Poco arms (§6) show its merges' cost.
- **Not in the profile:** `B4S_GC_IDLE_MB=1`, the idle rule always on. It evicts textures the moment they pass
  20 s unused, also when memory is plentiful. That belongs to the governor, which only does it when short.

## 6. Test plan

### 6.1 Poco X6 (`tools/phone/battle_bench.sh <label> 120 KEY=VALUE…`, apps closed, same session)

Every arm needs `BB_FRAME_STATS=1`, which turns on `B4S_MEM_STATS`.

| label | KEY=VALUE | expect |
|---|---|---|
| `ma-base` | (none) | `memory: governor off`; Vulkan ~787 MiB |
| `ma-on` | `B4S_MEM_ADAPT=1` | Level normal the whole run (summary lines `level 0`); fps, lows and Vulkan memory as `ma-base` |
| `ma-short` | `B4S_MEM_ADAPT=1 B4S_MEM_ADAPT_AVAIL_MB=6000,5000,450` | Simulated pressure: level 2 at once. Images fall by most of the split line's "unused" (~150 MiB). Staging 128 → 32 within ~600 submissions. Residency 128 → 64 (spare given back). No new `Frame gap`; "images made" per 30 s low. |
| `ma-crit` | `B4S_MEM_ADAPT=1 B4S_MEM_ADAPT_AVAIL_MB=6000,5500,5000` | level 3: 3 s idle, staging 16; watch the churn line and the lows |
| `ma-dense` | `B4S_NO_SPARSE=1` | The Mali's arena path on the Poco: device-local ~600-750 MiB; the split line gives `dense arenas X MiB in N, of it Y in M replaced` |
| `ma-dense32` | `B4S_NO_SPARSE=1 B4S_ARENA_MB=32` | arenas and replaced vs `ma-dense`; fps and `Frame gap` (merges copy arenas on the GPU) |
| `ma-dense16` | `B4S_NO_SPARSE=1 B4S_ARENA_MB=16` | same |
| `ma-churn` | `B4S_NO_SPARSE=1 BB_GC_BUDGET_MB=1300` | The Mali's dev27 regime: the collector above its pressure mark, evicting what comes back (`Texture cache: memory pressure … evicted`). The baseline for the next arm. |
| `ma-churn-gov` | `B4S_NO_SPARSE=1 BB_GC_BUDGET_MB=1300 B4S_MEM_ADAPT=1 B4S_MEM_ADAPT_AVAIL_MB=6000,5000,450` | the governor adds no churn on top (it does not lower the marks); the churn guard line appears or not |
| `ma-profile` | `B4S_MEM_PROFILE=low` | Startup line lists the five sizes. Vulkan −160 to −270 MiB. The stream ring shows 0 waits for the GPU; staging stays at 32. |
| `ma-dense-low` | `B4S_NO_SPARSE=1 B4S_MEM_PROFILE=low B4S_MEM_ADAPT=1 B4S_MEM_ADAPT_AVAIL_MB=6000,5000,450` (+ the better `B4S_ARENA_MB`) | the whole low-memory set on the Mali's path |

**What to compare:**

- `Memory:` Vulkan memory and images;
- the `Memory split` lines;
- `Memory pressure` RSS and swap;
- the governor lines;
- the bench's fps, lowest and samples under 18;
- `Frame gap` and image creation time in the frame stats.

### 6.2 The Mali tester (Infinix X6837)

- **Setup:**
  - An APK with this libmain, the same save and battle as dev30, preset Super Ringan, texture quality Otomatis.
  - "Statistik GPU" on in the launcher (`gpu_stats`), so the `Memory:` and `Memory split` lines are logged.
  - Apps closed as usual.
- **Runs, ~5 minutes of battle each, the env.txt line set before starting:**
  1. `B4S_MEM_ADAPT=1`
  2. `B4S_MEM_ADAPT=1` and `B4S_MEM_PROFILE=low`
  3. Only after the Poco's `ma-dense32`/`ma-dense16` pass: run 2 plus the better `B4S_ARENA_MB`.
- **Send:** game.log (Kirim Log).
- **Look for:**
  - the level lines and the time at each level;
  - Vulkan memory against dev30;
  - major faults/s and swap in `Memory pressure`;
  - `onTrimMemory` count;
  - "textures freed" against "images made";
  - mean fps and slow-motion share (dev30: 26 fps, 2 %).
- **Success:**
  - Vulkan memory 250 MiB or more lower;
  - major faults per second and onTrimMemory fewer;
  - fps not lower;
  - images made per 30 s not higher than without the governor.
- **Stop:** the churn line every minute, or lower fps.

### 6.3 Freeing replaced dense arenas (`B4S_FREE_REPLACED_ARENAS=1`, 2026-12-07)

- **What it does:** a merge (`GetDenseArena`) still copies the old arenas into the new one. With the switch, the old
  arenas' VkBuffers and memory then go back to the driver once the GPU has finished every command that may name
  them. Off (unset or 0), they stay allocated as before, and the split line keeps its old text.
- **When "finished" is known:** the packet (draw, dispatch) being bound during the merge may still record the old
  VkBuffer, a submission or more later (a draw bound one slot before the merge; a stream ring wait or an image read
  back can submit before its draw is recorded). So the first call in a later packet gives the old arenas the current
  tick, and they are freed once the GPU has passed it (`ReapRetiredDenseArenas`: `Maintain`, each submission, before
  a new arena). Their `Buffer`s stay in `arenas` as empty shells, so no arena pointer is ever reused.
- **Phone A/B (Poco X6, `tools/phone/battle_bench.sh`, `BB_FRAME_STATS=1`):** `B4S_NO_SPARSE=1` (the Mali's path)
  with `B4S_FREE_REPLACED_ARENAS=0` and `=1`, each at `B4S_ARENA_MB=64`, `32` and `16`. Enter battle twice in each
  run (menu, prep, battle, back to the menu, battle again).
- **Pass:** the startup line `arenas a merge replaces are freed … (B4S_FREE_REPLACED_ARENAS=1)`; in the split line
  `pending free` back to `0 in 0` within seconds after each merge burst and `freed` above 0; dense arenas below the
  `=0` arm at the same page size; no `VK_ERROR_DEVICE_LOST` or device lost, and no geometry or particle artefacts
  over the two battle entries. Only then the Mali tester (§6.2) with the better `B4S_ARENA_MB`.

## 7. Build

- **Files:**
  - `runtime/b4s/mem_pressure.c`: the governor, the profile and the startup line;
  - `video_core/buffer_cache/buffer.h`: `MemStats` arena counters and the `MemGovern` atomics;
  - `video_core/buffer_cache/buffer_cache.cpp`:
    - the arena counters (`GetDenseArena`);
    - no spare chunk while short (`AllocateResidency`);
    - the spare given back (`Maintain`);
    - the split line additions;
    - `b4s_gpu_mem_read` and `b4s_gpu_mem_govern`.
  - `video_core/texture_cache/texture_cache.cpp`: the idle time, the trigger from the governor's budget, counting
    evictions, and the driver budget for the governor;
  - `video_core/renderer_vulkan/vk_staging_buffer_pool.{h,cpp}`: governed keep and idle submissions, and the
    trimmed-bytes count.
  - perf_android.c, vk_rasterizer.cpp and the bb* helpers are not touched.
- **Built on rn4qsla:**
  - Base: HEAD 1e076ee (`git archive`) plus `build/memadapt/memadapt.patch`.
  - The pattern of build_hotfix.sh, in `build/memadapt/build_memadapt.sh`: the tar `b4s_memadapt_runtime.tar`,
    workspace `~/ag/memadapt`, under `flock -x /home/worklabs/ag/b4s-ps4.buildlock`, with the shared tree's
    files put back afterwards.
- **libmain.so** (`build/memadapt/libmain.so`):
  - md5 `b31797fe0c7dbb741f49ee0db6e470cc`
  - sha256 `a6de1b91e5b39d53eab7b19a167bdebfbe9124dd37b4872a173c3734876b0270`
- **Checks:** the four changed sources compile clean with `-Wall -Wextra` (the warnings left are in headers this
  round does not touch).
- **Not run on a phone, and no APK built.**

## 8. Limits and next steps

- **Arenas:** freeing replaced dense arenas after their tick is the prerequisite for small arena pages. It is in,
  behind `B4S_FREE_REPLACED_ARENAS=1` (§6.3), after checking who else holds the old VkBuffer (2026-12-07: the
  descriptor-set cache holds images and samplers only, buffer descriptors are written per draw, the vertex/index
  bind cache lives one command buffer, the memos key on arena pointers that are never reused). After that, a
  sub-allocated dense scheme (bound blocks only) would bring the Mali near the Poco's 128 MiB.
- **onTrimMemory:** Android 13 still sends RUNNING_LOW and RUNNING_CRITICAL to the foreground app; 14 and later do
  not. GameActivity only logs them. Passing the level to native code as one more governor input is a small Java +
  JNI change.
- **The driver's budget on PanVK** follows available memory only below its 2,561 MiB cap. When usage nears the cap
  again, as with full-size textures, the collector churns as in dev27. That is the existing engine rule and was not
  changed.
- **The governor cannot lower the stream ring or arenas at runtime.** Those sizes are fixed at start. That is why the
  profile exists.
