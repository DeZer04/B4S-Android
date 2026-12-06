# Memory footprint: where the game's 3 GB go, and what to take off (2026-12-06, agent MEM)

The Osaka battle's 10-14 fps minutes come from the kernel reclaiming memory (docs/research/battle-stutter.md,
"Phone results"): kswapd and zram work, lmkd kills, and apps that restart, all on the big cores. With the other
apps closed there was no slow interval. The game's own share is about 1.8 GB of RSS plus 1.3 GB of Vulkan
memory, which together is a quarter of the Poco X6's 11.3 GB. On a phone with 6-8 GB it is half the RAM.

**Short answer:**

- **The biggest item is memory nothing reads.** The buffer cache's BDA page table takes 512 MiB and its fault
  buffer takes 8 MiB. Only shaders with direct memory access read them (`BB_DIRECT_MEMORY_ACCESS=1`, off by
  default). They are now 64 KiB placeholders unless that flag is on. This is the default, because the code shows
  it is safe: −520 MiB of Vulkan memory, about 40 % of it, with no change to what is drawn.
- **Four more reductions sit behind flags (default off), each with its estimate:**
  - the stream ring: −96 MiB;
  - the upload staging ring: −96 MiB;
  - the residency chunks: −64 to −80 MiB;
  - an idle rule for the texture collector: 0 to −150 MiB, measured by the new stats.
  - Together they come to roughly −250 to −400 MiB. They need a phone run to show that the fps stays the same.
- **The guest memory (1.15 GB of shmem) is touched memory, not reserved memory.**
  - The game allocates 3,059 MiB of direct memory and touches 0.2 GB at boot, 0.8 GB at the title and 1.15 GB in
    battle.
  - It never releases direct memory in battle. Its own heaps free inside those allocations, which we cannot see.
  - Releases and flexible-memory unmaps already punch holes in the memfd.
  - This round adds the measurement of what is touched, swapped and zero-filled per allocation. Reductions there
    come after it.
- **The launcher warns before Main** when less than 3 GB is available, or when Android reports low memory.
  - Buttons: "Lanjutkan" / "Batal", plus "Jangan tampilkan lagi". It never blocks the game.

## 1. The accounting

### Vulkan memory (device memory: kgsl on the phone, not counted in RSS, not swappable)

These are the `Memory:` lines of `20261206-q19-base` (dev19, apps closed, Osaka battle). The pieces come from the
code. The new `Memory split` line (section 3) logs them directly.

| | at boot (first `Memory:` line) | battle (end of run) |
|---|---|---|
| Vulkan memory (VMA blocks + residency) | 948 MiB | 1302 MiB |
| VMA blocks / of them in use | 884 / 852 | 1174 / 1133 |
| Vulkan images (texture cache) | 34 | 315 (482 images) |
| **BDA page table** (`2^40 / 16 KiB` blocks × 8 B) | **512** | **512** |
| fault buffer (a bit per block) | 8 | 8 |
| stream ring (`STREAM_BUFFER_SIZE`) | 128 | 128 |
| upload staging ring (8 prewarmed 16 MiB blocks) | 128 | 128 |
| constant ring (`vk_constant_ring.h`) | 32 | 32 |
| small (GDS, fault readback, presenter, null resources) | ~10 | ~10 |
| VMA block slack (64 MiB image blocks) | 32 | 41 |
| residency (guest blocks in VRAM): one 64 MiB chunk + a 64 MiB spare | 64 (50 unused) | 128 (99 unused; 29 used) |

- **The check:**
  - At boot, the VMA memory in use is 852 MiB = 34 (images) + 512 + 8 + 128 + 128 + 32 + ~10.
  - In battle it is 1133 = 315 + 808 + ~10.
  - With 64 KiB sparse blocks the table would be 128 MiB and the fault buffer 2 MiB. That would leave about 390 MiB
    unexplained at boot. So Turnip's sparse alignment is at most 16 KiB (`MIN_BLOCK_SIZE`), and the table is
    512 MiB.
  - The new startup line `GPU: BDA page table … (blocks of N KiB; … at full size)` states it outright.
