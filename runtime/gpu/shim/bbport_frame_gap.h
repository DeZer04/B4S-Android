// B4S BB_FRAME_STATS: what happened while the game presented no frame for over 500 ms (scene transitions,
// loading, the battle start). VideoOutDriver::Flip calls OnFlip; a watchdog thread (started on the first flip,
// only with BB_FRAME_STATS=1) takes a baseline once no flip came for 300 ms, and when the gap ends prints one
// "Frame gap:" line: its length and monotonic end time, guest file reads, image work (with the kernel time in it),
// protection and fault-handler time, pipeline compiles, the process's CPU and page faults, the guest's sleeps and
// waits, and the three threads that used the most CPU in it. Costs nothing between gaps (the /proc reads happen
// only at a gap's start and end).
#pragma once

#include <atomic>
#include <cstdint>

namespace BbFrameGap {

/// VideoOutDriver::Flip (with BB_FRAME_STATS=1).
void OnFlip();

/// The stats window took (exchanged to 0) these pipeline compile counts (vk_pipeline_cache.cpp's g_bb_compiles,
/// g_bb_compile_ns): kept so the gap report can count compiles across a window boundary.
void NoteCompilesTaken(std::uint64_t compiles, std::uint64_t compile_ns);

// Guest file reads come from pcport/runtime_file.c (runtime_file_totals: read/pread, package files included),
// guest sleeps from pcport/runtime_kernel.c (runtime_sleep_totals: usleep/nanosleep). Condition variables,
// semaphores and event flags are not in it (the "Guest waits per frame" lines cover those).

} // namespace BbFrameGap
