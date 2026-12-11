// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): present pacing and latency.
//
// B4S_PACE_VSYNC=1 (default off): the frame cap paced on whole display refresh periods. A 30 fps cap paced at
// 33.33 ms on a 121.38 Hz panel shows most frames for 4 refreshes (32.95 ms) and about every 22nd for 5 (judder,
// an 8 Elite tester's "slow" battle); paced at the nearest whole number of refresh periods instead (4 x 8.24 =
// 32.95 ms, 30.35 fps; 2 periods at 60 Hz) every frame spans the same number of refreshes. The game's variable
// time step absorbs the 1 % rate difference.
//   - The refresh period: VK_GOOGLE_display_timing (the presenter reads it twice a second) and the Choreographer's
//     refresh-rate callback (a panel switching rate mid-session, 121.58 -> 60.70 Hz in a tester's log).
//   - The phase: the Choreographer's vsync time (sampled four times a second on a thread of its own): flips are
//     released B4S_PACE_VSYNC_PHASE_US (default 500) after a vsync, so every frame meets the same latch.
//   - No display-time hold: the swapchain's desired present time is the present itself (NoDisplayHold).
//   - The proof: the "Pacing:" line every 5 s, flips, presents and (with display timing feedback) frames shown,
//     each by how many refresh periods it lasted.
//   - B4S, 2026-12-09 (custom FPS lock, docs/research/fps-lock-2026-12-09.md): any cap from 15 to 60. One that is a
//     whole number of refresh periods (40 at 120 Hz, 45 at 90 Hz) is paced on them; one that is not (50 at 120 Hz)
//     at 1/fps off the vsync grid, uneven but never faster than the cap. The "Pacing:" line says which.
//
// B4S_LOW_LATENCY (default on since 2026-12-07, =0 turns it off; the launcher's "Mode latensi rendah"): at most
// one frame between the game's flip and the display. The GPU command thread holds the next flip until the
// previous one is presented (the game cannot run a frame ahead behind the cap), BB_FRAMES_AHEAD defaults to 1,
// the swapchain gets its minimum image count and MAILBOX (else FIFO_RELAXED) when the surface offers it, and no
// desired present time delays a frame. The 30 fps cap and B4S_PACE_VSYNC keep working.
//
// B4S, 2026-12-10 (agent INPUTLAT, docs/research/input-latency-2026-12-10.md): the mode in parts, each on unless
// B4S_LOW_LATENCY_OFF lists it (comma-separated): `hold` (the GPU path holds the next flip until the previous one
// was presented), `ahead` (BB_FRAMES_AHEAD 1), `swapchain` (minimum images, MAILBOX or FIFO_RELAXED), `timing` (no
// desired present time hold). The launcher turns `swapchain` off for Malis older than the G720 MC6 (the hangs were
// with MAILBOX and the minimum image count on PanVK) instead of the whole mode.
//
// The "Latency:" line (every 5 s with BB_FRAME_STATS=1, B4S_LOW_LATENCY=1 or B4S_PACE_VSYNC=1): flips queued
// at each flip, flip -> cap release -> present returned -> shown (display timing), in ms and in frames.
// The "Input latency:" line (b4s/input_latency.c, same 5 s; B4S_INPUT_STATS=0 silences it): the game's pad read ->
// its frame's submit -> GPU path -> hold -> cap -> present -> shown, and B4S_INPUT_JIT.

#pragma once

#include <cstdint>