- **The upload ring never grew past its 8 prewarmed blocks.**
  - Up to `BB_STAGING_KEEP_MB` (512) the ring is never trimmed, so a single growth would have stayed in these
    numbers.
- **The texture collector never ran.**
  - On the phone its trigger is 70 % of the driver's budget, which is ~3.4 GB. The game uses 1.3 GB.

### The process (RSS: 1807 MB in q19-base's battle)

| | MB | what it is |
|---|---|---|
| shmem | 1156 | the guest memory's memfd as mapped. RSS counts a page once per mapping: pages seen through both the guest's view and the backing view (host copies, uploads, labels) count twice, so the real figure is lower. The split line has the exact one. |
| anon | 499 | the runtime's heaps, FEX, the GPU library's CPU data, the driver's CPU side. In `s19-base` (other apps open) 300 MB of it went to swap (anon 188, swapped 357) without the game noticing: much of it is cold. |
| file | 152 | librecomp.so (111 MB) and the other libraries' pages: reclaimable at no cost. |

**The guest memory (`Runtime: direct allocation` lines; the same in every run):**

| offset | size | type | host prot | likely use |
|---|---|---|---|---|
| 0x0 | 128 MiB | 0 | CPU RW, GPU R | heaps |
| 0x8000000 | 256 MiB | 0 | CPU RW, GPU R | heaps |
| 0x18000000 | 80 MiB | 0 | CPU RW, GPU R | |
| 0x1d000000, 0x1d100000, 0x1f100000 | 1 + 32 + 2 MiB | 0 | CPU RW, GPU R | |
| 0x1f400000 | 512 MiB | 0 | CPU+GPU RW | GPU data |
| 0x3f400000 | 2048 MiB | 3 | CPU+GPU RW | textures, vertex data, render targets |

Plus 3 MiB of flexible memory (the libc heap). Pages exist only once touched, through reads too, because a read
of a hole in a shared mapping allocates a page. Shmem RSS grows over the run:

- 213 MB at boot;
- ~800 MB at the title;
- 915-1,030 MB in the menus;
- 1,040-1,100 MB at character select and the battle load;
- 1,156 MB in battle.

It never shrinks unless the kernel swaps it out (`s19-mesh`: 835).

**What "release the pages the game freed" can and cannot do:**

- `sceKernelReleaseDirectMemory` and the release of flexible memory already punch holes (`fallocate` in
  `zero_phys`/`flex_free`).
- The game releases nothing in battle. MT Framework manages its heaps inside the allocations above, and a free
  there is a write to the game's own free list, which we do not see.
- Dropping a page behind the game's back loses data if the game writes it between our check and the drop. There
  is no atomic "drop if still zero" for shmem.
- So nothing is dropped this round. The split line first shows how much of the touched memory is zero-filled
  (`B4S_MEM_ZERO_EVERY=8`, below). If it is large, the readers that fault in holes are the next target, not the
  pages themselves.

**Duplicate CPU and GPU copies of textures:** the 315 MiB of images are copies of texture data that also lives in
the 2 GiB guest allocation.

- The guest copy is needed whenever an image is uploaded again, so it cannot be dropped.
- Paging it out to zram ahead of time (`MADV_PAGEOUT`) would save little. BCn data compresses poorly, and the
  compression is the very reclaim work that slowed the battle.
- It is also blocked while the backing view maps the same pages (mapcount 2).
- Not built.

## 2. What was built

