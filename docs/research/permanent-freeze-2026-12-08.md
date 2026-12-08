# Permanent freeze at the title screen on the Mali-G925: the GPU driver's shader compiler (2026-12-08)

**Status: cause found from the tester's stall snapshot (strong inference, not yet confirmed on that phone); fix in
libmain, built, compiles without new warnings; not run on a phone (no supported way to load a test libmain without
installing an APK). One env.txt line on the tester's phone confirms or refutes the cause with the shipped 1.0
(section 6).**

Follow-up of [gpu-stall-transition-2026-12-08.md](gpu-stall-transition-2026-12-08.md), whose stall snapshot this
is the first full use of.

## Short answer

- The case: Xiaomi 2602BPC18G (Dimensity 9500, Mali-G925 Immortalis, PanVK r10), app 1.0, Seimbang + shadows,
  30 fps cap, low latency on. **Twice in a row** (`game.log` and `game-prev.log` of
  `b4s-log-1.0-20261208-221951.zip`) the game froze for good at the same place: the first frames of the title
  screen after the opening movie `op_01.mp4`.
- **It is not a PM4 wait, not a display-buffer label, not the flip path and not low latency.** The GPU command thread
  (`shadPS4:GpuComm`) spins on a full core inside a draw (DrawIndexAuto at +0x12e0 of the frame's first command
  buffer chunk) **while it holds the texture cache's lock** (a sound loader thread waits for that lock for 10+ s).
- The one thing under that lock that runs unbounded, with no system call and no wait, and is new in 1.0 and only
  on Malis: the **BC -> EAC/ETC2 transcode shaders** (`B4S_BC_TRANSCODE`, mali-bc-transcode-2026-12-08.md) were made
  at the first upload of their kind, on the GPU command thread, inside `TextureCache::RefreshImage`
  (`TileManager::GetTranscodePipeline` -> `vkCreateComputePipelines`, the driver's compiler, no timeout). The title
  is where new BC kinds first appear (the G76's 1.0 log: 5 transcoded textures through the movie, 11, 23, 48... right
  after it). PanVK r10's compiler on the G925 does not come back (or not within the 20-30 s the tester waited) for
  one of them; the BC7 one (85 KB of SPIR-V with local arrays) is the likeliest.
- **Fix (`B4S_TRANSCODE_ASYNC`, default on; `=0` the old way):** the transcode shaders the mode uses are made from the
  start on threads of their own (`b4s:Transcode`, low priority); a texture is made in EAC/ETC2 only once its kind's
  shader is there, else it stays BC (as with the transcode off). A compiler that never returns now stalls only its
  own thread, and the log says so after 10 s. Plus wait scopes, so the stall snapshot names a driver compile on any
  thread (transcode and tiling shaders).
- Ruled out on the way, with the code: the constant engine's DE-counter wait (a real infinite loop in this shadPS4
  version, fixed upstream, but Basara submits no CCB); WAIT_REG_MEM on a display-buffer label; the flip and present
  path; the B4S_LOW_LATENCY hold.

## 1. The snapshot (game.log of the zip, lines 679-988)

| Line | What it says |
|---|---|
| 679, 682 | `op_01.mp4: over (110421 ms)`, `closed`: the opening movie ends |
| 685-687 | three `Guest image ... format Undefined` warnings: the stencil images `FindDepthTarget` makes for the title's new depth targets (512x512 shadow maps, 960x540 screen); every phone logs them there, not a cause |
| 688-689 | `7.0 fps`, then `0.0 fps` for good (game-prev.log: `13.0 fps`, then 0) |
| 693-695 | `GPU macet` at 3 s: the main thread (SDLThread 12091) waits for frame label 3815 at 0x1042ed8048, reads 3814 |
| 739, 879 | `12185 shadPS4:GpuComm R 104%` / `R 102%`, no kernel wait, `running`, no wait scope, at 3 s and at 10 s |
| 789, 929 | `12260 sSound::LoadThr S 0%`, futex 0xb4000071365a6ba8, the same at 3 s and 10 s (stack below) |
| 813-816 | GPU command thread: decoding queue 0's submission for 3577.9 ms; 3 more queued; last packet `c0012d00` DrawIndexAuto at 0x10200012e0, depth 0; EOP labels decoded 11428 = written 11428 |
| 817-818 | display buffer label 0 is 1; VideoOut: flips 3809, pending 0, current buffer 0 |
| 819-822 | every Vulkan timeline finished; presenter 5 of 5 frames free; present thread idle 3538 ms |

