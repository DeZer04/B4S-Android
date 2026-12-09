# Red and black flicker on a Snapdragon 8 Gen 5 (Adreno 829, Qualcomm's driver), 2026-12-09

Status: analysis only, no code change. The most likely cause is already fixed in 1.0 (the dev46 fix in
[flicker-stale-frame-2026-12-08.md](flicker-stale-frame-2026-12-08.md)). Not yet confirmed on the phone.

## Short answer

- **The video comes from the vivo I2508** (Snapdragon 8 Gen 5, Adreno 829) on **0.1.3-dev43** with **Qualcomm's own
  driver 512.842.19**. It is part of the session in `game-prev.log` of the tester's zip from 06:22 (section 1).
- **Most likely cause: dev43's VRAM eviction.** It unbound evicted 16 KiB blocks from the buffer cache's sparse
  arenas. KGSL, the Adreno kernel driver under both Qualcomm's driver and Turnip, removes every bound range that an
  unbind touches *whole*. Live blocks bound in the same range as the evicted one then read the zero page, and nothing
  bound them again until the game was restarted. The same mechanism gave the Poco X6 an old picture in every third
  frame. Since 1.0, `EvictVramBlock` no longer unbinds (`B4S_EVICT_UNBIND=1` restores the old way).
- **Verified:**
  - the build, driver, settings and timing of the video;
  - that dev43's libmain has no part of the fix, while 1.0's and 1.0.4's have it;
  - that Qualcomm's driver gets sparse arenas and evicts blocks during battles (Adreno 830, dev38);
  - the kernel rule, in KGSL's `vbo.c`.
- **Inferred, not verified:**
  - that an eviction hit live data in this session (the dev43 log has no memory statistics);
  - that Qualcomm's driver passes a partial unbind straight to KGSL (its source is closed; KGSL offers no other way to
    do sparse binding);
  - why the colour is red.
- **Not excluded:** a bug in Qualcomm's driver on the same draws. No tester has run any 1.0.x build on Qualcomm's
  driver yet, although 1.0.x makes it the Otomatis choice on Adreno 8xx.

## 1. The session (verified from the log)

| | |
|---|---|
| Phone | vivo I2508, SM8845, Adreno 829, Android 16 |
| Driver | Qualcomm 512.842.19 (driver date 12/08/25), Vulkan 1.4.295; Otomatis → the phone's own driver |
| Build | 0.1.3-dev43, versionCode 69. `librecomp.so` is 111,735,232 bytes, the same as `build/apk/b4s-0.1.3-dev43-android-arm64.apk` (versionCode 69) |
| Preset | Kualitas, **shadows on**: `patches-540p-shadow512+cheats.bin`. `device.txt` says "shadows off", but that is the setting at 06:22, after this session. |
| Other | 30 fps cap; cheats layered but off during the video (1 Hit Kill went on later, at n=293); launcher defaults `B4S_PM4_STREAM_REUSE=1`, 2048 slots, `BB_REC_DEDUP=1`; 4 draw-prep workers |
| Memory | sparse arenas (no "no sparse buffers" line); the Stream and HostUncached rings are in "device-local host-visible coherent cached" memory |

**Clock.** The perf lines (`... fps, mean frame ...`) come once a second in this log:
- the flip counter grows by 300 every 10 lines;
- the `pkgfs: ... in 10 s` lines come every 10 lines.

Below, n is the perf line number, which is seconds of play. The session is about 6.4 minutes of play (10,200 flips),
not 31.8. `summ.py` counts a perf line as 5 s, which overstates session lengths five times on logs like this one.

**The video in the log:**

| Video | Log |
|---|---|
| Recording started (notification shade, record, countdown) | focus false at n=252, focus true at n=259 (L1208-L1232) |
| In-game menu open from 22.1 s to 24.9 s (frames 664-748) | `Menu: open` at n=281 (L1294), `Menu: closed` at n=284 (L1301) |
| Last frames show the notification shade ("Recording screen 00:28") | focus false at n=287 (L1314) |

So the video is n≈259-287. The battle started after the m500 briefing and the m004 load (n≈103-150), so the video
is about 110-140 s into it. The fr-bg_00.mp4 movie that plays into a render target texture closed at n=100, before
the battle, so it is not involved. The log has no error or warning between n=150 and n=381 apart from the usual
"progress read" and pacing lines.

## 2. What the video shows (measured)

Method: 867 frames taken with `ffmpeg -vf fps=30`. A pixel counts as red when R > 150, G < 60 and B < 60, and as
dark when all three are below 20, over the middle 80 % of the width.

- **The colour is pure red.** The median red pixel is (253, 0, 0): red saturated, green and blue zero.
- **Whole surfaces turn one flat colour:** the far background, wall slabs and the ground. The geometry stays put:
  the edges are the walls' and the ground's own. Characters, props, effects and the game's HUD are never affected.
