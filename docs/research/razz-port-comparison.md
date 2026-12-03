# Razz's Basara 4 PC port vs our base: what to port (2026-12-01)

Compared, read-only:
- **Ours:** krixsan/Basara-4-Sumeragi-Native-PC @ `9fa72fd` (v2.1.2), as modified in `runtime/pcport/`,
  `runtime/gpu/` and `tools/bbprobe/` (B4S changes).
- **Razz:** razzconnect/basara4-native-pc @ `2101b12` (v1.0.9, GPL-2.0-or-later), shallow clone (50 commits,
  back to 2026-10-28) at `F:\basara_work\razz-basara4`. Nothing in it was built or run. It was read as data only.

Effort: XS < 1 h, S ≤ 1 day, M 2-5 days, L > 1 week. Nothing below has been measured on a phone.

## 1. Summary

- **Both ports come from the same base.** Both descend from SpartanPort/gow3_pc (krixsan's `cpu_check.c`, `isa_*.c`
  credit gow3_pc). krixsan's tree **already contains Razz code**:
  - `launcher/basara4_patches.py` is headed "by Razz & krixsan". It is an older copy, without Razz's 2D-effect patch
    and render-tile rounding.
  - The LibAtrac9 hardening patch is identical, but the "(Razz)" tag was removed from its comments.
  - The frame-limiter patch (`unlimited_fps`) is byte-identical.

  So three of the six items in Razz's NOTICE are already in our build. MsgDialog and `sceKernelGetdents` are also
  already right in krixsan.
- **Audio is the big difference.** Razz has a real Ngs2 graph: routing, submixers that call the game's own FX
  callbacks, mastering per render buffer, streaming rings and loop blocks, and an accurate GetState. krixsan's
  `runtime_ngs2.inc` is a flat mixer that also reads most voice parameters at the wrong IDs and offsets. A voice plays
  at volume 1.0 or at a value taken from pointer bits, and port volume, panning, fades and streaming are ignored. Porting Razz's graph should fix
  sound quality and correctness. It won't lower CPU cost: it adds the game's FX callbacks under FEX, which has to be
  measured. **Keep our AudioOut** (`runtime_audio.c` plus the B4S AAudio fixes). Razz's AudioOut is tuned for PC
  and would bring back the short-queue underruns.
- **System functions:** krixsan already has more: about 710 export-table entries in `src/` against about 600 in Razz's.
  Of the game's 523 HLE imports, Razz implements none that krixsan lacks. In event flags, SaveData, PlayGo and the pad, krixsan (plus B4S) is
  ahead. What is left is small dialog semantics.
- **Worth taking from the shared renderer code:**
  - The FindImage overlap-loop fix ("random double picture" in cutscenes). Our `texture_cache.cpp` has the same bug,
    line for line.
  - The CopyImage extent clamp.
  - The 1D/2D aliasing fix only if its symptom shows up. krixsan lacks the alias-copy infrastructure it needs.
- **Cheapest visible win:** Razz's `e2d_node_pos_patch`. Menu highlight and cursor-glow effects are placed for a
  1920x1080 screen, so at our default 540p they land at half their position. It's a self-checking signature patch
  for `tools/bbprobe/make_patches.py`.
- **Found while comparing, not a port:** krixsan's `sceNgs2ParseWaveformFile` reads each waveform's whole payload
  (up to 64 MiB, cache of 64) into RAM and never uses it. That costs RAM and FUSE I/O on the phone.

## 2. Ranked list

