// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-07 (agent CPUDRAW, docs/research/cpu-per-draw-plan.md): CPU time per frame and per draw of the
// threads the frame depends on, read from /proc/self/task/<tid>/schedstat every 5 s on a thread of its own
// (bb:CpuStats, nice 10: no file reads on the GPU command thread). Each group prints its time on a CPU and its time
// runnable but waiting for one (the share other threads took from it: the limit on phones with two fast cores),
// both in ms per presented frame, and its CPU per draw. One line:
//
//   CPU per frame (B4S_CPU_STATS, 5.0 s, 30.0 fps, 1208 draws/frame; ms on a CPU + ms waiting for one):
//   GPU command thread 14.9 + 0.6 (12.3 us/draw); recorder 1x 9.1 + 0.4 (7.5 us/draw); copies 2x ...
//
// On by default with BB_FRAME_STATS=1; B4S_CPU_STATS=1 or 0 overrides. Linux/Android only. Groups by thread name
// (comm, 15 characters): the game's main thread is "SDLThread" (the AudioOut feeders inherit that name too, ~0.75 %
// each, unless B4S_THREAD_BUDGET/B4S_AUDIO_LEAN name them bb:AudioFeed*).
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <unordered_map>

#if defined(__linux__)
#include <dirent.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "bbport_toggles.h"

#if defined(__linux__)
// B4S: guest sched_yield / scePthreadYield calls (pcport runtime_thread.c); weak: test binaries without the runtime.
extern "C" __attribute__((weak)) std::uint64_t b4s_guest_yield_count(void);
#endif

