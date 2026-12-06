# Battle stutter: the one-minute slow phase in Osaka (2026-12-06, agent STUTTER)

In the Osaka battle the frame rate sometimes falls from 27-28 fps to 10-14 fps for up to a minute and then recovers. This happened in `20261206-d18-default2`, `-d18-mesh`, `-d18-default`, `-d15-default3`, `-d15-default` and `-d15-warm`. It did not happen in `-d15-pool-inline` or `-d15-pool-inline2`.

**Short answer:**

- The renderer is not the cause. During these phases the game's process does less work per second. Its frame threads spend most of their frame waiting for a CPU, and the big cores sit at their top clock.
- In every such phase the kernel takes 100-400 MB of the process's resident memory, although the game and the renderer free nothing. That is the kernel reclaiming memory, and the work it causes runs on the big cores.
- The logs prove the first point and the timing. They have no system-wide data, so the exact consumer (kswapd, zram, lmkd kills, apps that restart, ...) is inferred.
- This round adds three things:
  - the measurements that settle it, in-app and in the bench;
  - two mitigations behind flags: `B4S_CRIT_NICE`, so the frame's threads win the CPU, and `B4S_MEM_HEADROOM_MB`, which makes the kernel reclaim at a loading screen instead;
  - the phone arms to decide between them.

## Evidence

All numbers come from `build/phone-logs/20261206-*/game.log` and `stat-samples.txt`, run with `BB_FRAME_STATS=1` and `B4S_GPU_STATS=1`. The tables are from `d18-default2` unless noted.

### The 809 ms frame gap and the slow 150-200-draw lines belong to other screens

- **`Frame gap: 809 ms … images 14 registered, 25.0 MB upload`** is at line 568, the title → main menu change: `op_01.mp4` closed, the menu loaded. The battle starts at line 8123.
- **The `Frame stats` lines with 117 or about 200 draws/frame at 17-19 fps and about 50 µs/draw** (lines 1179-6725) are the main menu and character select.
  - There the GPU is the limit: the presenter waited 57 ms per frame for the GPU, and the guest waited 27 ms per frame for the previous frame.
  - That is not this phase.
- **`d15-default3`'s `Frame gap: 701 ms … 118 major page faults, guest file reads 62, 5.3 MB`** (line 7905) is the battle-loading transition just before the first battle frame (line 7955): 175 images and 72 MB of uploads. It is the one-time battle-start hitch, not the dip at line 9842.

### What does not change between the fast and the slow phase

Per 5 s `Frame stats` window, fast phase (lines 12017-12280) against slow phase (10017-10685):

| | fast (27-28 fps) | slow (11.9-14.3 fps) |
|---|---|---|
| draws/frame | 1564-1580 | 1564 |
| GPU thread CPU per draw | 15.8-16.2 µs | 15.1-16.7 µs |
| GPU thread on CPU per frame (Stall lines) | 25-29 ms | 24-26 ms |
| image uploads / buffer uploads per frame | 0.8 MB / 1.5-3.4 MB | 0.8 MB / 1.6-2.3 MB |
| images registered, image create time | 0, 0 ms | 0, 0 ms |
| shader/pipeline compiles | 0 | 0 |
| GPU label waits (game waiting on the GPU) | 0 % of the time | 2-6 % |
| process page faults per frame over 40 ms (Stall lines) | 0-46 | 32-73 |
| Vulkan memory, cached images | 1298 MiB, 308 MiB in 476 | the same |

No upload, image, compile or file-read spike appears in the phase. Its frames carry the same work as the fast ones.

### What changes

| | fast | slow |
|---|---|---|
| GPU thread idle (waiting for work) | 6-13 % | 30-36 % |
| presenter waits for the previous frame's GPU work | 28-34 ms/frame | 5-7 ms/frame (the GPU finished early) |
| recorder thread: recording / waiting for work | 20 / 15 ms per frame | 30-46 / 34-49 ms per frame (same 1564 draws) |
| vkQueueSubmit per frame (max) | 0.12-0.16 ms (0.3-1.9) | 0.7-1.25 ms (4.7-10.8) |
| frames over 40 ms (Stall lines) per 5 s | 4-11 | 59-64 |
| GPU thread involuntary switches per slow frame | 15-27 | 48-55 (with about 2.7 voluntary waits) |
| big-core clock at its 2054 MHz cap, per-second perf lines | 11 of 34 (else 1497-1900) | 13 of 15 |
| game time step | 2.0-2.3 frames (speed 100 %) | 4.0, the limit (speed 66-95 %) |

