# Stale frame after a trip to the background (every third frame), 2026-12-08

Status (16:10): root cause found in the kernel driver's source; fix written (`buffer_cache.cpp/.h`, in the tree,
not committed) and built on dev46 (test APK below). Phone verification: PENDING (the owner took the Poco at 16:05);
see "Verification" for what is still to run.

## Symptom (Poco X6, Adreno 710, bundled Turnip, dev45)

After the game comes back from the background (minutes away, the phone used meanwhile), one frame in three shows the
picture that was on screen before the trip (the title screen), for good. The user sees it as a black/old-picture
flicker.

## Root cause: KGSL's unbind takes out whole bound ranges

The trigger is the buffer cache's VRAM idle eviction (`BB_VRAM_IDLE_SECONDS`, default 60). After a long hold (the
background, the in-game menu) every VRAM block looks idle, and `EvictVramBlock` evicts all blocks not used in the
first second after the resume (the "Memory" line then says "N MiB unmapped", 1-12 MiB; 0 in normal play). It
queued a sparse unbind of each evicted 16 KiB block (`vk::SparseMemoryBind` with `memory = {}`).

On KGSL that unbind does more than asked:

- Turnip (`src/freedreno/vulkan/tu_knl_kgsl.cc`, `kgsl_submit_add_bind`) sends an unbind as a
  `kgsl_gpumem_bind_range` with `op = KGSL_GPUMEM_RANGE_OP_UNBIND` and `child_id = 0`, inside a
  `KGSL_GPU_AUX_COMMAND_BIND` on the queue's context (ranges applied in order, batches in queue order).