namespace BbCpuStats {

inline bool Enabled() {
    static const bool on = [] {
        if (const char* env = std::getenv("B4S_CPU_STATS"); env && env[0]) {
            return env[0] != '0';
        }
        return BbStats::enabled;
    }();
    return on;
}

namespace Detail {

enum Group : int { Gpu, Recorder, Copies, Prep, Main, Jobs, Render, Sound, Other, NumGroups };

inline const char* GroupName(int group) {
    static const char* const names[NumGroups] = {"GPU command thread", "recorder", "copies", "draw prep",
                                                 "game main",          "game jobs", "game render", "sound",
                                                 "other"};
    return names[group];
}

inline bool Starts(const char* name, const char* prefix) {
    return std::strncmp(name, prefix, std::strlen(prefix)) == 0;
}

inline int GroupOf(const char* name) {
    if (Starts(name, "shadPS4:GpuComm")) {
        return Gpu;
    }
    if (Starts(name, "bb:VkRecorder")) {
        return Recorder;
    }
    if (Starts(name, "bb:Copy")) {
        return Copies;
    }
    if (Starts(name, "bb:DrawPrep") || Starts(name, "bb:DrawScan")) {
        return Prep;
    }
    if (Starts(name, "SDLThread")) {
        return Main;
    }
    if (Starts(name, "JobThread")) {
        return Jobs;
    }
    if (Starts(name, "rendering")) {
        return Render;
    }
    if (Starts(name, "AudioOut") || Starts(name, "sSound") || Starts(name, "bb:AudioFeed")) {
        return Sound;
    }
    return Other;
}

#if defined(__linux__)
struct Sample {
    std::uint64_t run_ns = 0, wait_ns = 0;
    std::uint32_t seen = 0; ///< window number of the last sample
};

inline bool ReadSmall(const char* path, char* out, std::size_t size) {
    FILE* file = std::fopen(path, "r");
    if (!file) {
        return false;
    }
    const std::size_t got = std::fread(out, 1, size - 1, file);
    std::fclose(file);
    out[got] = '\0';
    return got > 0;
}

inline void Loop() {
    char name_buf[16] = "bb:CpuStats";
    pthread_setname_np(pthread_self(), name_buf);
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
    std::unordered_map<long, Sample> samples;
    std::uint32_t window = 0;
    auto last_time = std::chrono::steady_clock::now();
    std::uint64_t last_frames = BbStats::frame_number.load(std::memory_order_relaxed);
    std::uint64_t last_draws = BbStats::draws.load(std::memory_order_relaxed);
    std::uint64_t last_yields = b4s_guest_yield_count ? b4s_guest_yield_count() : 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        ++window;
        double run[NumGroups]{}, wait[NumGroups]{};
        int threads[NumGroups]{};
        DIR* dir = opendir("/proc/self/task");
        if (!dir) {
            return; // not readable here: no line at all
        }
        while (const dirent* entry = readdir(dir)) {
            const long tid = std::strtol(entry->d_name, nullptr, 10);
            if (tid <= 0) {
                continue;
            }
            char path[64], comm[32], stat[96];
            std::snprintf(path, sizeof(path), "/proc/self/task/%ld/comm", tid);
            if (!ReadSmall(path, comm, sizeof(comm))) {
                continue;
            }
            comm[std::strcspn(comm, "\n")] = '\0';
            std::snprintf(path, sizeof(path), "/proc/self/task/%ld/schedstat", tid);
            unsigned long long run_ns = 0, wait_ns = 0;
            if (!ReadSmall(path, stat, sizeof(stat)) || std::sscanf(stat, "%llu %llu", &run_ns, &wait_ns) != 2) {
                continue;
            }
            auto [it, is_new] = samples.try_emplace(tid);
            Sample& sample = it->second;
            // A thread first seen in this window started in it (but not in the first window: everything is new).
            const std::uint64_t d_run = is_new ? (window > 1 ? run_ns : 0) : run_ns - sample.run_ns;
            const std::uint64_t d_wait = is_new ? (window > 1 ? wait_ns : 0) : wait_ns - sample.wait_ns;
            sample.run_ns = run_ns;
            sample.wait_ns = wait_ns;
            sample.seen = window;
            const int group = GroupOf(comm);
            run[group] += double(d_run);
            wait[group] += double(d_wait);
            threads[group] += d_run > 0;
        }
        closedir(dir);
        for (auto it = samples.begin(); it != samples.end();) { // threads that ended
            it = it->second.seen == window ? std::next(it) : samples.erase(it);
        }
        const auto now = std::chrono::steady_clock::now();
        const std::uint64_t frames_now = BbStats::frame_number.load(std::memory_order_relaxed);
        const std::uint64_t draws_now = BbStats::draws.load(std::memory_order_relaxed);
        const std::uint64_t yields_now = b4s_guest_yield_count ? b4s_guest_yield_count() : 0;
        const double seconds = std::chrono::duration<double>(now - last_time).count();
        const double frames = double(std::uint32_t(frames_now - last_frames));
        const double draws = double(draws_now - last_draws);
        const double yields = double(yields_now - last_yields);
        last_time = now;
        last_frames = frames_now;
        last_draws = draws_now;
        last_yields = yields_now;
        if (window == 1 || frames < 1.0) {
            continue;
        }
        std::string line;
        char part[192];
        std::snprintf(part, sizeof(part),
                      "CPU per frame (B4S_CPU_STATS, %.1f s, %.1f fps, %.0f draws/frame; ms on a CPU + ms waiting "
                      "for one):",
                      seconds, frames / seconds, draws / frames);
        line += part;
        double all_run = 0, all_wait = 0, renderer_run = 0;
        for (int g = 0; g < NumGroups; ++g) {
            all_run += run[g];
            all_wait += wait[g];
            if (g == Gpu || g == Recorder || g == Copies || g == Prep) {
                renderer_run += run[g];
            }
            if (threads[g] == 0 && run[g] == 0.0) {
                continue;
            }
            const double ms = run[g] / 1e6 / frames, wait_ms = wait[g] / 1e6 / frames;
            if (g == Gpu || g == Recorder || g == Copies || g == Prep) {
                std::snprintf(part, sizeof(part), " %s %dx %.1f + %.1f (%.2f us/draw);", GroupName(g), threads[g], ms,
                              wait_ms, draws > 0 ? run[g] / 1e3 / draws : 0.0);
            } else {
                std::snprintf(part, sizeof(part), " %s %dx %.1f + %.1f;", GroupName(g), threads[g], ms, wait_ms);
            }
            line += part;
        }
        std::snprintf(part, sizeof(part),
                      " all %.1f + %.1f (%.2f cores busy, %.2f waiting); renderer threads %.2f us/draw; guest "
                      "yields %.0f/frame\n",
                      all_run / 1e6 / frames, all_wait / 1e6 / frames, all_run / 1e9 / seconds,
                      all_wait / 1e9 / seconds, draws > 0 ? renderer_run / 1e3 / draws : 0.0, yields / frames);
        line += part;
        std::fputs(line.c_str(), stdout);
        std::fflush(stdout);
    }
}
#endif

} // namespace Detail

/// Starts the 5 s line once (Rasterizer's constructor), when Enabled().
inline void Start() {
#if defined(__linux__)
    static std::atomic<bool> started{false};
    if (!Enabled() || started.exchange(true)) {
        return;
    }
    std::thread(&Detail::Loop).detach();
    std::printf("GPU: CPU per frame of the frame's threads every 5 s (B4S_CPU_STATS)\n");
#endif
}

} // namespace BbCpuStats