| # | Item | Value for Android | Effort | Risk | Razz source (@`2101b12`) | Our target |
|---|---|---|---|---|---|---|
| 1 | **2D effect position patch** + render size rounded to 20-px motion-blur tiles | High: menu highlights and pause-cursor glow misplaced at 540p (our default); a blur band at the right edge at 480p (854 is not a multiple of 20) | XS-S | Low: the patch checks its own constants (3.0, 1280/720, `pop rbx`) and writes nothing on a mismatch | `launcher/basara4_patches.py`: `E2D_NODE_POS_PAT`, `UBGUI_SCALE_PAT`, `_rip_target`, `_f32_at`, `e2d_node_pos_patch`, `RENDER_TILE`, `render_size` (commits `22c4460`, `fc1ff3f`, `f0fff97`) | `tools/bbprobe/make_patches.py` (call it after `resolution_patches`; use the rounded size for `--scene-views` too) |
| 2 | **Ngs2 sound graph** | High: correct per-voice volume, panning and fades; BGM streaming and loops; dialogue without restarts; voices end, so no cutscene waits | M (~1,400 lines + adaptation + phone A/B) | Medium (§3.5) | `src/runtime_offline.c` lines 437-1829 (lines 1831-1884, the AvPlayer trace, not needed) | new `runtime/pcport/runtime_ngs2_graph.c`, chosen at start (`B4S_NGS2=graph\|legacy`), replacing the 12 Ngs2 rows in `runtime_services.c` |
| 3 | **FindImage overlap view** (keep the subresource location whatever order the overlapping images come in) | Medium: random double picture / image drawn into level 0 (Razz: cutscenes, boss stage m018) | S | Low-medium: logic only, has a unit test | `gpu/shadps4/video_core/texture_cache/overlap_resolution.h` (97 lines), its use in `texture_cache.cpp` `FindImage` (`3e2a466`); test `tests/test_overlap_loop.cpp` | `runtime/gpu/shadps4/video_core/texture_cache/texture_cache.cpp` lines ~791-808 (`view_mip = -1` reset each iteration) |
| 4 | **CopyImage extent clamp** (min of source/destination width, height, depth) | Medium-low: stops out-of-bounds image copies, which a desktop driver forgives and Turnip may not | XS | Low | `gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp` `Runtime::CopyImage` (`94ba6d1`) | same file, line 345 |
| 5 | **Audio debug log / WAV capture** (per-voice start, end, starvation, events; master and per-voice WAV) | Medium: the only way to tell an Ngs2 fault from an output fault on the phone | S (with #2) | Low if written to app-private storage, buffered, off by default | `src/runtime_audio.c` (`runtime_audio_log*`, level bins) and the logging helpers in `runtime_offline.c` 539-754 | with #2; log to `/data/data/<pkg>/files`, not `/sdcard` |
| 6 | **Dialog semantics:** progress bars stay RUNNING until `Close` and then FINISHED; `GetResult` returns NOT_FINISHED before that; the MsgDialog result carries `mode` | Low: the game imports `sceMsgDialogProgressBarInc/SetValue` and `sceSaveDataDialogProgressBarSetValue`, but krixsan's "finished at once" works | S | Low-medium: changes the game's dialog flow | `src/runtime_services.c` 197-290 | `runtime/pcport/runtime_services.c` 205-345 |
| 7 | **Text parser guard** (input end, NUL and 256-byte output bounds in the parser at `0xc328e0`; aborts to the epilogue) | Low, unless the stage-select or Japanese-text crash comes back. krixsan's font-canary patch (`0xc32cf2`) covers the same overflow | S | Medium: an x86 trampoline at fixed v1.02 addresses. Check that it coexists with the canary site | `src/probe.c` `install_text_parser_guard` (680-743) | as a `make_patches` write plus a code cave, or in `b4s/loader.c` |
| 8 | **1D/2D view strictness + one-row 1D/2D aliasing** (the Basara/ulti LUT drawn as a 256x1 2D target, sampled as 1D) | Only on a symptom: dark or wrong ulti effects, or a Turnip fault on a 1D view of a 2D image (krixsan allows it; Vulkan forbids it) | L: needs SpartanPort's alias-copy infrastructure (`SynchronizeAlias`, `CopyAliasImage`), which krixsan doesn't have | High | `texture_cache/aliasing.cpp/.h`, `image_view.cpp` `IsViewTypeCompatible`, `vk_runtime.cpp` `CopyAliasImage`, `texture_cache.cpp` (`94ba6d1`, `15b0288`) | renderer |
| 9 | Pipeline creation retry (10 × 20 ms on failure) | Low: krixsan already skips the draws of a failed pipeline instead of asserting | XS | Low | `vk_graphics_pipeline.cpp` (`a95093b`) | same file, line ~424 |

**Not worth porting:**
- Razz's AudioOut: no feeder thread, a 2-buffer low mark, tuned for 21 ms PipeWire/WASAPI quanta.
- Event flags: Razz broadcasts one condvar to every waiter, the problem B4S already fixed.
- SaveData: krixsan writes atomically and reports free blocks.
- Pad: krixsan has inner/outer dead zones. Razz's fixes are DirectInput or mouse-look.
- Memory pool sizes: Windows commit limits.
- `scePthreadCancel`, `sceVideodec*`, `sceAjmDecMp3*`, `sceKernelStopUnloadModule`: the game imports none of them.
- Launcher, Tracer UI, controller mapper, overlay, cheats (GoldHEN data, GPL-3.0), DLSS/FSR 4, Windows crash dumps,
  GoW III hooks.
- The stage-EX fallback (`9f95bda`): superseded by #7 in Razz's own tree.
- `scripts/prepare.py`, `link_libc.py`, `content_profile.py`: SpartanPort's G3PROBE5 versions of the scripts krixsan
  keeps private. We already have open replacements in `tools/bbprobe/`. They are useful only as a cross-check.

## 3. Audio (question 1)

### 3.1 What each Ngs2 does

| | krixsan (`runtime_ngs2.inc`, ours) | Razz (`runtime_offline.c` 437-1829) |
|---|---|---|
| Model | Every voice in every rack except `0x3000` is summed straight into render buffer 0. Buffers 1..n are copies of buffer 0 | Graph: racks of voices. Each render runs voices in dependency order (patch depth), sends each voice's output through its ports to the destination voices, and each mastering voice writes the render buffer it names (`0x30000005`) |
| Handles | Encoded integers (`0x100000\|rack<<8\|voice`), 64 racks × 64 voices | Real pointers with magic checks; up to 4,096 voices per rack (`maxVoices` from the rack option) |
| Voice params | `0x01` read as an array of floats (it is `{matrixId, numLevels, pLevels*}`); `0x03` read as port volume (it is port matrix); `0x05` read as volume (it is the patch with the destination handle). The real port volume `0x02` is never applied. A voice plays at 1.0, unless the low half of the matrix-levels pointer happens to read as a float in (0, 10]; then that value becomes its volume | `0x01` matrix levels (through the pointer), `0x02` port volume, `0x03` port matrix, `0x05` patch, `0x06` event, `0x10000000` setup, `0x10000001` blocks, `0x10000005` pitch, `0x10000008` / `0x20000004` user FX, `0x2001xxxx` submix matrix, `0x30000005` output buffer. Struct layouts match shadPS4's `ngs2.h` (checked online today). The IDs come from Razz's observations in the game |
| Submix / effects | Not run. Submixer and mastering voices make no sound. The game's FX callbacks are never called | Submixers sum their inputs, then call the game's user FX callback with the channel buffers. Per Razz, "Sengoku Basara 4 mixes its sound there". No reverb, EQ, filters, envelopes or compressor |
| Panning | Mono is copied to both sides at full level; matrices ignored | Port matrices and matrix levels are applied. Two heuristics: twin mono voices started within 50 ms on the same data are panned hard L/R (`spatial_pan_mode`), and sampler sends to rack `0x2001` (the reverb send) are muted |
| Events | 0 play, 1 stop, 2 pause, 3 resume, 4 key-off | 0 reset + start (a repeated Play on a stream that is still playing is ignored), 1 stop for samplers, 2 stop, 3 kill, 4 and 5 resume. Taken from shadPS4 PR #3891 (closed unmerged on 2026-04-19, "deprecated and unfinished") and Razz's event logs. If Razz's mapping is right, **krixsan turns a kill (3) into a resume**, which can leave a voice playing forever. Razz traced a black-screen hang (the game polling the state flags about 590 times a second) to exactly such a voice that stayed "playing" |
| Streaming (ATRAC9 rings) | Every `WaveformBlocks` with data resets the decoder and the PCM ring and plays only that span. Appended ring chunks restart the stream | Appends chunks while the stream plays (flags bit 0 = more follows, bit 1 = continuation). Superframes may span chunks. A waveform block stops after exactly its sample count. Resyncs after about 1/3 s without a decodable superframe. The voice ends when the final chunk has played (`stream_complete`) |
| Loops | Internal loop from the `smpl` chunk, only when the data pointer starts with RIFF | `ParseWaveform*` returns block 0 up to the loop end, then block 1 as the loop body with infinite repeats, as the game expects |
| Parse / CalcBlock | `frameOffset = frameMargin = skip = 0`; ATRAC9 type reported as 2; CalcBlock size is a byte length | `frameOffset` = data start, `frameMargin` = skip = the decoder delay from `fact`; types 0x12/0x13/0x40; CalcBlock size is an end offset; the double-counted seek position is fixed |
| GetState | Writes a u32 sample count at offset 24, where the game reads `decodedDataSize` (bytes); `numDecodedSamples` stays 0 | 48-byte sampler state: samples played @16, bytes consumed @24, block `userData` @32, read position @40. These are what the game's ring feeder reads |
| Decode timing | Decodes up to 2,048 frames ahead per voice under the lock (a burst at Play) | Decodes on demand, one ATRAC9 frame at a time; 2-point linear resampling (krixsan uses the same interpolation) |
| Output limiting | Soft knee at 0.7 in Ngs2, and AudioOut limits again | None in Ngs2; AudioOut limits |
| `ParseWaveformFile` | Reads the whole payload into a 64-entry cache that nothing uses | Reads a 4 KiB header |

### 3.2 AudioOut

Ours is krixsan's design plus the B4S changes:
- A 2 s ring.
- A feeder thread that keeps two device pulls (960 frames each on AAudio) plus a period queued.
- `sceAudioOutOutput` sleeps without the lock.
- A separate movie ring.
- 7.1 → stereo downmix with an envelope limiter.

Razz's AudioOut puts data into SDL straight from the game's audio thread. It paces with `sleep_until` and nudges the
deadline by ±period/32 depending on the queue's 32-buffer minimum, with a low mark of 2 game buffers (≈10.7 ms). Its
downmix has the same coefficients. With AAudio's 20 ms pulls that low mark is below one pull, which is exactly the
short-pull silence we fixed on 2026-11-30. **Keep ours.** Razz's graph only needs the AudioOut entry points it already
calls, so the two halves are independent.

### 3.3 Better or more complete?

Razz's graph handles voices, ATRAC9 streaming, submix/effects and timing (what GetState reports) better on every
point. krixsan's mixer works only because it ignores the graph. Its loudness balance, panning, fades, music loops and
stream continuity are wrong to a degree that varies by scene. Neither applies reverb, EQ or filters, and Razz also
mutes the reverb send. So Razz's mix is "dry", but the levels are right.

### 3.4 Effect on the phone

- **Quality and jitter:** likely a clear improvement on the Ngs2 side: no stream restarts (repeated or garbled
  music and dialogue), no decode-ahead bursts under the lock, correct fades, panning and distance levels, and voices
  that end. The output-side fixes (queue sizing, logging out of the lock) still apply and stay.
- **CPU:**
  - The HLE part costs about the same: the same LibAtrac9 decoder, on-demand decoding instead of bursts.
  - Extra cost: about 16 KiB of memset per playing voice per render (all 8 channels of `in`/`out`), about 1-2 % of a
    big core at 60+ voices. Clearing only `v->channels` reduces it.
  - New cost: the game's FX callbacks now run under FEX, once per submixer (and per sampler with FX) per 5.3 ms
    render. The size is unknown. FEX ran integer code at about 1.7-1.9× native in Phase 1. Measure
    `sceNgs2SystemRender` time with `B4S_HLE_STATS=1` and the underrun counts.
  - The audio threads (`sSound`, `AudioOut`) are not in `B4S_BIG_THREADS`. If the A55s can't keep up, add them.
  - Net: no CPU saving; expect a small increase.
- **RAM:** about 74 KiB per voice (two 8×1024-float buffers). Check the rack sizes in the log.

### 3.5 Risks when porting the graph

1. **Semantics:** the event and param IDs come from observation and an unmerged PR. The twin-voice panning and the
   muted `0x2001` send are heuristics and may misplace or drop sounds. Keep `legacy` selectable for A/B.
2. **Guest calls from HLE:**
   - `((Ngs2UserFx)v->fx)(&ctx)` must become `B4S_GUEST_CALL1(v->fx, &ctx)`. That is a nested guest call (`malloc`
     plus a `CPUState` copy per call) on the audio thread.
   - The callback may call `sceNgs2VoiceControl` back. Razz uses a recursive mutex for that; keep it.
   - The render holds the Ngs2 lock while guest code runs. A game thread in `VoiceControl` waits for that time. That's
     the same lock order as on PC, but watch for stalls.
3. **Native faults:** `as_voice()` reads a guest-supplied handle's magic, and matrix levels and block arrays are read
   through guest pointers, all unchecked. On our ARM64 HLE a bad pointer is a SIGSEGV in native code. Before each
   dereference, add a registry of the voice pointers created, or our `process_vm_readv` probe (`is_valid_read_ptr`).
4. **Pointers seen by the guest:** handles and the FX channel buffers are host heap pointers. They are fine on the
   39-bit Poco X6 (heap < 512 GiB). PLAN §5 asks for guest-visible objects below 1 TiB, so on 48-bit devices allocate
   them from the guest window or use index handles.
5. **Logging:** Razz flushes its audio log per line under locks, the same FUSE stall we removed. Keep it off by
   default, write it to app-private storage, and buffer it.
6. **Port as one unit:** parse, CalcBlock, sampler and GetState depend on each other through the game's feeder. Mixing
   them with krixsan's parse functions breaks streaming.
7. Remove `__builtin_return_address` (it gives our trampoline, not the guest; `b4s_cpu_current_hle()` has the guest
   call site), `spartanportgpu_resolve` and the AvPlayer trace.
8. Leaks on `SystemDestroy` (decoders, `at9_sf`). They are harmless; it is called once.

**Test plan for #2** (phone, legacy vs graph):
- Title BGM loops past its first pass.
- Story cutscene dialogue: no repeated words, and the cutscene doesn't stall on transitions.
- Battle: SFX panning and distance, BGM change at a stage event.
- `BB_AUDIO_STATS=1` underruns.
- `B4S_HLE_STATS=1` ms in `sceNgs2SystemRender`.
- Battle fps unchanged.

## 4. System functions (question 2)

- The game imports 657 names; 523 resolve to PC-port HLE in krixsan. Razz implements **none** of those that krixsan
  lacks.
- In the runtime's own export tables (`src/`; GPU-side exports not compared), krixsan has 6 game imports that Razz
  has not: `sceInvitationDialogInitialize`, `sceWebBrowserDialogInitialize/Open/Close` and the two
  `sceVideoOut*Color*_` functions.
- Razz's "about 130 functions" are mostly the same contracts in a different file.
- The 29 NIDs our import map lists as missing are unnamed in both name tables, so Razz doesn't resolve them either.

| Area | Verdict |
|---|---|
| Event flags | Ours is better: per-waiter condvars, FIFO wake, `B4S_EF_SPIN_US`. Razz broadcasts to every waiter |
| AppContent / `/addcont` | Equivalent: both scan `param.sfo` `CONTENT_ID` for the label and mount `/addcontN`. krixsan also caches the DLC list and has a fallback folder. `TemporaryDataMount2` and space queries are the same |
| PlayGo | krixsan is more complete: chunk count from `playgo-chunk.dat`, locus, progress, ETA. Razz adds only language mask, to-do list and prefetch, which krixsan has |
| NP / NetCtl / Http / VoiceQoS offline | Same model ("signed out, no network"). krixsan covers more names (`runtime_net.c`) |
| MsgDialog / SaveDataDialog / ErrorDialog | Both answer at once with OK/YES. Small differences are item #6. Razz's SaveDataDialog list mode (an ImGui chooser) needs an in-app UI; the game appears to use one save (`BASARA4S`), so it isn't needed |
| SaveData | krixsan is better: atomic writes, free blocks, `GetParam`, `Sync` |
| `sceKernelGetdents` | Same layout and behaviour |
| Rtc / UserService / SystemService | Nothing the game needs is missing on our side |

**Found on our side while comparing (not a Razz port):** `ngs2_parse_file` in `runtime/pcport/runtime_ngs2.inc`
(lines 456-538) reads `data_size` bytes, up to 64 MiB per waveform, into `cached_data` and never uses them. It keeps up
to 64 entries. Dropping that read saves RAM and multi-MB FUSE reads on the thread that loads sounds. It's an XS fix.
The graph port (#2) replaces this function anyway.

## 5. Fixes in shared code (question 3)

- **Renderer:**
  - The two trees share 375 shadPS4 files; 142 differ. The files these fixes touch (`texture_cache.cpp`,
    `vk_runtime.cpp`, `image_view.cpp`) are byte-identical in our tree and krixsan's.
  - Razz's B4S-specific renderer fixes are items #3, #4 and #8.
  - The rest are Razz/SpartanPort infrastructure krixsan doesn't have: render trace, async compiler / warm-up inbox,
    blend and depth-stencil rewrites from GoW III, readback queue, MSAA tables, DLSS. They are large, need the other
    infrastructure, and have no known B4S symptom on our side.
  - The `<540p` uMovie white-screen fix (`RTX_MIP_LOOP_PAT`) is already in krixsan's `basara4_patches.py`.
  - The `94ba6d1` "Alt-Tab DeviceLost" fix is Windows exclusive-fullscreen only.
  - `movie_bars.h` is for libSceVideodec cutscenes on non-16:9 targets. B4S uses AvPlayer, so it would only matter if
    we ever render at a phone aspect ratio.
- **Loader:**
  - Razz's text parser guard (#7) and krixsan's font-canary patch target the same parser (the guest stack-protector
    crash at stage select).
  - Razz's other loader hooks are cheats and GoW III.
  - Razz's own `9f95bda` stage-EX fallback has since been removed.
- **shadPS4 parts:** pipeline retry (#9). The AvPlayer changes are traces only, and we have our own MediaCodec
  AvPlayer.
- **Pad:** nothing to take. The unmapped-joystick warning is DirectInput-specific; mouse-look and co-op arbitration
  are PC-only. krixsan's dead zones and touchpad-side clicks already cover what the Android touch layer needs.
- **LibAtrac9 hardening:** already in our build (krixsan's copy, which `runtime/CMakeLists.txt` compiles from
  `PCPORT_REPO`).

## 6. Performance (question 4)

- **Frame limiter:** Razz's signature patch is identical to the `unlimited_fps` we already import. It stays off on
  phones. Our `B4S_FPS30`, `B4S_FRAME_CAP` and `B4S_DELTA_LIMIT` have no counterpart in Razz.
  - Razz's note that "the game scales its update by the real frame time" agrees with our sMain findings.
- **Resolution:**
  - Razz rounds every preset to whole 20-px motion-blur tiles; 480p becomes 860x480. 540p and 360p are already whole
    tiles. Apply the same rounding to `--scene-views` and any custom phone size.
  - The e2d patch (#1) fixes the GUI effect placement at every non-1080p size.
  - GUI unclamp, HUD projection and the RTX mip fix are already in both.
- **Threading:**
  - Razz's Ngs2 lock is per system and recursive, and is held across the guest FX callbacks (§3.5).
  - Razz's AudioOut has no feeder thread, so one thread fewer, but it's fragile on AAudio.
  - Nothing to take for the CPU or GPU critical path.
- **Memory:** the unused waveform cache (§4) is the only footprint item found.

## 7. Licensing and credit (question 5)

- **Licences:**
  - Razz's code is GPL-2.0-or-later.
  - krixsan's `LICENSE` is GPL-2.0-or-later (`LICENSE.txt` says MIT, but the code derives from GPL work, so treat
    it as GPL-2.0-or-later).
  - shadPS4 files are GPL-2.0-or-later.
  - LibAtrac9 is MIT.
  - All of it may ship inside our GPLv3 combination.
- **Every ported item:**
  - Keep the original header. For `runtime_offline.c` extracts: "Basara 4 PC - by Razz. Copyright (C) 2026 Razz.
    GPL-2.0-or-later". For `overlap_resolution.h` and `aliasing.cpp`: their SPDX lines as they are.
  - Add a dated `B4S:` modification note (GPLv2 §2a / GPLv3 §5a).
  - For code merged into existing files (`texture_cache.cpp`, `vk_runtime.cpp`, `make_patches.py`), add a comment
    naming the source: "from razzconnect/basara4-native-pc (Razz), commit <hash>, GPL-2.0-or-later".
- **Create `NOTICE.md`** (B4S-Android has none). List:
  - krixsan (base);
  - SpartanPort/gow3_pc (Felipe Prado), bloodborne_pc for Windows (Supermedo), bloodborne_pc (deadinside28);
  - shadPS4 team, and cuesta4 for the video-core fixes Razz's tree credits;
  - **Razz**: the parts of `basara4_patches.py` we already import, the LibAtrac9 hardening (credit lost in krixsan's
    copy), and everything taken from this list;
  - LibAtrac9 (MIT), FEX (MIT), SDL3 (zlib), B2HWii (GPLv3) and the rest of `third_party/`.
- **Don't take** the GoldHEN cheat data (GPL-3.0, with its own attribution requirements) or the Discord/branding
  material.

## 8. Recommendation: what to port first

1. **#1 e2d + tile rounding** into `make_patches.py`. It takes about an hour. Regenerate the 540p patch files and
   check the pause-menu cursor glow and the restart/confirmation highlights on the phone.
2. **#4 CopyImage clamp** and **#3 FindImage overlap fix**. Both are small and contained. Check the boss stage m018
   cutscene for the double picture.
3. **#2 Ngs2 graph**, behind `B4S_NGS2=graph|legacy`, with the hardening from §3.5 (handle registry and pointer
   probe, guest-call FX, log to private storage) and #5 as its diagnostic switch. Then run the §3.5 test plan. Until
   it lands, drop the unused waveform read in `ngs2_parse_file`.
4. Add `NOTICE.md` with the credits above in the same change as the first port.
5. Keep #6-#9 in reserve and port them only on a matching symptom.

## 9. Status (2026-12-01, offline; nothing run on the phone yet)

Ported: #1 (`make_patches.py`: `e2d_node_pos_patch` at image offset 0x1d9604 in every resolution file, sizes
rounded to 20 px tiles, `--no-e2d` to leave it out; `build/out/patches-*.bin` regenerated, the old ones in
`build/out/prev-20261130/`), #3 (`overlap_resolution.h` without the render-trace fields; plus a reset of the
view when FindImage ends up creating a new image), #4, #2 behind `B4S_NGS2=graph|legacy` (default legacy) as
`runtime/pcport/runtime_ngs2_graph.c` with the §3.5 hardening (registry-checked handles, probed guest pointers,
FX callbacks through `B4S_GUEST_CALL1`, buffered log in app-private storage via `B4S_NGS2_LOG=1`, channel-only
clears), the unused waveform read in `ngs2_parse_file` dropped, and `NOTICE.md`. #5's WAV capture is left out.
Phone tests: `docs/phone-test-plan.md` §6.