namespace B4sPacing {

/// B4S_PACE_VSYNC=1.
bool Enabled();
/// B4S_LOW_LATENCY: on unless it is 0 (any of its parts on).
bool LowLatency();
/// B4S, 2026-12-10: its flip hold (unless B4S_LOW_LATENCY_OFF names it).
bool LowLatencyHold();
/// B4S, 2026-12-10: the "Input latency:" line (B4S_INPUT_STATS=0 silences it).
bool InputStats();
/// B4S, 2026-12-10: B4S_INPUT_JIT's GPU watch. The swap thread names the game frame it presents (driver.cpp, 0 after
/// it); the presenter hands over that frame's GPU work (its ready semaphore and tick, vk_presenter.cpp), and a thread of
/// its own waits for it and notes when it finished (b4s_lat_note_gpu_done). Nothing runs without B4S_INPUT_JIT; B4S,
/// 2026-12-11: and only while the cap binds (b4s_lat_jit_watch_gpu).
/// B4S, 2026-12-11 (b, docs/research/input-latency-2026-12-11b.md): the frame is handed over at PrepareFrame (driver.cpp
/// SubmitFlipInternal, `seq` the game frame), before the hold and the cap: handed over at its present (1.1.1-dev17), the
/// watch noted "done" after the cap released it, and the JIT's lead held the cap's wait. The device comes from the
/// presenter (SetWatchDevice, at each game frame's PrepareFrame).
void SetWatchDevice(void* device);
void WatchGpu(uint32_t seq, uint64_t semaphore, uint64_t tick);
/// The "Latency:" line: BB_FRAME_STATS=1, B4S_LOW_LATENCY=1 or B4S_PACE_VSYNC=1.
bool LatencyStats();
/// vk_swapchain.cpp: the desired present time is the present itself (no hold) with B4S_LOW_LATENCY or
/// B4S_PACE_VSYNC (the cap already releases each frame at its time; a hold only queues frames).
bool NoDisplayHold();
/// vk_swapchain.cpp: images over the surface's minimum (1; 0 with B4S_LOW_LATENCY).
uint32_t ExtraSwapchainImages();
/// vk_swapchain.cpp FindPresentMode: B4S_PRESENT_MODE when set, else with B4S_LOW_LATENCY "mailbox" (or
/// "fifo_relaxed") when the surface offers it, else null (the usual choice).
const char* PresentModeRequest(bool mailbox_offered, bool fifo_relaxed_offered);
/// vk_presenter.cpp: BB_FRAMES_AHEAD's default (2; 1 with B4S_LOW_LATENCY).
uint32_t DefaultFramesAhead();

/// Starts the vsync source (the Choreographer thread) once, when B4S_PACE_VSYNC is on.
void Start();
/// CLOCK_MONOTONIC (steady_clock, the Choreographer's and display timing's clock) in ns.
int64_t NowNs();
/// The cap's period for `fps` in ns (0: no cap): whole refresh periods when enabled, the refresh is known and 1/fps
/// is within 1.5 % of a whole number of them (B4S, 2026-12-09: before, the nearest whole number whatever the
/// remainder, so 50 fps at 120 Hz ran at 60); else 1/fps (the old pacing, uneven but never above the cap).
uint64_t PeriodNs(uint32_t fps);
/// B4S, 2026-12-09: PeriodNs(fps) is whole refresh periods (enabled, refresh known, the cap divides it). Only then
/// does the VideoOut present thread put the slots on the vsync grid (Snap): a 1/fps slot snapped to the nearest
/// vsync each time would lose its remainder and run at the shorter whole period, above the cap.
bool Even(uint32_t fps);
/// `slot_ns` moved to the nearest vsync + phase, when enabled and a recent vsync is known; else unchanged.
int64_t Snap(int64_t slot_ns);
/// A refresh period read somewhere (VK_GOOGLE_display_timing, the Choreographer); a mode change is logged.
void NoteRefresh(uint64_t period_ns, const char* source);
/// The VideoOut present thread released a flip under the cap `fps` (0: none). Prints the "Pacing:" and
/// "Latency:" lines every 5 s.
void OnFlip(uint32_t fps);
/// The presenter's vkQueuePresentKHR returned for a game frame.
void OnPresent();

// The "Latency:" line's inputs (each from one thread).
/// GPU command thread: a flip queued; `earlier` flips were still waiting for the cap or their present.
void NoteFlipQueued(uint32_t earlier);
/// GPU command thread: B4S_LOW_LATENCY held the flip for `ns` until the previous one was presented.
void NoteFlipHeld(int64_t ns);
/// Present thread: vkAcquireNextImageKHR took `ns`.
void NoteAcquire(int64_t ns);
/// Present thread: a game frame's flip (queued at flip_ns, released by the cap at release_ns) was presented
/// (vkQueuePresentKHR returned at returned_ns).
void NotePresented(int64_t flip_ns, int64_t release_ns, int64_t returned_ns);

} // namespace B4sPacing

extern "C" {
/// For the swapchain's display-timing pacing (vk_swapchain.cpp PacedPresentTime): the period to step its
/// desired present times by, the same as the cap's (B4sPacing::PeriodNs).
uint64_t bbgpu_pace_period_ns(unsigned fps);
/// For vk_swapchain.cpp NoteDisplayTiming: a frame's actualPresentTime (VK_GOOGLE_display_timing) and when its
/// vkQueuePresentKHR returned (0: unknown): the "Pacing:" line's "shown" buckets, the "Latency:" line's
/// present -> shown.
void bbgpu_pace_note_shown(uint64_t actual_present_ns, uint64_t present_returned_ns);
/// The last known display refresh period in ns (0: unknown).
uint64_t bbgpu_display_refresh_ns(void);
}