- **Three kinds of frame alternate.** From 21.2-21.5 s:
  - A: background red (about 21 % of the screen), ground normal (dark pixels 3.5 %);
  - B: part of the red background dark instead (red about 9 %, dark 15.6 %);
  - C: background red and the near ground **black** (red 26 %, dark 31.6 %).

  Around 13.1 s some frames have no red, but a black ground and sky instead. That is the "glitch hitam".
- **The cadence is irregular.** There are 127 jumps of more than 5 % of the screen between consecutive frames.
  Between the start of one dip and the next there are 3 or 6 recording frames in 24 of 64 cases; the median gap is
  5 frames.
- **The red never goes away.** It is there from the recording's first frame and right after the in-game menu (frame
  749).

## 3. Cause

### The mechanism (verified on the Poco X6 and in the kernel source)

From [flicker-stale-frame-2026-12-08.md](flicker-stale-frame-2026-12-08.md):

1. The buffer cache keeps VRAM copies of guest memory in sparse arenas.
2. `EnsureResident` binds a run of 16 KiB blocks as one range.
3. Up to dev45, `EvictVramBlock` queued an unbind (a bind with no memory) for each block it evicted:
   - idle for `BB_VRAM_IDLE_SECONDS` (60 s);
   - or unmapped by the game.
4. KGSL's `kgsl_memdesc_remove_range` (`vbo.c`, `scratchpad\fl46\mesa\vbo.c`) unmaps every range node that the
   unbind overlaps *whole*. This applies both when no child memory is named (Turnip's way) and when one is (then the
   nodes of that child go). Then it maps the zero page over them.
5. The rest of the run reads zeros while `resident_ranges` says it is bound, so nothing binds it again.

On the Poco X6 (Turnip) the wiped range held the game's per-frame data, which the game keeps in three slots. One
display buffer of three then kept an old picture.

### Why it fits this video

- **The symptom family matches.** The GPU reads zeros in place of data it still uses, and only a restart clears
  it. When the data sits in the game's per-frame slots, frames differ from slot to slot. In this video some surfaces
  stay wrong in every frame (the red background), and others flicker (the black ground). Which data shares a range
  with an evicted block depends on the memory layout: the Poco lost a frame slot's draws, this phone lost the data of
  some stage surfaces.
- **The trigger exists on Qualcomm's driver:**
  - the vivo log has no "no sparse buffers" line, so the arenas are sparse;
  - on the Adreno 830 with Qualcomm's driver 512.800 (dev38, Kualitas, `b4s-log-0.1.3-dev38-20261207-181748.zip`),
    the Memory line shows 6 MiB evicted about 40 s after the m016 stage loaded, in battle;
  - the same phone on Turnip (dev45) evicted 6 MiB every 1-2 minutes in battle.
- **The timing fits.** The video is about 110 s after the stage load; evictions come 40-110 s after a load in those
  logs.
- **The build has the old code.** dev43's libmain (sha256 `f1e35129...`) contains neither `B4S_EVICT_UNBIND` nor
  "evicted blocks still mapping". 1.0's libmain (`9da8ecfd...`) and the 1.0.4 libmain contain both. dev43 is older
  than the dev45 that the Poco tests reproduced the bug on.

### Why red (inferred)

A pixel shader that reads zeros where it expects constants or vertex data can divide by zero. Suppose the red channel
becomes +Inf (or anything above 1) while green and blue become NaN or ≤ 0. An 8-bit target then stores (1, 0, 0),
because NaN converts to 0. All zeros, or all NaN, store black. This is not traced to one of the game's shaders.

### Checked and ruled out

- **Mali BC transcoding:** not on this phone. The log says "BC stored as is".
- **The 1x1 fallback lines** ("no usable Vulkan format/size (format Undefined, ...)"):
  - they are 8 bits per pixel at depth-buffer sizes: 960x540, 512x512 (shadow), 1024x512, 480x270;
  - Turnip 830, Turnip 730 and Mali G720 logs have the same lines, and no red was reported there.
- **The movie texture:** fr-bg_00.mp4 closed before the battle (section 1).
- **Seimbang's quarter-size water reflection:** not in play. This is Kualitas, and its patch file has not changed
  since 6f33b2a.
- **The 2026-12-08 pipeline-bind fix** ("drew with the other pipeline"): that bug only happened without
  `BB_REC_DEDUP`. dev43 had it on (its log line is at L339), and with it on, direct and indirect draws already shared
  one bind cache keyed by epoch.

### Not excluded

These are things particular to Qualcomm's driver that 1.0.4 leaves as dev43 had them:
- `VK_EXT_vertex_input_dynamic_state` with `BB_REC_DEDUP` (other emulators turn the extension off on Qualcomm's
  driver; recalled, not checked here);
- `B4S_PM4_STREAM_REUSE`;
- the cached, coherent upload rings.