So no stage of the pipeline is the limit: the GPU is early, the GPU thread is idle a third of the time, and the recorder waits for work. Yet each frame takes 80 ms.

Look at the slow frames more closely:

- The GPU thread is on the CPU for about 24 ms of each 80 ms frame and idle for about 27 ms. The remaining ~29 ms it is runnable but not running, preempted about 50 times.
- The recorder needs twice the wall time for the same commands.
- vkQueueSubmit, a kernel call, takes ten times longer.

### The process's threads (`stat-samples.txt`, 0.5 s samples)

The 40 samples covered the start of the slow phase. Intervals 0-8 were at about 24 fps, and intervals 10-38 at 12-14 fps.

- **Process CPU:** 180 → 109 ticks per interval (−40 %).
  - GpuComm 35 → 21, VkRecorder 25 → 16, SDLThread (the game's main thread) 21.5 → 12, JobThreads 6.3 → 3.9 each.
  - AudioOutThread, which runs at nice −10 on a fixed real-time schedule, stayed at 12.8 → 12.4.
- **Per frame:** the GPU thread used the same CPU, while the recorder used +48 % and the job threads +44 %. That is the cost of running on slower or shared cores.
- **Share on the big cores (cpu4-7):** 95 % → about 85 % on average, with intervals at 46-76 %. The threads ran on the little cores more often.
- **Page faults:** major ≈ 0. Minor faults 174 → 358 per interval (SDLThread 0 → 86, GpuComm 23 → 90, the copy threads 1 → 22): pages unmapped by reclaim and faulted back in.

The process did less, waited runnable more, and was pushed to the little cores. Meanwhile the big cores stayed at full clock. Something outside the process had the big cores.

### Memory: the process's RSS falls in every slow phase

This is the RSS from the `Memory:` lines, with the battle fps at each line. Vulkan memory was constant at 1298 MiB in all of them.

| run | RSS during the phase (MB) | fps |
|---|---|---|
| d18-default2 | 1778 → 1680 → 1671 → 1644 (first 45 s of battle) | 21-25 |
| | → 1563 → 1412 → 1364 | 16.9 → 10.3 → 10.3 |
| | 1360 flat for 30 s | 27-29 |
| | 1361 → 1280 → 1245 | 19.4 → 16.8 → 23.9 |
| | 1241-1245 flat | 26-28 |
| d15-default3 | 1786 flat | 25-30 |
| | 1786 → 1635 → 1568 → 1475 → 1438 → 1425 | 8.7 → 11.8 → 20 → 15 → 13.6 → 19.9 |
| | 1420 flat | 25-28 |
| | → 1341 → 1278 → 1220 | 15.7, low 8.2 |
| d18-mesh | 1884 flat | 26-27 |
| | → 1837 → 1605 → 1529 → 1489 → 1474 | 21.5 → 14.0 → 14.8 → 23.4 |
| | 1474 flat | 27 |
| d18-default | 1490 → 1462 | 15.2 |
| | 1440 → 1413 | 13.4 |
| d15-default | 1635 → 1563 → 1461 | 23.4, low 14.0 |
| d15-warm | 1347 → 1285 → 1264 | 10.9, 19.5 |

Runs without the dip:

- **d15-pool-inline:** RSS flat at 1772 MB through the whole battle, so nothing was reclaimed.
- **d15-pool-inline2:** reclaimed in the menus (1675 → 1536), then flat at 1448 in battle.
- **d15-pool-r:** reclaimed at the battle start (1679 → 1479). Its first battle samples were the slow ones (16-18 fps), and the rest was flat.

The "pool" runs were therefore not immune: the reclaim happened at another time.

## Cause

**Verified from the logs:**

1. The slow phase is not the renderer.
   - Per-frame work is unchanged: draws, uploads, image creation, compiles, GPU time and GPU thread CPU per draw.
   - The pipeline is starved: the GPU finished early, the GPU thread was idle 30 % of the time, and the recorder waited for work.
2. The process's threads lose the CPU.
   - Twice the involuntary switches, about 29 ms per frame runnable but not running on the GPU thread, more time on the little cores, and 40 % less process CPU.
   - The big cluster stayed at its top clock.
3. Every slow phase coincides with the kernel taking 100-400 MB of the process's RSS while the process allocates and frees nothing.
   - fps follows the slope of the RSS: low while it falls, 27-28 while it is flat.
   - Runs whose battle RSS stayed flat had no slow phase.

**Inferred** (no system-wide data in these logs):

1. The work that takes the big cores is the kernel's memory reclaim and what follows from it. Candidates:
   - kswapd and zram compression (anonymous pages to zram);
   - kcompactd;
   - lmkd killing cached apps, and those apps or their services starting again.
   With swap involved, reclaim is CPU work, and the scheduler puts a busy kernel thread on the big cores.
2. What sets the reclaim off is system memory demand, not an allocation burst by the game, since our Vulkan memory and image cache are flat in battle.
   - The process's footprint is about 1.3 GB of GPU memory plus 1.4-1.8 GB of RSS.
   - The page cache of the game's reads through FUSE (`/sdcard`) adds to it.
   - The other apps on the phone decide when the line is crossed. That is why the phase starts at a different time in each run, or not at all.
3. A possible aggravation, not measured:
   - With `BB_FRAME_STATS=1` every frame over 40 ms writes 4-6 `Stall:` lines.
   - stdout is unbuffered into `/sdcard/B4S/logs/game.log`, through FUSE, from the flip path.
   - So the slow phase logs 5-10× more than the fast one. Arm 5 rules this out.

## What was changed

### 1. Measurements in the game: `B4S_MEM_STATS`

**File:** `runtime/b4s/mem_pressure.c` (new), called once a second from the perf monitor thread (`perf_android.c`).

**Switch:** on by default when `BB_FRAME_STATS=1`. `B4S_MEM_STATS=1` or `0` overrides it. The bench therefore gets it without a flag.

**Output:** every 5 s, from the perf thread and off the frame's threads, three lines:

- **`Memory pressure (5.0 s):`**
  - from `/proc/meminfo`: system free, available, file cache, swap used and its rate;
  - from `/proc/self/status`: the process's RSS and its rate, with anon, file and shmem, and the swapped memory and its rate;
  - page faults per second, major and minor;
  - guest file reads in MB/s, reads/s and ms/s (`runtime_file_totals`).
- **`CPU contention (5.0 s):`**
  - from `/proc/self/task/*/schedstat`: the average number of the process's threads that were runnable and waiting for a CPU, the three that waited longest (in % of the window), and the running total;
  - context switches;
  - if the app may read `/proc/stat`: busy big and little cores against the process's own CPU (`other work than this process N cores`).
- **`Reclaim (5.0 s):`** if readable:
  - `/proc/vmstat` per second: pages scanned and stolen by kswapd and by allocating threads, swap out and in, refaults, allocation and compaction stalls, all major faults;
  - `/proc/pressure/{memory,cpu,io}` some and full %.

Each unreadable source prints `n/a` and is not asked again, so an SELinux denial is logged once.

**What to look for:**

- in the slow phase, `threads waiting runnable` above about 1, while the fast phase is well below;
- the process RSS rate negative;
- when readable, kswapd scanning, swap out and memory pressure up, plus `other work` of 1 core or more.

### 2. The whole phone, from the bench: `SYSSTAT=1`

- **What it records:**
  - `tools/phone/sysstat_phone.sh` (new) is pushed to `/data/local/tmp/b4s` and run over adb from the moment the battle is detected until the end of the measurement.
  - Every 2 s it records `/proc/stat`, meminfo, vmstat, PSI, every process's `/proc/<pid>/stat`, and game.log's size for alignment.
  - The bench also keeps the event log's lmkd kills and process starts (`events.txt`).
- **The report:** `tools/phone/sysstat_summary.py` (new) aligns each 2 s interval with the battle fps. For each interval it gives the busy big and little cores, the game's share, the other processes by CPU (kernel threads by name: kswapd0, kcompactd0, kworker*), the reclaim rates, PSI, free and available memory, and kills or starts. It then averages the slow intervals (< 18 fps) against the fast ones (≥ 25 fps).
- **Where it goes:** `build/phone-logs/<label>/sysstat.txt`, `events.txt` and `sysstat-summary.txt`. The bench prints the slow/fast block at the end.
- **The bench's own summary line** now also counts the samples under 18 fps.
- **Changed in:** `build/phone-tools-tmp/battle_bench.sh` (the bench in use, not in git) and `tools/phone/app_bench.sh` (the same hook).

### 3. Mitigation A: `B4S_CRIT_NICE=<nice>` (default 0, off)

**File:** `runtime/b4s/thread_placement.c`.

- **What it does:** puts the threads named in `B4S_CRIT_THREADS` at that nice. The default list is `shadPS4:GpuComm,bb:VkRecorder,main,rendering*,JobThread,bb:Copy*,bb:DrawPrep*`.
- **Why it should help:**
  - The app's threads run at nice −4. A nice-0 thread on the same core, such as kswapd or an app restarting in the foreground cpuset, gets about 25 % of that core.
  - At nice −10 it gets about 10 %, and the scheduler tends to move it to an idle little core.
  - The existing `B4S_BIG_NICE` covers only the four placed threads, and their big-core placement fails with EPERM after start in these runs (`not kept on the big cores … Operation not permitted`). The new flag covers the job, copy and draw-prep threads too.
- **Cost:** a slower competitor. If it is kswapd, reclaim takes longer: a milder but possibly longer phase.

### 4. Mitigation B: `B4S_MEM_HEADROOM_MB=<MB>` (default 0, off)

**File:** `runtime/b4s/mem_pressure.c`.

**Trigger:**

- It watches the guest file-read rate once a second.
- A loading burst is at least `B4S_MEM_HEADROOM_READ_MBS` (4) MB/s.
- Once the burst reaches `B4S_MEM_HEADROOM_BURST_MB` (24 MB) it fires. With `B4S_MEM_HEADROOM_AT=after` it fires once the reads have stopped for 2 s instead.
- It fires only if free memory is below the headroom.

**What it does:**

- A helper thread (`b4s:headroom`, nice 19, little cores) writes one byte to every page of N MB of fresh anonymous memory, then frees it.
- The kernel has to reclaim while the loading screen is up, and lmkd may close cached apps then.
- The game continues with about N MB free, so reclaim should not have to start in the first minutes of battle.

**Limits:**

- It stops early at `B4S_MEM_HEADROOM_FLOOR_MB` (300 MB available) or after `B4S_MEM_HEADROOM_MS` (4000 ms).
- It runs at most once per `B4S_MEM_HEADROOM_GAP_S` (45 s).
- `B4S_MEM_HEADROOM_TEST_S=<s>` runs it once at that second after start, as a check.

**Output:** one `Memory headroom (…)` line per run with:

- the MB touched and the time it took;
- why it stopped;
- free, available and swap before and after;
- the process RSS (anon and file) and its swap before and after.

**Cost:**

- a few seconds of extra loading work on the little cores;
- possibly cached apps closed;
- a battle that needs more memory than the headroom still reaches reclaim, only later.

It does not help if the demand comes from page cache that the battle keeps reading in; the `Memory pressure` file-read rate in the slow phase answers that.

### Startup line

`[memory] memory: N MB in the phone, N MB available, swap N MB; stats …; headroom …; locked-memory limit N kB` (the phone's RAM and swap, which these logs never showed).

## Build

- **Delta:** `mem_pressure.c` (new), plus `perf_android.c`, `thread_placement.c` and `runtime/CMakeLists.txt`.
- **Build:** applied to the shared tree on rn4qsla with `C:/Users/user/b4sps4_merge_build_stutter.sh` (exclusive lock, base-md5 check, restore on failure). 0 warnings.
- **Output:** `~/ag/stutter/out/libmain.so`. Copy at `build/stutter/libmain.so`.
  - sha256 `f1deda3b4cda9a5e8e5d54b6795fc6b8b917ca099b15049a428caf13485febe7`
  - md5 `f4553c072f49fa30f0894dca692f221f`
- **What else is in it:** the shared tree's other changes at 11:53, including FAST's nDraw files as they were then (11:55).
- **Not touched:** the nDraw, draw-prep, rasterizer, pipeline-cache, presenter, scheduler and swapchain files.

## Phone arms

All arms use `SERIAL=<ip:port> COOL=38 SYSSTAT=1 bash build/phone-tools-tmp/battle_bench.sh <label> 180 KEY=VALUE...` with an APK made from this libmain.

The phase is random: it was in 4 of 4 default d18/d15 runs and missing from 2 of 3 pool runs. Each arm therefore needs two runs, and ideally the same background apps on the phone. Compare the bench's `N under 18 fps`, the lowest fps and the `slow` block of `sysstat-summary.txt`.

1. **`stut-base`, `stut-base2`** (no KEY=VALUE): the cause.
   - Expect slow intervals with `other` above 1 core and kswapd0, kcompactd0 or restarting apps at the top of `other work by process`.
   - Expect kswapd scan and swap-out rates up, PSI memory up, and the process RSS rate negative in `Memory pressure`.
   - Expect `threads waiting runnable` above 1 in `CPU contention`.
   - If the slow intervals show no outside work, the cause is elsewhere. Read the `CPU contention` waiters and the file-read rate, then report back.
2. **`stut-nice`, `stut-nice2`:** `B4S_CRIT_NICE=-10`.
   - Expect the same RSS falls but fewer samples under 18 fps and a higher low (about 18-22 instead of 10-14).
   - Expect `threads waiting runnable` lower in the slow intervals.
3. **`stut-head`, `stut-head2`:** `B4S_MEM_HEADROOM_MB=768`.
   - Check the `Memory headroom` line: it should fire at the battle load with about 768 MB touched. If it says `not needed` or never appears, the read thresholds missed the load. Try `B4S_MEM_HEADROOM_AT=after` or `B4S_MEM_HEADROOM_BURST_MB=8`.
   - Expect no RSS fall and no slow phase for at least the first 2 minutes of battle.
4. **`stut-both`:** `B4S_CRIT_NICE=-10 B4S_MEM_HEADROOM_MB=768`, if 2 and 3 each help.
5. **`stut-quiet`:** `BB_FRAME_STATS=0 B4S_MEM_STATS=1`, to rule out the unbuffered `Stall:` logging through FUSE as an aggravation.
   - The fps still comes from the GPU stats lines, and the memory lines stay.

A cheap extra after arm 1: run once with the phone's recent apps cleared. If the phase then does not appear, the system memory state confirms the trigger.

## Expected result

- **If the inference holds:**
  - `B4S_CRIT_NICE=-10` should turn the 10-14 fps minute into roughly 18-24 fps: reclaim still runs, but mostly not on the frame's cores.
  - `B4S_MEM_HEADROOM_MB` should move the reclaim to the loading screen and remove the phase for as long as the headroom lasts.
- **If both help, defaults to consider:**
  - nice −10 for the frame's threads, which is low risk;
  - a headroom of 512-768 MB at battle loads.
- **The structural fix** is a smaller footprint, which would make reclaim rarer:
  - Vulkan memory is 1.3 GB, of which 128 MiB of guest blocks in VRAM is 94 MiB unused, plus the 128 MB stream and shadow rings and the buffer arenas;
  - RSS is 1.4-1.8 GB.

## Phone results (2026-12-06, dev19, Osaka battle; logs `build/phone-logs/20261206-{s19,q19}-*`, not in git)

| Run | Conditions | fps | lowest | samples < 18 fps |
|---|---|---|---|---|
| s19-base | other apps open | 27.1 | 12.9 | 5 of 196 |
| s19-mesh | lmkd killed 10 apps, 7 restarted | 24.5 | 7.3 | 20 of 192 |
| s19-nice (`B4S_CRIT_NICE=-10`) | apps closed during the run | 27.2 | 9.5 | 4 of 195 |
| s19-head (`B4S_MEM_HEADROOM_MB=768`) | apps closed | 26.4 | 14.4 | 4 of 192 |
| s19-bc0 (`BB_BREADCRUMBS=0`) | myBCA at ~1 core the whole run | 18.3 | 11.8 | 72 of 191 (void) |
| **q19-base** | **apps closed, DND** | **26.6** | **18.6** | **0 of 134** |
| q19-nice | Facebook restarting | 26.8 | 14.2 | 3 of 137 |
| q19-head | | 27.0 | 13.7 | 3 of 136 |
| q19-bc0 | throttled to 1901 MHz; Google app, Moovit | 25.7 | 9.8 | 9 of 135 |

- **Cause confirmed:** the slow intervals coincide with reclaim (scan 15-39 k pages per interval, swap-out up to
  9,900, refaults up to 17,800), lmkd kills and app restarts, and other apps on the big cores (myBCA ~1 core,
  Telegram 1.7, Google Maps 1.0, Photos 0.7, Facebook 0.9). With the other apps force-stopped, q19-base had no
  slow interval, the game's swap stayed at 41 MB and its RSS was flat.
- **Mitigations:** neither `B4S_CRIT_NICE=-10` nor `B4S_MEM_HEADROOM_MB=768` gave a measurable gain in these
  conditions; both stay off. The headroom touch once pushed the game's own memory out (RSS 1498 → 1333 MB).
- **`BB_BREADCRUMBS=0`:** no measurable GPU gain (both runs disturbed or throttled); breadcrumbs stay on.
- **What helps the player:** fewer apps in the background (a launcher warning when available memory is low), and a
  smaller footprint (about 1.5-1.8 GB RSS, 1.15 GB of it shared guest memory, plus about 1.3 GB of Vulkan memory).