- The kernel (`graphics-kernel/kgsl_vbo.c`, read from LineageOS' sm8650 modules): `child_id == 0` means "unbind
  whatever is there" (`entry = NULL`), and `kgsl_memdesc_remove_range` walks every bound node overlapping
  [start, last] and unmaps each one **whole** (`kgsl_mmu_unmap_range(..., range->range.start, bind_range_len(range))`,
  then maps the zero page over the whole node). It never trims a node to the requested range.
- A bind (`kgsl_memdesc_add_range`) is exact: it trims or splits the nodes it overlaps.

`EnsureResident` binds runs of blocks as one range (one node). Unbinding one 16 KiB block of such a run therefore
unbound all its neighbours too: they read zeros (the zero page) while `resident_ranges` says they are bound, so
nothing ever binds them again. When those neighbours hold the game's per-frame data (a region it writes every frame,
three slots), the draws of one slot in three draw nothing into their display buffer: that buffer keeps its old
picture (the title, or the boot's black), for good.

Every variant the stress test tried fits this, and none of the other explanations does:

| variant (`BB_VRAM_IDLE_SECONDS=1`) | unbind queued? | result | why |
|---|---|---|---|
| normal (dev45) | yes | stale every run | whole-node unbind |
| keep (no eviction) | no | clean | |
| mark (only marked CPU-modified) | no | clean | |
| noslot (slot not reused) | yes | stale | slot reuse is not the cause |
| fullsync (full upload on rebind) | yes | 1 clean, 1 stale | the neighbours are not rebound, so no upload helps |
| fix1 (one bind per range per batch) | yes | stale | ordering inside a batch is not the cause |
| fix2 (each batch waits for the one before) | yes | 1 clean, 1 stale | ordering between batches is not the cause (KGSL keeps it anyway) |
| nounbind (no unbind; the rebind replaces the mapping) | no | clean 2/2 (15:13-15:16) | |

The single clean runs of fullsync/fix2 are runs where the wiped nodes happened not to hold the per-frame data.

Only phones whose Turnip offers sparse buffers on KGSL (VBO support, newer kernels) are affected. Phones without
sparse buffers use dense arenas, where the eviction only re-uploads. One such phone is the Adreno 642L tester on
Android 13: "No sparse buffers: dense arenas" with both TurnipZ 0.5.0 and the bundled Turnip. Mali phones are not
affected either.

## The fix (runtime/gpu/shadps4/video_core/buffer_cache/, blocks marked "B4S, 2026-12-08")

- `EvictVramBlock`: no unbind in the block's current arena (`address_space` for its page); the block leaves
  `resident_ranges`, its slot goes back to the free list (as before), it is marked CPU-modified (as before), and
  `stale_bindings[block] = {arena, chunk memory}` records the mapping left behind. Arenas a wider one replaced
  (`GetArena` migration; never seen in the logs: arena pages are 4 GiB) are unbound as before.
  `B4S_EVICT_UNBIND=1` brings back the old unbind (for A/B tests).
- `EnsureResident`: a bind of a block replaces the mapping the eviction left there (a bind splits KGSL's nodes
  exactly), and the `stale_bindings` entry goes.
- `ProcessIdleBlocks`, before a residency chunk goes back to the driver: the evicted blocks still mapping it are
  unbound first, and the chunk is freed in a later pass (≥5 s, once that submission is done). This keeps the memory
  reclaimable: KGSL holds a child allocation while any range maps it. It also cannot hit live data, since every
  block still mapping an empty chunk is an evicted one. A resident block would hold a slot there, and a bind since
  split it off. Printed the first 8 times and every 100th: "GPU: N evicted blocks still mapping a M MiB residency
  chunk unbound before it goes back to the driver".
- `buffer_cache.h`: `struct StaleBinding { const Buffer* arena; VkDeviceMemory memory; }` and
  `std::unordered_map<u64, StaleBinding> stale_bindings`.

### Review notes

- An evicted block is not read through the arena before it is bound again. Every binding that returns the arena
  (`ObtainBuffer`, `ObtainReadPart`, `CommandWriteTarget`, `ObtainBufferForImage`, `Preupload`, the fault buffer)
  calls `EnsureResident` first. The block is no longer in `resident_ranges` (the generation memo changes), so that
  call binds it. The rasterizer calls `ObtainBuffer` for every binding of every draw. `BB_REC_DEDUP` only skips
  pipeline and vertex-input binds.
- Work already recorded or in flight: an eviction waits until the idle scan's tick is submitted, and evicted blocks
  are never GPU-modified. The old mapping stays until the rebind, so in-flight reads see the same memory as before
  the eviction. The freed slot can go to another block (the stale range then aliases it, unread); that block's bind
  batch still waits for `bind_wait_tick`, exactly as before.
- Memory accounting is unchanged: slots return to the free list at eviction (free_slot_count, "unused" in the Memory
  line). A chunk that holds stale mappings is freed ~5 s later than before. `stale_bindings` costs one map entry per
  evicted, not yet rebound block (1-12 MiB per pause = up to 768 entries).
- All three paths run on the GPU command thread, as `resident_ranges` already does (no locks).
- Not changed (latent, same KGSL rule): `ProcessPendingUnmaps` unbinds in-place ranges the game unmapped. A node
  bound in place that reaches past the unmapped part (a partial munmap of one mapping) would lose its still-mapped
  rest. There is no report of it. The fix would be the same: no unbind for ranges that are bound again anyway, or
  rebind the resident rest after the unbind in the same batch.
- Not done (optional): counting a hold (background, in-game menu) as idle time. With the fix, the eviction after a
  resume is harmless (1-12 MiB re-uploaded as used).

## Verification

Test APK: `C:\Users\DESAIN~1\AppData\Local\Temp\claude\F--\76c7fda0-65eb-43b3-b472-165e487b6bec\scratchpad\fl46\b4s-dev46-flick46.apk`
= dev46 (`build/apk/b4s-0.1.3-dev46-android-arm64.apk`, code 72) with libmain replaced. That libmain (md5 22b5c2a6)
was built in `~/ag/flick46` on rn4qsla from `b4s_audio46_base.tar` + `b4s_dev46_overlay.tar` + the two fixed files
(`flick46d_build.sh`). Debug key (cert c0bebd10, same as dev46). Arms in one APK: default = fix,
`B4S_EVICT_UNBIND=1` = the old unbind.

To run (Poco X6; scripts under the scratchpad's `fl46\`: `session46.sh <apk> <script> ...` takes the lock for 19
minutes, installs, runs, then restores dev46 + `env.txt`):

1. Stress, 5 + 5 alternating: `runs46.sh O1:B4S_EVICT_UNBIND=1 F1 O2:... F2 ...` (each run: fresh start with
   `BB_VRAM_IDLE_SECONDS=1`, flip 300, 3 in-game menu cycles, each followed by a 4 s recording checked by
   `stalecheck.py`). Expected: O stale, F clean.
2. Chunk-free path: F with `B4S_RESIDENCY_MB=8` (small chunks empty and go back): clean, the "evicted blocks still
   mapping ... unbound" line appears, and "MiB freed" grows in the Memory line.
3. The real recipe: `real46.sh <tag> 330`: title, Home, 5.5 min in the background, back, recordings + a menu cycle.
4. Normal play: battle fps and Memory lines, F vs O (no evictions in normal play: both should match).

Results: PENDING.

## Files

- Logs: `build/phone-logs/flick45-*.log` (the previous agent's diag runs; repro1 = a real background repro);
  `build/phone-logs/flick46-*.log` (this round).
- Previous diag sources and scripts: scratchpad `fl\` (`diag5\`, `diag6\`, `variant.sh`, `menucycle.sh`,
  `stalecheck.py`, `flick45_build.sh`). This round: scratchpad `fl46\` (`ph46.sh` with the all-lines focus check
  and the session guard, `session46.sh`, `runs46.sh`, `variant46.sh`, `menucycle46.sh`, `real46.sh`,
  `apply46.py`, `flick46d_build.sh`, `pack46.sh`, `mesa\` = Turnip's `tu_knl_kgsl.cc` and KGSL's `kgsl_vbo.c`).