If the red stays on 1.0.4 with Qualcomm's driver, these come next (section 5).

## 4. Fix

- **No code change in this round.** The fix has been in the tree since 1.0: `buffer_cache.cpp` `EvictVramBlock` and
  `ProcessIdleBlocks`, the blocks marked "B4S, 2026-12-08".
- **No libmain built in this round.** The 1.0.4 libmain is `rn4qsla:~/ag/depth/out/libmain-depth.so`, sha256
  `9b926e1e69f2a80ba18ab787889d75620dbbbf9defdcf2d5b814e7ae021c4718`. It contains `B4S_EVICT_UNBIND`.

Switches that already exist for an A/B (`/sdcard/B4S/env.txt` wins over the launcher's defaults):

| Line | Effect | dev43 | 1.0.4 |
|---|---|---|---|
| `B4S_NO_SPARSE=1` | dense arenas, as on Mali: no sparse binds at all | yes | yes |
| `B4S_EVICT_UNBIND=1` | the old unbind on eviction (reproduces the bug) | no | yes |
| `BB_VRAM_IDLE_SECONDS=0` | no idle eviction; blocks the game unmaps are still evicted, so not a full workaround | yes | yes |
| `BB_REC_DEDUP=0`, `B4S_PM4_STREAM_REUSE=0` | the launcher's lean per-draw defaults off | yes | yes |

## 5. Risk

- **Nothing changes for any GPU.** There is no code change.
- **Open:** 1.0.x has not run on Qualcomm's driver in any tester log, yet Otomatis picks it on Adreno 8xx. Suppose the
  tester's step 2 below shows red on 1.0.4 and `B4S_NO_SPARSE=1` clears it. Then the candidate change is to use
  dense arenas by default on `VK_DRIVER_ID_QUALCOMM_PROPRIETARY` (the path every Mali takes), with an env switch back.
  It is not made blind: dense arenas bind their 64 MiB pages up front, and that path is untested on Qualcomm's driver.

## 6. What to ask the tester

1. Install 1.0.4 over dev43 (saves and settings stay).
2. Set it up as in the video:
   - Driver GPU: Otomatis;
   - Kualitas with shadows on;
   - Pengaturan › Lanjutan › "Statistik performa di log" on.
3. Play the same castle battle (Shima Sakon, Oichi) for at least 3 minutes. Record the screen if red or black
   appears, then Kirim Log.
4. **Only if it still appears on 1.0.4:**
   1. Add the line `B4S_NO_SPARSE=1` to `/sdcard/B4S/env.txt` and play the same battle. Kirim Log. Then remove the
      line.
   2. Play the same battle with Turnip Gen8 V37 (Driver GPU › unduh). Kirim Log.
5. **Optional, only if step 3 was clean and they are willing:** `B4S_EVICT_UNBIND=1` on 1.0.4. Red or black after a
   few minutes of battle would confirm the cause.

If they stay on dev43: `B4S_NO_SPARSE=1` avoids the unbind there too, because dev43 reads it.

Ready to paste (Indonesian):

> Makasih videonya. Bidang merah/hitam yang berkedip itu kemungkinan besar bug dev43 yang sudah diperbaiki sejak 1.0
> (data GPU sebagian terhapus setelah beberapa menit main, jadi permukaan stage tampil merah/hitam sampai game
> ditutup). Tolong pasang 1.0.4 (save aman), Driver GPU tetap Otomatis, Kualitas + bayangan seperti di video, dan
> nyalakan Pengaturan › Lanjutan › "Statistik performa di log". Main stage kastil yang sama minimal 3 menit, lalu
> Kirim Log (rekam layar kalau merahnya muncul lagi). Kalau di 1.0.4 masih muncul: tambahkan baris B4S_NO_SPARSE=1 di
> /sdcard/B4S/env.txt, main stage yang sama, Kirim Log, lalu hapus barisnya lagi.

## 7. Files and method

- Tester zip: `30d3c0cb-b4s-log-0.1.3-dev43-20261209-062238.zip` (also in `F:\log sumeragi\tester\Adreno 829 -
  vivo I2508\`). Video: `211e0914-Screenrecording_20261209_004852.mp4`, 480x1048 with a 90° display matrix, about
  30 fps, 29 s.
- Comparison logs:
  - Adreno 830 on Qualcomm's driver, dev38: `b4s-log-0.1.3-dev38-20261207-181748.zip`;
  - Adreno 830 on Turnip, dev45: `...-20261208-152639.zip`;
  - Adreno 730 on 1.0.2: `b4s-log-1.0.2-20261208-231931.zip`.
- Binaries: libmain from `build/apk/b4s-0.1.3-dev43-android-arm64.apk` and `b4s-1.0-android-arm64.apk`, searched
  with `grep -a`.
- The frame scan, the montages and the extracted logs are in the agent scratchpad (`redv/`, `redz/`, `redscan.py`),
  not in git.