Every other thread sleeps (the draw-preparation workers, the Vulkan recorder, the copy threads, the present threads,
all 36 guest threads in sema/event-flag/usleep waits).

**The sound loader's stack** (`llvm-symbolizer --obj=~/ag/r10/build/libmain.so`, the 1.0 build's unstripped
libmain; the guest thread list names its import as `Cg4srZ6TKbU` = sceKernelRead):

```
libmain+0x120615c  std::mutex::lock                       (libc++ mutex.cpp:30)
libmain+0xc3e604   VideoCore::TextureCache::InvalidateMemory (its std::scoped_lock lock{mutex}; return address at :271)
libmain+0xaf95d0   Vulkan::Rasterizer::InvalidateAfterWrite  (vk_rasterizer.cpp)
libmain+0xaaeb78   runtime_memory_note_write                 (pcport/runtime_memory.c:1126: the GPU side told of a file read)
libmain+0xaaa7f0   touch_for_write / pkg_read                (pcport/runtime_file.c:650/674)
libmain+0xaa6ecc   do_read_untimed / do_read                 (runtime_file.c:685/737)
libmain+0xaa8c6c   sce_read                                  (runtime_file.c:964)
```

(`0xb19bb8`/`0xb19620` in between are stale words of the stack scan: `~RecursiveSharedLock`, `IsMapped`.)

The texture cache's lock is taken only by the GPU command thread (FindImage, UpdateImage's slow path, the collector,
the presenter's PrepareFrame, which also runs on it) and, for the length of `InvalidateMemory` / `UnmapMemory`, by
the threads whose writes or unmaps the GPU side hears of (fault handler, file reads, the runtime's unmap hook).
Every other thread is asleep elsewhere or is the waiter, so the holder is the GPU command thread, and it does not
sleep: **it spins with the texture cache locked.**

## 2. Where it spins

During a draw the lock is held in `TextureCache::FindImage` (looking an image up, making a new one) and in
`UpdateImage`'s slow path (`TrackImage`, `RefreshImage`: detile, transcode, upload). Everything there is bounded
loops over the image's pages, overlaps and mips, Vulkan object creation and staging copies (waits for the GPU there
are scoped and would show), except **two pipeline compiles in the driver**, made lazily on this thread:

- `TileManager::GetTilingPipeline` (the detile shaders, one per tile mode and texel size): since the first port,
  small shaders; the boot and the movie make most of them.
- `TileManager::GetTranscodePipeline` (the BC -> EAC/ETC2 shaders, one per BC kind): **new in 1.0**, only where
  `B4S_BC_TRANSCODE=auto` turns on (PanVK: BC stored decompressed), and made at the first upload of each kind. The BC7
  decoder is ~85 KB of SPIR-V with local arrays; the transcode doc already listed "the first upload of each kind also
  creates its pipeline" and "shader compilers: the BC7 variant" as risks 3 and 5.

A compile that does not return is exactly this picture: a thread `R` at 100 % inside the driver's .so (the snapshot
has no stack for a running thread), no system call, no wait scope, the last packet the draw that bound the texture,
the GPU idle, and the texture cache locked for anyone else.

Why the G925 and why there:

- The only Valhall phone with a 1.0 log is this one, and both of its 1.0 sessions froze at the same frames. Its
  dev47 session (no transcode yet, another PanVK build) passed the title. The G76 (Bifrost, faux123 v1.1.9) on 1.0
  passed it, transcoding 140 textures in that session: its compiler handled every kind.
- Through the movie the G925 had transcoded 6 textures ("6 made"); the title brings the first textures of other BC
  kinds (on the G76 the count goes 5 -> 11 -> 23 -> 48 right after `op_01.mp4: closed`), so a new kind's shader is
  compiled there, under the texture cache's lock, on the GPU command thread.
- Deterministic: a compile that never finishes leaves nothing in Mesa's shader cache, so every start compiles it
  again at the same texture.
- `game-prev.log` has no snapshot: the stall watch fires only for watched waits; there the game's main thread most
  likely blocked in an unwatched one (a file read or a write hook behind the same lock, as the sound loader here).