| # | Reduction | Switch | Default | Saves (Vulkan memory) | Basis / risk |
|---|---|---|---|---|---|
| 1 | BDA page table and fault buffer as 64 KiB placeholders, their entries not written | `B4S_BDA_TABLE=full` restores them | **on** (proposed default, by code reading) | **−520 MiB** | Only `get_bda_pointer` reads them, in shaders made with `BB_DIRECT_MEMORY_ACCESS=1`. The shader cache's profile includes that flag, so no cached shader can read them either. With the flag on, the tables stay full. Also saves the staging copies of BDA entries at each residency bind. |
| 2 | Stream ring 32 MiB instead of 128 | `B4S_STREAM_MB=32` (32-128) | off | −96 MiB | The largest single reservation is 16 MiB (`STREAM_PAD_MAX`); bindings are ≤128 KiB. Safe while a round of the ring takes well over the 2-3 frames in flight: the split line prints MB/s, seconds per round and the GPU waits on wraps. |
| 3 | Upload staging: 2 prewarmed blocks instead of 8, trimmed back to 2 | `B4S_STAGING_PREWARM_MB=32 BB_STAGING_KEEP_MB=32` | off | −96 MiB | Battle uploads 1-4 MB a frame. A load that needs more grows the ring (a 16 MiB block costs ~2 ms to allocate and clear) and it is trimmed 3000 submissions after. `B4S_STAGING_PREWARM_MB` is new (vk_staging_buffer_pool.cpp, one line); `BB_STAGING_KEEP_MB` already existed. |
| 4 | Residency chunks of 16 MiB instead of 64 (and a 16 MiB spare) | `B4S_RESIDENCY_MB=16` (8-64) | off | −64 to −80 MiB | Battle keeps 29 MiB of guest blocks in VRAM: in 16 MiB chunks that is 48 + 16 spare instead of 64 + 64. A chunk goes back once empty (`BB_VRAM_IDLE_SECONDS`, 60, moves idle blocks out); more vkAllocateMemory calls when blocks are bound (each smaller). |
| 5 | The texture collector's idle rule from N MiB on | `B4S_GC_IDLE_MB=1` (always) | off | 0 to −150 MiB (the split line's "unused for the collector's idle time") | Images unused for `BB_GC_IDLE_SECONDS` (20) and not GPU-written are freed, up to 10 per submission. One that comes back is uploaded again: a hitch like an area change, when a rarely used texture (a special attack's effect) returns after more than 20 s. The pressure marks stay the driver's, so no faster eviction. `BB_GC_IDLE_SECONDS=60` makes it milder. |
| - | `BB_IMAGE_REUSE_MB` (existing) | | off | adds memory | It parks freed image memory for reuse, which is the opposite of a reduction. Keep it off. |

Sum:

- **Default:** −520 MiB, so Vulkan memory goes from ~1300 to ~780 MiB in battle.
- **With 2-4:** about −250 MiB more, to ~530 MiB.
- **With 5:** whatever the idle images are.

None of these change the RSS. A smaller Vulkan footprint still frees the same system RAM, and kgsl memory is
the kind the kernel cannot swap.

## 3. The new measurements (`B4S_MEM_STATS`, on with `BB_FRAME_STATS=1`)

Every `B4S_MEM_SPLIT_S` (30; 0 = off) seconds, from the perf monitor thread (`runtime/b4s/mem_pressure.c`), three
lines:

- **`Memory split (N ms): guest memory: …`** (`runtime_memory_usage`, pcport/runtime_memory.c):
  - the direct and flexible memory the game holds;
  - the memfd's pages (`fstat` blocks: in RAM and swapped out);
  - per allocation, the MiB in RAM (`mincore` on the backing view, which faults nothing in).
  - With `B4S_MEM_ZERO_EVERY=N` it also estimates the zero-filled share from every Nth page in RAM, read with
    `pread` (no mapping, so RSS is unchanged).
  - That option is off by default, because the reads mark the sampled pages as used and so change what reclaim
    takes.
- **`Memory split: GPU memory …`** (`b4s_gpu_memory_split`, buffer_cache.cpp):
  - VMA blocks and residency;
  - images, with those unused for the collector's idle time and how many of them are GPU-written;
  - buffers by type: device-local with the BDA table and the fault buffer; stream with the ring; upload staging;
    readback (`MemStats` in buffer.h, counted in `UniqueBuffer::Create`/`Destroy`);
  - other VMA memory;
  - the stream ring's MB/s, seconds per round, wraps and waits for the GPU.
- **`Memory split: N mappings read in N ms; …`**: `/proc/self/smaps` by group, Rss/Pss/swapped:
  - the guest view, the backing view, the rest of the guest window;
  - the GPU driver (kgsl), dma-buf, the malloc heaps, other named anonymous memory, `[anon]`;
  - libraries by name;
  - plus the kgsl driver's per-process files (`/sys/class/kgsl/kgsl/proc/<pid>/`, values read as bytes) when the
    app may read them.
  - It settles the open questions: Pss against Rss of the two views gives the double count. A kgsl Rss shows
    whether mapped Vulkan memory is part of shmem/file RSS. The anon groups say what the 500 MB are.
  - The kernel walks the page tables under the mmap lock for this. Its time is in the line, expected to be a few
    ms.

**Startup line:** `GPU: BDA page table N MiB, fault buffer N KiB (blocks of N KiB; N MiB and N KiB at full size):
placeholders …`. With a flag set: `GPU: stream ring … residency chunks …` and `Texture cache: images unused …
(B4S_GC_IDLE_MB)`.

## 4. The launcher warning

- **Files:** `LauncherActivity.launchChecked`, `AppFiles.memoryWarning` (pref `memory_warn`, default on), and a
  toggle in Pengaturan > Performa: "Peringatan memori sebelum main".
- **When it shows:** on Main, after the .pkg check and the GPU notice, when
  `ActivityManager.MemoryInfo.availMem` < 3 GB (decimal, as shown) or `lowMemory` is set.
- **When it does not show:** when a running game is brought back, or for the scripted tests (`autostart`).
- **The dialog** (the launcher's Sheet, Indonesian like the rest of the launcher):
  - Title: "Memori HP hampir penuh".
  - Text: "Tersedia 2.4 GB dari 11.8 GB RAM (sistem sedang kekurangan memori)."
  - Paragraph: "Tutup aplikasi lain dulu (tombol Recent → Hapus semua) agar battle tidak patah-patah. Kalau
    memori kurang, HP menutup dan membuka ulang aplikasi di tengah battle, dan frame rate turun."
  - A "Jangan tampilkan lagi" row with the launcher's switch.
  - Buttons: "Lanjutkan" (accent, starts the game) and "Batal" (back to the launcher; Back does the same).
  - The switch takes effect with either button.
- **Logcat:** `B4S/app memory notice: available … MB of … MB, low …` each time it shows.

## 5. Phone arms

**Setup:**

- One APK: `build/mem/b4s-0.1.3-mem-android-arm64.apk`.
- Each arm: `SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh <label> 120 KEY=VALUE...`, all in
  the same session.
- Same background apps for every arm, ideally closed.
- With the apps closed the slow phase does not happen, so these arms measure memory and fps cost, not the
  stutter.
- For the stutter itself, run `mem-base`/`mem-full` once more with the usual apps open.

**What to compare:**

- `Memory:` Vulkan memory;
- the `Memory split` lines;
- `Memory pressure` RSS/available;
- the bench's fps, lowest and samples under 18 fps;
- `Frame gap` at the battle load.

| label | KEY=VALUE | expect |
|---|---|---|
| `mem-full` | `B4S_BDA_TABLE=full` | the old footprint: Vulkan memory ~1300 MiB in battle; startup line "full (B4S_BDA_TABLE=full)" |
| `mem-base` | (none) | Vulkan memory ~780 MiB (−520); fps and lows as `mem-full`; the startup line names the block size (16 KiB expected) |
| `mem-rings` | `B4S_STREAM_MB=32 B4S_STAGING_PREWARM_MB=32 BB_STAGING_KEEP_MB=32 B4S_RESIDENCY_MB=16` | ~−250 MiB more (~530); the split line: stream ring rounds of several seconds and 0 waits; no new `Frame gap` at the battle load |
| `mem-gc` | `B4S_GC_IDLE_MB=1` | images down by the split line's "unused for the collector's idle time" of `mem-base`; watch `images registered` in battle frames and the lows |
| `mem-zero` | `B4S_MEM_ZERO_EVERY=8` | measurement only: the zero-filled share of each guest allocation |

**If `mem-rings` holds the fps:**

- 2 and 3 are candidates for defaults (`B4S_STREAM_MB=32`; prewarm and keep 32).
- So is 4, if a run with area changes (story mode) shows no new hitch.

## 6. Risks

- **Item 1 (default):**
  - A shader that reads the table while `BB_DIRECT_MEMORY_ACCESS` is off would read a 64 KiB buffer. No path
    makes one: the info pass adds the table only with the flag on, and the cache profile wipes shaders made with
    another setting.
  - Undo: `B4S_BDA_TABLE=full`.
- **Smaller rings (2, 3):** a burst larger than the ring waits for the GPU (stream ring) or allocates a block
  (staging). Both are counted in the split line.
- **The idle collector (5):** an image freed after 20 s idle is uploaded again when it comes back, which can
  cause a hitch.
- **The smaps walk every 30 s:** a few ms of mmap-lock read time on the perf thread. A guest `mprotect` or `mmap`
  in that window waits for it. `B4S_MEM_SPLIT_S=0` turns it off.
- **The libmain:** it holds the shared tree's other agents' applied changes as of 17:00 (NDRAW, GPU), as every
  delta build does.

## Build

- **Delta:**
  - `buffer_cache/{buffer.h,buffer.cpp,buffer_cache.h,buffer_cache.cpp}`
  - `texture_cache/{texture_cache.h,texture_cache.cpp}`
  - `renderer_vulkan/vk_staging_buffer_pool.cpp` (the prewarm flag only)
  - `pcport/runtime_memory.c`
  - `b4s/mem_pressure.c`
  - the app's `LauncherActivity`, `AppFiles` and `SettingsPage`
- **Built on rn4qsla** with `C:/Users/user/b4sps4_merge_build_mem.sh` (workspace `~/ag/mem`, base HEAD 596c813),
  with no warnings in these files.
- **libmain.so** (`build/mem/libmain.so`):
  - sha256 `47a83640ec8ea7e9f0be1354fcbff2455a28c6271517d6746c69da31d41555a7`
  - md5 `4d20afb9e1206110223e924036ad9a6e`
- **APK** (`build/mem/b4s-0.1.3-mem-android-arm64.apk`, version 0.1.3-mem, code 30; also in `build/apk/`):
  - sha256 `C112A5390857A8A6403787859E3F6F891C70E40602269D0827D14AE0B0751096`
- Not run on the phone.

## Phone results (2026-12-06, dev20)

- Default (BDA placeholder): Vulkan memory 779-783 MiB, the startup line confirms 16 KiB blocks ("BDA page table 0
  MiB, fault buffer 64 KiB … 512 MiB and 8192 KiB at full size"). No crash, screenshots identical.
- `B4S_BDA_TABLE=full` (20261206-d20-bdafull): 1,298 MiB, and the phone squeezed the game much harder: 417 MB of
  it swapped and RSS down to 810 MB, 34 of 61 intervals slow against 14 of 63 (that run was also hotter).
- Small rings (20261206-d20-rings, cut short by an overlapping script): Vulkan memory 661 MiB, i.e. −118 MiB more,
  not −250 as estimated. To be repeated.
- The launcher warning was not seen on the phone yet (the bench's autostart skips it by design).
