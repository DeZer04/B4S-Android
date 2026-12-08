// SPDX-License-Identifier: GPL-2.0-or-later
// engine BB_SECTIONS=1 (diagnostics): time the draw recording thread spends per part of a draw,
// inclusive (nested parts count in their parent too), printed with the draw pipe statistics.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <x86intrin.h>

namespace BbSections {
enum Id : std::uint32_t {
    Packet,          ///< a whole packet of the draw pipe
    Task,            ///< ordered tasks (fences, signals, DMA, flips)
    DrawRecord,
    PrepareRenderState,
    BindResources,
    BindBuffers,
    BindTextures,
    BeginRendering,
    ResolveVertexBuffers,
    ResolveIndexBuffer,
    EmitVertexBuffers,
    UpdateDynamicState,
    DispatchRecord,
    ShaderHle,
    ObtainBuffer,
    Flush,
    Motion,          ///< object motion (bone palettes, index ranges)
    PipelineBind,    ///< Pipeline::BindResources (descriptors, push constants)
    Kick,            ///< ResetBindings and the hand-over to the Vulkan recording threads
    Preupload,
    EnsureResident,
    ObtainStream,  ///< ObtainBuffer's copy of a small read-only buffer into the stream buffer
    ObtainVram,    ///< ObtainBuffer's VRAM path (SynchronizeMemory)
    // B4S, 2026-12-03 (agent GPU): parts of the GPU command thread's time without the draw pipe.
    VertexParts,   ///< BB_TBR_HOIST: the vertex parts of a draw (index scan, ObtainReadPart)
    GuestCopy,     ///< BufferCache::SmallGuestCopy: queueing a guest copy (or running it)
    CopyWait,      ///< Scheduler::WaitHostCopies: waiting for the copies (helping the copy threads)
    Select,        ///< B4S (docs/research/gpu-thread-cost.md): Rasterizer::Draw's pipeline selection
    Count,
};
inline constexpr const char* Names[Count] = {
    "packet",       "tasks",       "draw",          "render state", "bind",
    "buffers",      "textures",    "begin render",  "vertex",       "index",
    "emit vertex",  "dynamic",     "dispatch",      "HLE shader",   "ObtainBuffer",
    "flush",        "motion",      "descriptors",   "kick",         "preupload",
    "EnsureResident", "stream copy", "VRAM path", "vertex parts", "guest copy",
    "copy wait",    "select",
};
inline std::array<std::atomic<std::uint64_t>, Count> cycles{};

// B4S, 2026-12-07: BB_SECTIONS kept in a plain byte once read (-1: not yet), asked in every BB_SECTION scope (~20-40 a
// draw, on or off): a function-local static cost a load-acquire of its guard each time. Relaxed: every thread reads
// the same value from the environment.
inline std::atomic<signed char> enabled_state{-1};
[[gnu::noinline, gnu::cold]] inline bool ReadEnabled() {
    const char* env = std::getenv("BB_SECTIONS");
    const bool on = env && env[0] == '1';
    enabled_state.store(on ? 1 : 0, std::memory_order_relaxed);
    return on;
}
inline bool Enabled() {
    const signed char state = enabled_state.load(std::memory_order_relaxed);
    return state >= 0 ? state != 0 : ReadEnabled();
}
/// Set on the draw recording thread (DrawPipe::Run): only its time is counted. B4S: without the
/// draw pipe, on the GPU command thread (Rasterizer::DrawRecord), printed with the "Submit:" line.
inline thread_local bool recording_thread = false;

// B4S, 2026-12-06 (docs/research/gpu-thread-cost.md): on arm64 a part is timed with the generic timer's raw count
// (no isb, no 128-bit division: the compat __rdtsc() costs ~100+ cycles a call, many per draw, which the parts
// around each call took as their own time) and the timed thread is found by its thread pointer (a thread_local
// read is a TLSDESC call in the dlopen'ed libmain). The printers convert with TicksPerSecond().
inline std::atomic<std::uintptr_t> recording_tp{0};
inline std::uintptr_t ThreadPointer() {
#if defined(__aarch64__)
    std::uintptr_t tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    return tp;
#else
    return 0;
#endif
}
/// The calling thread is the one timed (DrawPipe::Run, or the GPU command thread without the draw pipe).
inline void MarkRecordingThread(bool on) {
    recording_thread = on;
    if (on) {
        recording_tp.store(ThreadPointer(), std::memory_order_relaxed);
    }
}
inline bool OnRecordingThread() {
#if defined(__aarch64__)
    return ThreadPointer() == recording_tp.load(std::memory_order_relaxed);
#else
    return recording_thread;
#endif
}
inline std::uint64_t Now() {
#if defined(__aarch64__)
    std::uint64_t ticks;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(ticks));
    return ticks;
#else
    return __rdtsc();
#endif
}
/// Now()'s ticks per second: the generic timer's frequency on arm64, else `measured` (the TSC's, by the caller).
inline double TicksPerSecond(double measured) {
#if defined(__aarch64__)
    std::uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    return double(frequency);
#else
    return measured;
#endif
}

struct Scope {
    // (the generic timer is far from 0 once the system runs: 0 means "not timed")
    explicit Scope(Id id_) : id{id_}, start{Enabled() && OnRecordingThread() ? Now() : 0} {}
    ~Scope() {
        if (start) {
            cycles[id].fetch_add(Now() - start, std::memory_order_relaxed);
        }
    }
    Id id;
    std::uint64_t start;
};
} // namespace BbSections

#define BB_SECTION_JOIN2(a, b) a##b
#define BB_SECTION_JOIN(a, b) BB_SECTION_JOIN2(a, b)
#define BB_SECTION(id) BbSections::Scope BB_SECTION_JOIN(bb_section_scope_, __LINE__){BbSections::id}
