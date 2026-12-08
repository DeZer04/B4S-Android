# Compile hitches and missing geometry (2026-12-08)

Work by the hitch agent on 2026-12-08, not yet measured on a phone: the Poco X6 dropped off adb before the first
run. Build: libmain md5 `da22fd858795eb3410f60c66ecfa6cc6`, from the uncommitted tree on rn4qsla
(`~/ag/hitch44`). Test APK: dev44 (versionCode 70) with only `lib/arm64-v8a/libmain.so` replaced.

## Changes

`vk_pipeline_cache.cpp` / `.h`:
- **A pipeline the driver did not create is remembered.** Before, `FinishPipeline` erased its key, and the next
  frame queued the same creation again (10 retries, 20 ms apart). Now it stays in `graphics_pipelines` without a
  Handle and is never created again. One log line per failure:
  `GPU: pipeline <hash> (...) was not created by the driver (<VkResult>, ...); its draws are skipped from now on`.
- **Fixed: a failed pipeline wiped the shader cache.** It was still stored with `RegisterPipelineData`. At the
  next start WarmUp counted it as damaged and cleared the whole cache ("1 damaged entries, rebuilding it").
  Seen on the Mali-G615 with PanVK, `b4s-log-0.1.3-dev37-test-20261207-125858.zip`: fs 093b44cd / vs 2ed6c486.
- **Fixed: `TryPreparedPipeline`** could return a pipeline without a Handle to prepared draws, which then bound
  VK_NULL_HANDLE. It now returns null.
- **Takeover**, on by default (`B4S_ASYNC_TAKEOVER=0` turns it off): a draw that cannot be skipped runs its own
  queued pipeline job instead of waiting behind the whole queue.
- **`B4S_ASYNC_TRANSLATE=1`**, off by default: a new VS/PS program of a skippable draw is translated on a compile
  worker. The draw is dropped until the result is ready.
  - Guest reads on the worker go through `runtime_fault_recover`.
  - The specialization is built twice. A mismatch, a fault or an error falls back to the GPU thread.
- **`B4S_ASYNC_SPRITES=1`**, off by default: instanced draws with 12 indices or fewer become skippable. Today they
  count as full-screen passes, which may make many battle effects compile synchronously.
- **`B4S_PIPELINE_FAIL_TEST=N`** (test only, `vk_graphics_pipeline.cpp`): every Nth pipeline made while playing
  fails.
- **New 5-second lines,** printed only when not zero:
  - `GPU: draws dropped: ...`;
  - `GPU: compiles on the GPU thread: ...`;
  - the background line also gets the jobs pending and the age of the oldest.
- **First 60 GPU-thread pipelines** outside loading get a detail line with the reason (with BB_FRAME_STATS).
- **Stall lines** carry the frame's translation, pipeline and wait time.
- **At start:** `GPU: VK_EXT_graphics_pipeline_library offered/not offered (...); not used`.

Other files:
- `vk_rasterizer.cpp`: with `BB_REC_DEDUP=0` (not the default), a direct draw after an indirect draw, a blit or a
  resample could skip its bind and draw with the wrong pipeline. All draws now use the epoch-keyed bind.
- `vk_pipeline_serialization.cpp/.h`: `RegisterShaderMeta` is split into `BuildShaderMeta` + `SaveShaderMeta`,
  with the same bytes.
- `vk_pipeline_common.h`: `CreateResult()`, `DebugName()`.
- `videoout/driver.cpp`: the Stall line additions above.

## Missing geometry (Adreno 830 report)

- The Adreno 830 folder only has logs up to dev38; the reports came from dev39 and dev40.
- None of its logs from 0.1.0 to dev38 shows a failed pipeline, a VK_ERROR in play, or a cache wipe.
- It does skip draws in short bursts while pipelines compile ("45 pipelines ... 354 draws went without"). Each
  burst ends within one or two 5-second windows.
- The only pipeline failure in any tester log is the G615 one above.
- Next step: a log with this libmain and the performance statistics on, taken right after the problem shows.
  Read `GPU: draws dropped`, `jobs pending (oldest ...)` and `was not created by the driver`.
- If parts are still missing, bisect through env.txt one line at a time:
  1. `B4S_PM4_STREAM_REUSE=0`;
  2. `BB_REC_DEDUP=0`;
  3. `BB_ASYNC_PIPELINES=0`;
  4. `B4S_FRAG_SUBGROUP=off`.

## A/B plan for the Poco

Helpers are in the session scratchpad `sh` folder: `hitch44_build.sh`, `pack.sh`, `hitch_report.py`.

```sh
SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261208-sh-<label> 150 B4S_PRESET=kualitas \
  BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-test-<label> \
  MESA_SHADER_CACHE_DIR=/data/user/0/io.github.dezer04.b4s/cache/mesa-test-<label>
```

1. Arms, in the order A B A B, each with fresh cache folders:
   - A: `B4S_ASYNC_TRANSLATE=0 B4S_ASYNC_TAKEOVER=0`;
   - B: `B4S_ASYNC_TRANSLATE=1`.
2. One short run with `B4S_PIPELINE_FAIL_TEST=40`. Then a second start on the same folder, which must not say
   "damaged entries".
3. Read each run with `hitch_report.py` and `bench_clean.py`.
4. At the end, put back the dev44/dev45 APK, env.txt and pad.txt, and delete the test cache folders.

Shipping, as the agent advised: the failure fixes and the counters, with takeover on and `B4S_ASYNC_TRANSLATE`
and `B4S_ASYNC_SPRITES` off until they are measured.
