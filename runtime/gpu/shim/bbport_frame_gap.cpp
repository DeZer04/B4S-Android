// B4S BB_FRAME_STATS: the frame-gap report (bbport_frame_gap.h).
#include "bbport_frame_gap.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <dirent.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#include "bbport_toggles.h"

#ifndef _WIN32
extern "C" void runtime_file_totals(std::uint64_t* reads, std::uint64_t* bytes, std::uint64_t* ns)
    __attribute__((weak));                                                    // pcport/runtime_file.c
extern "C" void runtime_sleep_totals(std::uint64_t* calls, std::uint64_t* ns) __attribute__((weak)); // runtime_kernel.c
#else
static void (*const runtime_file_totals)(std::uint64_t*, std::uint64_t*, std::uint64_t*) = nullptr;
static void (*const runtime_sleep_totals)(std::uint64_t*, std::uint64_t*) = nullptr;
#endif

namespace Vulkan {
extern std::atomic<std::uint64_t> g_bb_compile_ns; // vk_pipeline_cache.cpp (the stats window takes them: see below)
extern std::atomic<std::uint32_t> g_bb_compiles;
} // namespace Vulkan

namespace BbFrameGap {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::uint64_t kGapNs = 500'000'000, kBaselineNs = 300'000'000;

std::atomic<std::uint64_t> last_flip_ns{0}, flips{0};
std::atomic<std::uint64_t> gap_start_ns{0}, gap_end_ns{0}; // set by OnFlip when a gap ended (end != 0: pending)

std::uint64_t NowNs() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

struct Snapshot {
    std::uint64_t at_ns = 0;
    std::uint64_t reads = 0, read_bytes = 0, read_ns = 0, waits = 0, wait_ns = 0;
    std::uint64_t images = 0, image_bytes = 0, create_ns = 0, create_k = 0, refresh_ns = 0, refresh_k = 0,
                  resident_ns = 0, resident_k = 0, protect_ns = 0, protect_calls = 0, protect_pages = 0,
                  fault_ns = 0, compiles = 0, compile_ns = 0;
    std::uint64_t user_us = 0, sys_us = 0, minflt = 0, majflt = 0;
    std::map<int, std::pair<std::string, std::uint64_t>> threads; // tid -> (name, utime + stime ticks)
};

// The compile counters the stats window exchanges to 0 every 5 s: what it took, plus what is still there.
std::atomic<std::uint64_t> compiles_taken{0}, compile_ns_taken{0};

Snapshot Take() {
    Snapshot s;
    s.at_ns = NowNs();
    if (runtime_file_totals) {
        runtime_file_totals(&s.reads, &s.read_bytes, &s.read_ns);
    }
    if (runtime_sleep_totals) {
        runtime_sleep_totals(&s.waits, &s.wait_ns);
    }
    s.images = BbStats::images_registered.load(), s.image_bytes = BbStats::image_upload_bytes.load();
    s.create_ns = BbStats::t_image_create.load(), s.create_k = BbStats::k_image_create_us.load();
    s.refresh_ns = BbStats::t_refresh.load(), s.refresh_k = BbStats::k_refresh_us.load();
    s.resident_ns = BbStats::t_resident.load(), s.resident_k = BbStats::k_resident_us.load();
    s.protect_ns = BbStats::t_protect.load(), s.protect_calls = BbStats::protect_calls.load();
    s.protect_pages = BbStats::protect_pages.load();
    s.fault_ns = BbStats::t_read_faults.load() + BbStats::t_write_faults.load();
    s.compiles = compiles_taken.load() + Vulkan::g_bb_compiles.load();
    s.compile_ns = compile_ns_taken.load() + Vulkan::g_bb_compile_ns.load();
#ifndef _WIN32
    if (rusage usage{}; getrusage(RUSAGE_SELF, &usage) == 0) {
        s.user_us = std::uint64_t(usage.ru_utime.tv_sec) * 1000000 + usage.ru_utime.tv_usec;
        s.sys_us = std::uint64_t(usage.ru_stime.tv_sec) * 1000000 + usage.ru_stime.tv_usec;
        s.minflt = usage.ru_minflt, s.majflt = usage.ru_majflt;
    }
    if (DIR* dir = opendir("/proc/self/task")) {
        while (const dirent* entry = readdir(dir)) {
            const int tid = std::atoi(entry->d_name);
            if (tid <= 0) {
                continue;
            }
            char path[64], buf[512];
            std::snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
            FILE* f = std::fopen(path, "r");
            if (!f) {
                continue;
            }
            const std::size_t n = std::fread(buf, 1, sizeof buf - 1, f);
            std::fclose(f);
            buf[n] = 0;
            // "tid (comm) state ... utime(14) stime(15)": the name may hold spaces, so parse after the last ')'
            const char* open = std::strchr(buf, '(');
            const char* close = std::strrchr(buf, ')');
            if (!open || !close || close < open) {
                continue;
            }
            unsigned long long utime = 0, stime = 0;
            const char* p = close + 2;
            for (int field = 3; field < 14 && p; ++field) { // skip state .. cmajflt (fields 3-13)
                p = std::strchr(p, ' ');
                p = p ? p + 1 : nullptr;
            }
            if (!p || std::sscanf(p, "%llu %llu", &utime, &stime) != 2) {
                continue;
            }
            s.threads[tid] = {std::string(open + 1, close) + "/" + std::to_string(tid), utime + stime};
        }
        closedir(dir);
    }
#endif
    return s;
}

void Report(const Snapshot& a, const Snapshot& b, std::uint64_t gap_ns, std::uint64_t end_ns) {
    const auto ms = [](std::uint64_t ns) { return double(ns) / 1e6; };
#ifndef _WIN32
    const double tick_ms = 1000.0 / double(sysconf(_SC_CLK_TCK));
#else
    const double tick_ms = 10.0;
#endif
    std::vector<std::pair<std::uint64_t, std::string>> top;
    for (const auto& [tid, now] : b.threads) {
        const auto it = a.threads.find(tid);
        const std::uint64_t before = it == a.threads.end() ? 0 : it->second.second;
        if (now.second > before) {
            top.emplace_back(now.second - before, now.first);
        }
    }
    std::sort(top.rbegin(), top.rend());
    std::string threads;
    for (std::size_t i = 0; i < top.size() && i < 3; ++i) {
        char item[96];
        std::snprintf(item, sizeof item, "%s%s %.0f ms", i ? ", " : "", top[i].second.c_str(), double(top[i].first) * tick_ms);
        threads += item;
    }
    std::printf("Frame gap: %.0f ms without a frame, ended at %.3f s (monotonic); measured over the last %.0f ms: "
                "process CPU user %.0f ms, kernel %.0f ms, page faults %llu minor, %llu major (file-backed reads); "
                "guest file reads %llu, %.1f MB in %.0f ms; guest sleeps %llu, %.0f thread-ms; images %llu "
                "registered, %.1f MB uploads, create %.0f ms (kernel %.0f), refresh %.0f ms (kernel %.0f), residency "
                "%.0f ms (kernel %.0f); protect %.0f ms (%llu calls, %llu pages), fault handlers %.0f ms; pipeline "
                "compiles %llu, %.0f ms; most CPU: %s\n",
                ms(gap_ns), double(end_ns) / 1e9, ms(b.at_ns - a.at_ns), (b.user_us - a.user_us) / 1e3,
                (b.sys_us - a.sys_us) / 1e3, (unsigned long long)(b.minflt - a.minflt),
                (unsigned long long)(b.majflt - a.majflt), (unsigned long long)(b.reads - a.reads),
                (b.read_bytes - a.read_bytes) / 1e6, ms(b.read_ns - a.read_ns), (unsigned long long)(b.waits - a.waits),
                ms(b.wait_ns - a.wait_ns), (unsigned long long)(b.images - a.images),
                (b.image_bytes - a.image_bytes) / 1e6, ms(b.create_ns - a.create_ns), (b.create_k - a.create_k) / 1e3,
                ms(b.refresh_ns - a.refresh_ns), (b.refresh_k - a.refresh_k) / 1e3, ms(b.resident_ns - a.resident_ns),
                (b.resident_k - a.resident_k) / 1e3, ms(b.protect_ns - a.protect_ns),
                (unsigned long long)(b.protect_calls - a.protect_calls),
                (unsigned long long)(b.protect_pages - a.protect_pages), ms(b.fault_ns - a.fault_ns),
                (unsigned long long)(b.compiles - a.compiles), ms(b.compile_ns - a.compile_ns),
                threads.empty() ? "-" : threads.c_str());
}

void Watchdog() {
#ifndef _WIN32
    pthread_setname_np(pthread_self(), "bb:FrameGap");
#endif
    Snapshot baseline;
    bool have_baseline = false;
    std::uint64_t baseline_flips = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const std::uint64_t now = NowNs(), last = last_flip_ns.load(std::memory_order_acquire);
        const std::uint64_t count = flips.load(std::memory_order_acquire);
        if (!have_baseline && last && now - last > kBaselineNs) { // no flip for 300 ms: a gap may be starting
            baseline = Take();
            baseline_flips = count;
            have_baseline = true;
        }
        if (const std::uint64_t end = gap_end_ns.exchange(0)) {
            const std::uint64_t start = gap_start_ns.load();
            if (have_baseline) {
                Report(baseline, Take(), end - start, end);
            } else {
                std::printf("Frame gap: %.0f ms without a frame, ended at %.3f s (monotonic); no baseline\n",
                            double(end - start) / 1e6, double(end) / 1e9);
            }
            have_baseline = false;
        } else if (have_baseline && count != baseline_flips) {
            have_baseline = false; // frames again before 500 ms: not a gap
        }
    }
}

} // namespace

void OnFlip() {
    const std::uint64_t now = NowNs();
    const std::uint64_t previous = last_flip_ns.exchange(now, std::memory_order_acq_rel);
    if (previous && now - previous > kGapNs) {
        gap_start_ns.store(previous);
        gap_end_ns.store(now);
    }
    if (flips.fetch_add(1, std::memory_order_acq_rel) == 0) {
        std::thread(Watchdog).detach();
    }
}

void NoteCompilesTaken(std::uint64_t compiles, std::uint64_t compile_ns) {
    compiles_taken.fetch_add(compiles, std::memory_order_relaxed);
    compile_ns_taken.fetch_add(compile_ns, std::memory_order_relaxed);
}

} // namespace BbFrameGap