Not proven: the snapshot cannot show the PC of a running thread, so "compiler of the transcode shader" is inferred
from what can run under the lock, the device pattern and the timing. Section 6 gives the one-line check.

## 3. What it is not

- **WAIT_REG_MEM on a display-buffer label.** The last packet is a DrawIndexAuto at depth 0, not a WAIT_REG_MEM. The
  display-label wait (`liverpool.cpp`, `vo_port->IsVoLabel`) sleeps on a condition variable inside a wait scope ("WAIT_REG_MEM
  on a display buffer's label"); the thread would be `S` with that text, not `R` with none. Label 0 = 1 is the
  normal state: buffer 0 is on screen (VideoOut "current buffer 0"); the next frame draws into another buffer, and its
  `sceGnmInsertWaitFlipDone` sits at the start of context 0's first chunk, before +0x12e0.
- **The flip / present path, low latency.** No flip pending, 5 of 5 frames free, the present thread idle since the
  last flip 3.5 s before (the stuck submission began 40 ms after it). The B4S_LOW_LATENCY hold is a 100 ms bounded
  condition wait at the flip (`driver.cpp` SubmitFlipInternal), not inside a draw.
- **A GPU or driver hang on the GPU side.** Every timeline finished; nothing submitted is pending.
- **The constant engine.** This shadPS4 version has a real infinite loop there: `WAIT_ON_DE_COUNTER_DIFF` computes
  `de_count - ce_count` (wraps whenever the CE is ahead), and each DCB/CCB pair's CE is run to its end after the DCB
  (`ProcessGraphics`), so a CE wait for one more DE increment spins for good with the last packet the DCB's last
  (upstream shadPS4 fixed the count in e6c79a5fe0, #5406, and moved the CE to a global queue in f9d07487dd, #5446).
  A host model of that code (scratchpad `freeze/ce_model.cpp`) spins exactly so. **But Basara never submits a CCB:**
  its only submit, 0xdbce00, calls `sceGnmSubmitAndFlipCommandBuffers` with `xor ecx, ecx; xor r8d, r8d`
  (0xdbcf62: `ccbGpuAddrs` and `ccbSizesInBytes` NULL; the game uses the Gnmx LCUE, no constant engine), so no CE task
  ever exists. Left unchanged.
- **The stencil images** (`format Undefined`): every phone logs them at that point and goes on.

## 4. The fix

`runtime/gpu/shadps4/video_core/texture_cache/`:

- `tile_manager.cpp/.h`: `StartTranscodePipelines()` (called by the texture cache right after `TexMem::Init`) starts
  one thread per transcode kind the mode uses (`TexMem::TranscodesFormat`), named `b4s:Transcode`, nice 10. Each makes
  its shader (`MakeTranscodePipeline`, the code `GetTranscodePipeline` had) and publishes it (`TranscodeBuild`: the
  pipelines, `ready` flags, shared with the threads so that one still compiling at exit touches nothing freed).
  `TranscodeReady(guest format)` says whether a new texture may be made in EAC/ETC2 now. After 10 s without its
  shader a kind logs once: "Texture transcode: the GPU driver has been making the BC7 -> ETC2 RGBA8 shader for N s
  (thread b4s:Transcode): textures of that kind stay BC until it is done". Each finished shader logs "made in N ms on
  its own thread". `GetTranscodePipeline` returns the published pipeline (the old on-demand compile stays for
  `B4S_TRANSCODE_ASYNC=0`).
- `texture_cache.cpp` `FindImage`: a new image gets the transcode format only if `TranscodeReady`; otherwise it is made
  in its BC format, the same as with `B4S_BC_TRANSCODE=off` (correct picture, the driver's decompressed size).
- `tex_mem.cpp/.h`: `TranscodesFormat(format)`, TranscodeFor's format part.
- Diagnostics: `B4sWaitScope` around the transcode and the tiling compiles ("the GPU driver making a texture
  transcode shader", "... a tiling shader (tile mode, bits)"): the snapshot's "waits on" column names a compile on a
  running thread.
- Test switch `B4S_TRANSCODE_HANG_TEST=<kind>,<ms>` (kind 0 BC4/BC5, 1 BC1, 2 BC2, 3 BC3, 4 BC7): making that kind's
  shader first spins `ms` milliseconds on a full core, as a compiler that does not return.

Env: `B4S_TRANSCODE_ASYNC=0` restores the old behaviour (A/B). `B4S_BC_TRANSCODE=off` removes the transcode
entirely (no compile at all).

Cost: up to five shader compiles in the background at start (hundreds of ms of one low-priority thread each on a
fast phone); textures the game uploads before their kind's shader is there stay BC for their lifetime (more memory
for those few, as before 1.0). On a phone whose compiler hangs, one core stays busy at nice 10 until the game is
closed; the log line says so (`B4S_BC_TRANSCODE=off` avoids it).

## 5. Build

`~/ag/freeze` on rn4qsla: `~/ag/r10/src` (the 1.0 tree; the five files were byte-identical to the repo's) plus the
five changed files, the r10 cmake line, under `/home/worklabs/ag/b4s-ps4.buildlock`
(scratchpad `freeze/sh/freeze_build.sh`). Clean build 615/615, 280 warnings as r10's own build log, none in the
changed files (an incremental build of the 25 dependent objects: 0). Stripped libmain `build/freeze/libmain.so`,
21,080,944 bytes, sha256 `71d4b5558042d8bb29d1950be5e36260787e68a2461ebf483851eb5fa6aed7a5`, md5
`78aa727ee7990ff06472aa525c1dc54c`; unstripped for llvm-symbolizer: `~/ag/freeze/build/libmain.so` on rn4qsla.

## 6. Tests

- Compile: the build above.
- Not run on a phone: the app loads libmain only from its APK (`GameActivity.getLibraries`), there is no override,
  and installing an APK was not allowed for this task.
- **The check that settles it, with the shipped 1.0 (no new build), on the tester's G925**, one session each, play to
  the title screen after the opening movie (or skip it), Kirim Log:
  1. `/sdcard/B4S/env.txt`: `B4S_BC_TRANSCODE=off` - the title should come up and the game go on.
  2. `B4S_BC_TRANSCODE=bc1,bc2,bc3,bc4,bc5` (all but BC7) - if it goes on, the BC7 shader is the one.
  Then remove the line. If 1. still freezes, this cause is wrong (the new build's snapshot then names any driver
  compile on the GPU command thread, section 4).
- **Deterministic reproduction for a test APK of this build** (Poco X6, Adreno: the transcode is off in auto,
  `=all` forces it, Turnip samples EAC/ETC2):
  - `B4S_BC_TRANSCODE=all`, `B4S_TRANSCODE_HANG_TEST=4,600000`, `B4S_TRANSCODE_ASYNC=0`: the old behaviour with a
    compiler that spins 10 minutes; expected the G925 picture: frozen at the first BC7 texture, `GPU macet`,
    `shadPS4:GpuComm R ~100%` waiting on "the GPU driver making a texture transcode shader (4, 0)".
  - The same without `B4S_TRANSCODE_ASYNC=0`: no freeze; `b4s:Transcode R ~100%` in a snapshot (if one is taken:
    `B4S_STALL_SNAPSHOT_AT=60`), after 10 s "the GPU driver has been making the BC7 -> ETC2 RGBA8 shader for 10 s",
    BC7 textures stay BC, the other kinds log "made in N ms".
  - `B4S_BC_TRANSCODE=all` alone: five "made in N ms" lines at start, the picture as before.

## 7. Open risks

- The cause is inferred, not seen (section 2). If the tester's check 1 still freezes, the next snapshot of this build
  shows whether a tiling compile is the one (wait scope) or something else under the texture cache's lock.
- A tiling shader compile that hangs would still freeze (made on the GPU command thread, needed for the upload, no
  BC-style fallback); it is now named in the snapshot. The MSAA blit pipelines (`blit_helper.cpp`) are also made
  lazily under the lock (not named; the game draws no MSAA targets as far as the logs show).
- The snapshot still has no PC for a running thread. A one-shot signal to the GPU command thread when it is `R` in a
  stall (its handler stores pc/lr/sp; the snapshot thread walks the stack with process_vm_readv as it already does)
  would name any such loop from one tester log; not done here (the snapshot avoids signals by design).
- Textures uploaded in the first fraction of a second stay BC (decompressed on PanVK): a little more memory than 1.0
  for those.
- On a compiler that never returns, a `b4s:Transcode` thread keeps a core busy (low priority) for the session.
- Unrelated but real: the constant engine loop in section 3 would hang any game that submits CCBs; Basara does not.
