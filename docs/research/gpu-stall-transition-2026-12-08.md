# Permanent "GPU macet" at scene transitions, 2026-12-08

Status (2026-12-08 evening): not reproduced (the Poco X6 was away; the test session below is written and waiting).
The logs cannot settle (a) a GPU that hung, (b) the port's threads waiting for each other, or (c) a frame label that
was never queued, but they rule out a lot and point at the present path:

- every permanent freeze is the game's frame-label wait, 1-13 log lines after a story briefing starts loading;
- no thread was in a *watched* wait for the GPU (that would have printed "a GPU submission (fence)");
- the one wait for the GPU that the GPU command thread makes at every flip and that had **no watch** is
  `Presenter::GetRenderFrame`'s `waitForFences(present_done, UINT64_MAX)`. On a Mali-G615 the same transition ended
  in "Device lost during waiting for a frame" in exactly that wait (dev36). On drivers that do not report a lost
  device, that wait never returns, the command stream stops before the next frame's end-of-pipe label, and only the
  label watch fires: the freezes look exactly like that;
- on Mali the freezes start with dev38's "Mali safe present settings" (FIFO, low latency off, PanVK's own present
  thread): 0 freezes in 33 briefing loads before (but 7 sessions with a lost device), 6 in 61 after.

So the likeliest answer is (a) seen through the present path: the GPU work of the briefing's first frames does not
finish (the present submission waits for the frame's own work, so a hang in either, or in the driver's WSI, keeps
the present fence unsignalled). (b) through the present thread (blocked in `vkAcquireNextImageKHR`,
`vkQueuePresentKHR` or waiting for the recording thread's submission) gives the same picture. The diagnostic build
now watches that wait and takes a snapshot that tells these apart. No fix yet: the evidence does not point at one
defect in our code.

## The freezes (all tester logs re-checked)

A sub-agent went through all 204 zips in `F:\log sumeragi\tester` (19 phones). After removing duplicated sessions
(game-prev.log of one zip = game.log of the one before), 18 sessions contain "GPU macet":

- **8 permanent freezes, every one a label wait** ("a GPU label the game waits for"), 1-13 log lines after a story
  briefing starts loading (`open(.../sa/PS4/mNNN_ex.arc) -> not found` + `briefing_ex.arc`):

  | Session | Phone, driver, app | Low latency (frames ahead) | Present-pass extra | Route into the briefing | Mission |
  |---|---|---|---|---|---|
  | S1 | Adreno 650 POCO F4, TurnipZ 0.5.0, dev35 | on (1) | GSR | after a free-mode mission (18-draw result screen) | m512 |
  | S2 | Adreno 650 POCO F4, TurnipZ 0.5.0, dev40 | on (1) | GSR + HUD | after a mission | m502 |
  | S7 | Mali-G57 X6881, PanVK faux123 v1.1.9, dev39 | off (2) | HUD | after movie fr-bg_00 | m512 |
  | S8 | Mali-G57 X6881, faux123, dev45 (game-prev) | off (2) | HUD | after intro movie evp037_20 | m509 |
  | S9 | Mali-G57 X6881, faux123, dev45 (game.log, 22 min) | off (2) | HUD | after a mission (m035) | m502 |
  | S10 | Mali-G615 X6876, JimVulkan r10, dev41, **FEX only** (no librecomp) | off; env.txt has BB_FRAMES_AHEAD=1 | HUD | after movie evp034_20 | m500 |
  | S11 | Mali-G76 S10+, faux123, dev39 | off (2) | HUD | after movie fr-bg_00 | m514 |
  | S12 | Mali-G76 S10+, faux123, dev39 | off (2) | HUD | after movie evp037_20 | m500 |

- **9 recovered stalls** (and one low-memory kill) are a different problem: fence waits ("a GPU submission
  (fence)") at the opening movie (Adreno 830, Mali-G52) or in heavy missions on a Mali-G76 with 11-44 MB of free RAM;
  they go on after 3-12 s.
- The Adreno 6xx device-lost faults with breadcrumbs naming shaders (realme 642L; POCO F4 with the bundled Turnip,
  mid-mission) are a separate bug and are left out here.

### What every freeze looks like (the 200 lines before each, lined up)

Without the periodic statistics, the last lines before each freeze are the same:

1. A loading screen: the "GPU stats" lines go to 10-28 draws a frame at 30 fps.
2. The briefing's archives stream in: 94-145 MB in 2.5-6 s (`pkgfs load`: `rom/ui/battle_prepare.arc` 57.6 MB,
   `rom/ui/coinShopTex.arc` 37.3 MB). Route (a), after a movie: the archive pair is opened twice; route (b), after a
   mission: once.
3. 1-13 more frames (the 1-s perf line shows 3-13 fps), then nothing: no flip, no "GPU stats", no EOP or label-wait
   line, and **no line at all from any GPU component afterwards** (the only later lines are the periodic perf,
   pkgfs, recomp and memory lines, the UI, and the tester's menu opens).
4. "GPU macet" 3 s (S8: 6 s) after the frame label wait began; never "went on".

What is not there: no compute-queue submissions (`0.0 compute queue submissions/frame` in the last windows), no CPU
flips (`sceVideoOutSubmitFlip` is never logged: every flip is an EOP flip), no movie in route (b), no swapchain
recreation, no surface or focus change (S7 had a focus false/true pair around the briefing), no new dense buffer
arena (S2 576 MiB in 9, S10 192 MiB in 2, before and after), no Vulkan images created for the briefing (S2's
"Vulkan images" stays at 214 MiB). The briefing's 3D portrait pass (a 512x512 colour + depth pass that the Mali-G615
logs show right after the same loads) is never reached in the frozen sessions.

After the freeze the GPU threads sleep: "CPU contention" shows the GPU path at 0.01-0.03 cores and the process at
0.3-0.6 (mostly the sound threads); the recomp line settles at ~146k FEX entries and ~110k HLE calls per 10 s in
every session (the game's other threads idling). The window with the freeze has a burst of HLE calls in route (b)
(4.5-5.9 M per 10 s: the loader's host memcpy/memset calls).

### The same transition elsewhere

- Mali-G615 dev36 (JimVulkan r10), three sessions (zips `…dev36-20261207-114503` and `…115134`): right after the
  briefing (`m502`/`m500`), "GPU [Debug] <Critical> vk_presenter.cpp:1644 GetRenderFrame: Assertion Failed! Device
  lost during waiting for a frame". dev36 had no HUD yet (the later dev37-39 losses on that phone were put down to
  the HUD drawn into the frame): the GPU work of the briefing's first frames (the frame, and its present that waits
  for it) did not finish, and GetRenderFrame's fence is where it showed.
- Mali-G52 realme with soulexit PanVK (dev35/36), four sessions: device lost 4-13 lines after the m500 briefing, in
  `Semaphore::Wait` or GetRenderFrame.
- The launcher's own note (GameActivity.java, dev38): "Malis with PanVK hung entering battles with MAILBOX and the
  low-latency image count (a G52 with faux123, a G615 with JimVulkan r10)". FIFO + PanVK's present thread replaced
  those hangs with these.

### Present settings against freezes (Mali, faux123 and r10)

Counted by `scratchpad/stall47/tools/present_extras.py` over every distinct session (briefing loads = groups of
`briefing_ex.arc` opens; free-battle briefings count too):

| App | Present settings | Sessions | Briefing loads | Permanent freezes | Sessions with a lost device |
|---|---|---|---|---|---|
| dev25-dev36 | low latency on, MAILBOX or FIFO, no PanVK present thread | 40 | 33 | 0 | 7 |
| dev37 | FIFO, low latency off, no present thread | 4 | 2 | 0 | 0 |
| dev38-dev45 | FIFO, low latency off (frames ahead 2), `PANVK_ANDROID_PRESENT_THREAD=1` | 52 | 61 | 6 | 3 |

On Adreno only TurnipZ 0.5.0 froze (S1, S2, both with Snapdragon GSR in the present pass); the bundled Turnip and
Mainline Turnip passed over a hundred briefing loads (most of them the Poco X6's benchmark route) without one.
Small numbers and confounded (driver, HUD, app version move together), but they point the same way as the
GetRenderFrame device losses: the present path at the first frames of the briefing.

## What the logs rule out

- **The recompiler**: S10 ran FEX only (B4S_RECOMP=none) and froze the same way.
- **BB_FRAMES_AHEAD**: both POCO F4 freezes ran with low latency on, which sets BB_FRAMES_AHEAD to 1
  (`b4s_pacing.cpp` DefaultFramesAhead); S10's env.txt had BB_FRAMES_AHEAD=1. What it changes: the GPU command
  thread, preparing each flip (`Presenter::PrepareFrame`), waits for the GPU to finish the frame one flip back instead
  of two, so the CPU side runs at most one frame ahead of the GPU. The Mali-G615's long stable sessions with it
  passed briefings m509-m514, but sessions without it pass them too: the freeze is intermittent.
- **A spinning GPU thread**: the GPU path sleeps after the freeze, so the GPU command thread is not in the
  WAIT_REG_MEM loop (a busy loop: a full core).
- **The submission lock**: WaitGpuIdle and WaitPreviousFrame print a warning every 3 s while they block the game's
  submitting thread; no frozen session has one (the ones in the G57 log are during the in-game menu, by design).
- **A fence the port forgot to write**: the last "EOP fences: N decoded, N labels written, 0 pending" before each
  freeze has nothing pending.
- **An instrumented wait for the GPU**: `Semaphore::Wait` (the frames-ahead bound, the presenter's wait for the
  previous present's work, `Scheduler::Finish`) notes "GPU macet: a GPU submission (fence)"; none of the 8 freezes
  has that note.

## Where the frame label comes from, and where it can stop

1. The game's main thread waits for the frame label (`sRender+0x11008c8 == sRender+0x11008d0`, the previous frame's
   number) at four sites the loader patches into `b4s_label_wait` (`b4s/label_wait.c`; `loader.c`
   `sleep_on_gpu_labels`, image offsets 0xdbe3cc 0xdbe9eb 0xdbecc6 0xdbed36), asleep on a futex.
2. The label is an EVENT_WRITE_EOP at the end of the previous frame's DCB (sceGnmSubmitAndFlipCommandBuffers).
3. The GPU command thread (`shadPS4:GpuComm`) decodes it: in the default mode (BB_HONEST_LABELS off, no draw pipe)
   `RunEventWriteEop` waits for the host copies and deferred signals before it (`WaitHostCopies`,
   `WaitDeferredSignals`), then `SignalEop` stores the label and wakes the futex. The label does not wait for the GPU.
4. At each flip the same thread prepares the frame: `SubmitFlipInternal` -> `PrepareFrame` -> `GetRenderFrame` (a
   free frame from the pool, then **its last present's fence, with no timeout and, until now, no watch**), then the
   BB_FRAMES_AHEAD wait (watched). The present thread (`bb:Present`) waits for the frame's submission
   (`WaitSubmitted`, no watch), acquires (`vkAcquireNextImageKHR`, no timeout), blits and presents under the queue
   lock, and returns the frame to the pool.

So when the GPU (or the driver's present thread) never finishes a present, the GPU command thread stops at the next
flip in GetRenderFrame, one to three frames later (the pool), and the game waits for a label that is never decoded.

| | GPU command thread | Vulkan timelines | Typical other thread |
|---|---|---|---|
| (a) GPU / driver hang | in GetRenderFrame's present fence (now a "GPU macet" of its own), or behind the queue lock | work handed to the queue, not finished, the same at 10 s and 30 s; GPU load busy | present thread inside the driver (acquire, present) or idle |
| (b) port deadlock | in a CPU-side wait (host copies, deferred signals, a cache lock, the free-frame pool) | all finished; GPU idle | the thread it waits for, itself waiting (e.g. a host thread in "a command for the GPU command thread", the present thread in WaitSubmitted) |
| (c) label never queued | idle, nothing queued, the label one frame behind | all finished | the game's render thread in some import (a kernel object, a flip event) |

## The diagnostic (built on dev46)

### GetRenderFrame's wait, watched

`vk_presenter.cpp` `GetRenderFrame`: the present fence is waited for in 1 s steps under a stall watch, so this wait
now says "GPU macet (GPU stall N): a frame's last present on the GPU (present_done) has taken 3.0 s" (and "went on
after" if it does). Same semantics as before (it still waits until the fence signals or the device is lost).

### The stall snapshot

When a watched wait becomes a stall (3 s without any progress, the app in front), and again at 10 s and at 30 s of
the same wait, a thread of its own (`b4s:StallSnap`) logs a snapshot; its lines start with `[stall N]`. It runs off the
stalled thread: a snapshot that blocks in the driver blocks only itself, and the stalled wait recovers as before. At
most `B4S_STALL_SNAPSHOTS` per run (default 9; 0 turns it off). Nothing runs per frame: the waits below cost a clock
read and four relaxed stores, the GPU command thread two relaxed stores a packet.

1. **The label waits in progress** (`label_wait.c` `b4s_label_stall_report`): thread, guest call site, label address,
   the value expected and the value there now (behind / met with a lost wake / past it), how long.
2. **Every thread** (`gpu_stall.c` `thread_table`, from `/proc/self/task`): name, state, CPU used over 0.5 s (a spinning
   thread shows ~100 %), the kernel wait channel, the syscall (futex address, ioctl), what it waits on
   (`b4s_wait_begin`) and since when, and the return addresses on its stack (`module+offset`: the stack is read from
   the syscall's stack pointer with process_vm_readv and every word right after a BL/BLR in a mapped module counts;
   symbolize libmain frames with `llvm-symbolizer --obj=build/stall47/libmain-stall47e.unstripped.so 0x...`). No
   signals are sent to any thread. Also the GPU's own load over the same 0.5 s where the kernel shows it (kgsl
   `gpubusy`/`gpu_busy_percentage`, `/sys/kernel/gpu/gpu_busy`, Mali `utilization`, MediaTek ged).
3. **The guest threads** (`cpu_fex.cpp` `b4s_cpu_stall_report`): the import each one is in and its guest call site,
   or the recompiled function it runs (read without faulting).
4. **The GPU side** (`driver.cpp` `bbgpu_stall_report`, last because it calls the driver):
   - the GPU command thread (`Liverpool::B4sStallReport`): decoding or between submissions, submissions queued per
     queue, commands from other threads, decoded/submitted counts, frame ends pending, the last packet (header,
     opcode, address, nested-buffer depth), EOP labels decoded and written, the display buffer labels;
   - VideoOut: flips done and pending, requests waiting for the present thread, frames queued for the swap thread,
     flips not yet presented, the frame cap;
   - each Vulkan timeline (draw, present, flip): the tick recorded, the tick handed to vkQueueSubmit, the tick the GPU
     finished (read now), with "SUBMITTED WORK NOT FINISHED" / "recorded work not handed to the queue yet" /
     "all finished"; the presenter's free frames; whether the queue lock is held; swapchain size and present mode.

What a thread waits on is set at the waits that can last: the GPU command thread's idle wait, WAIT_REG_MEM (graphics
and compute; address and reference), the display-buffer label wait; `Semaphore::Wait` (tick, tick finished);
`SendCommand<true>` (a thread, e.g. a fault's readback, waiting for the GPU command thread to run its command between
packets); the presenter's free-frame and present-fence waits; on the present thread `WaitSubmitted` (the frame's work
not handed to the queue yet), `vkAcquireNextImageKHR`, the queue lock and `vkQueuePresentKHR`, and its idle wait; the
in-game menu and background holds. Waits inside the draw pipe, the host copies and the caches show in the stacks
(those files carry other agents' uncommitted work).

`B4S_STALL_SNAPSHOT_AT=<s>` takes one snapshot <s> seconds after the start without a stall (a check on a phone).

### Files (uncommitted; each was identical to dev46's before)

- `runtime/b4s/gpu_stall.h`, `gpu_stall.c`: `B4sStallWatch.snaps`, the 10 s / 30 s snapshots in
  `b4s_stall_watch_check`, `b4s_stall_snapshot`, `b4s_stall_printf`, `b4s_stall_peek`, `b4s_wait_begin/end`,
  `B4sWaitScope`, the thread table, stack scan and GPU load, `B4S_STALL_SNAPSHOT_AT`.
- `runtime/b4s/label_wait.c`: the waits in progress, `b4s_label_stall_report`, the self-test call.
- `runtime/b4s/cpu_fex.cpp`: the guest thread list (joined in `CurrentThread`, left in `b4s_cpu_thread_exit`),
  `b4s_cpu_stall_report`.
- `runtime/gpu/shadps4/video_core/amdgpu/liverpool.cpp/.h`: packet/queue/decode tracking, wait scopes (also in
  `SendCommand<true>`), `Liverpool::B4sStallReport`.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp/.h`: GetRenderFrame's watched fence wait, wait
  scopes, `Presenter::B4sStallReport`.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_semaphore.cpp`: wait scope in `Semaphore::Wait` (CRLF kept).
- `runtime/gpu/shadps4/core/libraries/videoout/driver.cpp/.h`: `bbgpu_stall_report`,
  `VideoOutDriver::B4sStallReport`, the present thread's idle wait.
- `runtime/gpu/shim/window.cpp`: the menu and background holds.

## Build and test APK

- Sources: dev46's exact sources (`~/ag/dev46/src` on rn4qsla = `b4s_audio46_base.tar` + `b4s_dev46_overlay.tar`) plus
  the 12 files above (`b4s_stall47_overlay.tar`), built clean with `scratchpad/stall47/sh/stall47_build.sh` in
  `~/ag/stall47` under `/home/worklabs/ag/b4s-ps4.buildlock` (dev46_build.sh's flags). 280 warnings, as dev46; none
  in the changed files. The incremental and the clean build gave the same libmain.
- libmain `f8e8c3a9382b91ce302a601005facb18` (stall47e, 20,688,856 bytes); unstripped for llvm-symbolizer:
  `build/stall47/libmain-stall47e.unstripped.so` (also `~/ag/stall47/out/` on rn4qsla).
- APK: `build/stall47/b4s-0.1.3-dev46-stall47e.apk` (sha256 `b8688bd8…`): `build/apk/b4s-0.1.3-dev46-android-arm64.apk`
  (version code 72) with only `lib/arm64-v8a/libmain.so` replaced, zipaligned, signed with the same debug key
  (installs over dev46 without uninstalling; `apksigner verify` passes).

## Verification

- PC check (WSL, x86-64, `scratchpad/stall47/test/snap_test.c` with this gpu_stall.c): a thread blocked in
  `pthread_cond_wait` inside a wait scope shows `S`, 0 %, `futex_wait_queue`, `sys 202(futex address)`, its wait
  ("test: a condition nobody signals (0x1234, 0x5678) for 1501 ms") and its stack (`snap_test+0x265b` = the recursion
  and the thread function); a spinning thread shows `R 100% running`. The watch used as label_wait.c uses it takes
  snapshots at 3.0, 10.0 and 30.0 s and then says "went on after 33.3 s".
- Symbolization: an address inside `b4s_stall_snapshot` in the unstripped .so resolves to `gpu_stall.c:478` with the
  NDK's llvm-symbolizer; module offsets are counted from the module's first segment, which is what llvm-symbolizer
  expects (libmain's code segment has vaddr 0xa4e9d0 at file offset 0xa4a9d0, so start - offset would be off by
  0x4000).
- Phone (Poco X6): **not run** (the phone was away). The session to run, about 10 minutes
  (`scratchpad/stall47/sh/session.sh`: takes `build/phone.lockdir` only when free, checks every `mCurrentFocus` line
  before each step and every 10 s, restores `build/apk/b4s-0.1.3-dev46-android-arm64.apk` and env.txt
  "# default settings", releases the lock):

  ```
  bash session.sh stall47-check 240 B4S_STALL_SNAPSHOT_AT=60 BB_FENCE_DELAY_TEST=35000,3000
  ```

  1. `B4S_STALL_SNAPSHOT_AT=60`: one snapshot in normal play: the format, `/proc/self/task/*/syscall` and `wchan`
     readable under the app's SELinux domain, module offsets llvm-symbolizer resolves.
  2. `BB_FENCE_DELAY_TEST=35000,3000` (`liverpool.cpp` LabelDelayTest: the GPU command thread holds every 3000th EOP
     label 35 s inside `SignalEop`): a real label stall of type (b): "GPU macet" at 3 s, snapshots at 3, 10 and 30 s
     with the GPU command thread asleep in `SignalEop`'s sleep (stack), its last packet an EVENT_WRITE_EOP, the
     timelines all finished, then "went on after 35 s". The game goes on afterwards.
  3. Time left: the story route (an intro movie, then its briefing) as often as fits, with `B4S_HUD=1`.

## Tester recipe

For the phones that froze (Infinix X6881 / Mali-G57 faux123, POCO F4 / TurnipZ, Infinix X6876 / Mali-G615 JimVulkan,
Galaxy S10+ / Mali-G76), in Indonesian for the testers:

> 1. Pasang APK uji ini di atas versi yang sekarang (jangan uninstall). Driver GPU, preset dan env.txt biarkan sama
>    seperti waktu game macet (overlay/HUD juga biarkan seperti biasa).
> 2. Mainkan seperti biasa sampai titik yang dulu macet: selesaikan battle sampai briefing berikutnya dimuat, atau
>    mulai stage cerita sesudah movie intro.
> 3. Kalau game macet (gambar diam, fps 0): JANGAN langsung ditutup. Biarkan game tetap di layar minimal 40 detik,
>    tanpa membuka menu dan tanpa pindah aplikasi (log mencatat keadaan pada detik ke-3, 10 dan 30).
> 4. Sesudah itu tutup game, buka launcher, lalu "Kirim log" seperti biasa.
> 5. Kalau tidak macet, log tetap berguna: kirim satu log yang melewati beberapa briefing.

Reading a report: `grep "\[stall\|GPU macet" game.log`.

## Next steps by verdict

- (a) GetRenderFrame's own "GPU macet" (the present fence), "SUBMITTED WORK NOT FINISHED" on the draw or present
  timeline unchanged at 10 s and 30 s, GPU load busy: the GPU (or the driver's present thread) never finishes the
  briefing's first frames. Then A/B on the frozen phones: without the HUD / GSR in the present pass, without
  `PANVK_ANDROID_PRESENT_THREAD`, MAILBOX vs FIFO; and the breadcrumbs (`B4S_CRUMB_EVERY`, Adreno TurnipZ) to name
  the draw. A finite acquire/present timeout with a swapchain recreation only helps if the GPU itself is fine.
- (a) with the present thread inside `vkAcquireNextImageKHR` or `vkQueuePresentKHR` and the timelines finished: the
  driver's WSI (PanVK's present thread, FIFO) holds the image; try without the present thread / with MAILBOX, and a
  bounded acquire that recreates the swapchain.
- (b) timelines all finished, the GPU command thread in a host wait, another port thread holding what it needs: break
  that cycle (lock order, or a wait that keeps serving commands). A host thread in "a command for the GPU command
  thread" while the GPU command thread waits for that thread (host copies, the recording thread) is the
  fault-readback cycle (`BufferCache::ReadMemory`'s flush through `Liverpool::SendCommand<true>`; read faults need
  BB_READBACKS=precise, write faults do not).
- (c) the GPU command thread idle with nothing queued and the label one frame behind: the game's render thread never
  submitted the frame; its import and call site say where it waits.