## 10. Stability pass (2026-12-03)

Razz's `main` has no commits after `2101b12` (checked with `git fetch` on 2026-12-03). The owner's decision: keep
the krixsan-derived base and take Razz's fixes into it. Razz's fix commits, checked against our tree:

| Razz commit | Fix | In our tree? | Action |
|---|---|---|---|
| `a95093b`, `cb954c2` | Pipeline creation tried again after a driver failure (out of host memory, a rejected cache) | No: a failed pipeline skipped its draws | **Ported (#9):** up to 10 more tries 20 ms apart, the last 5 without the pipeline cache, graphics and compute, not for pipelines preloaded from the disk cache (those already rebuild the cache). On by default; `B4S_PIPELINE_RETRY=0..10` |
| (dialog code at `2101b12`) | Progress-bar dialogs stay RUNNING until Close, GetResult NOT_FINISHED before that, MsgDialog result carries its mode | No | **Ported (#6)** behind `B4S_DIALOG_PROGRESS=1` (off: every dialog still finishes at once). The dialog mode is logged either way |
| `4ad90c4`, `3cd8880` | Texture cache: colour view of a depth image, mip expansion in the cutscene bloom/DoF chain | Yes: krixsan's `texture_cache.cpp` already has the depth-mismatch recreate and the fresh colour image | none |
| `3e2a466` | FindImage overlap order | Yes (#3, 2026-12-01) | none |
| `94ba6d1` | CopyImage clamp | Yes (#4); the rest of that commit is Windows fullscreen, 4K and FSR | none |
| `15b0288` | GPU-written texels kept across 1D/2D pool reuse | No: needs SpartanPort's alias-copy infrastructure (#8) | Not ported; only on a symptom (dark or wrong ulti effects, a Turnip fault on a 1D view) |
| `a76b1b9` | "fix-crashes": Windows stack-failure minidump hook; DLC folder found by `CONTENT_ID` | Crash part is Windows-only; krixsan already matches DLC folders by `CONTENT_ID` | none |
| `f03de36`, `9f95bda` | Stage-EX stub crash, stage selector fallback | Superseded in Razz by the text parser guard (#7); krixsan's font-canary patch covers the same parser | Not ported; only on a symptom |
| `9c8a50c`, `95cfdae`, `16b7437` | Windows commit limits, pool sizes, 8 GB RAM / iGPU fallbacks | Windows memory model | none |

Built into libmain `a0577a59` (shared tree, 0 warnings). Nothing run on a phone yet. Phone checks: the log line
`[PIPELINE RETRY] … built on retry N` appears only when a driver failed a pipeline (watch the Qualcomm driver on
the 8 Elite); with `B4S_DIALOG_PROGRESS=1`, the save and load dialogs must still close and the game must not wait at
a progress bar.
