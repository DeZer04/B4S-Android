// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06: B4S_PACE_VSYNC=1, the frame cap on whole display refresh periods (b4s_pacing.h;
// docs/research/present-gsr2-pacing.md). The cap itself stays in videoout/driver.cpp (PresentThread).

#include "b4s_pacing.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <time.h>

#include "common/thread.h"
#include "video_core/renderer_vulkan/vk_common.h"

#include <condition_variable>

#include "../../b4s/input_latency.h" // B4S, 2026-12-10: the "Input latency:" line, B4S_INPUT_JIT (runtime/b4s)

#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace B4sPacing {

namespace {

std::atomic<uint64_t> g_refresh_ns{0};     ///< the display's refresh period
std::atomic<const char*> g_refresh_source{"none"};
std::atomic<int64_t> g_vsync_ns{0};        ///< a recent vsync (Choreographer frame time); 0: none known
std::atomic<int> g_choreo_state{0};        ///< 0 not started, 1 running, -1 unavailable
std::atomic<uint32_t> g_swapchain_period_calls{0}; ///< bbgpu_pace_period_ns from vk_swapchain.cpp
std::atomic<uint32_t> g_swapchain_hold_calls{0};   ///< NoDisplayHold from vk_swapchain.cpp
std::atomic<bool> g_shown_fed{false};      ///< bbgpu_pace_note_shown was called
std::atomic<uint32_t> g_last_cap{0};       ///< B4S, 2026-12-09: the cap at the last flip (OnFlip), for NoteRefresh
std::mutex g_log_mutex;

/// Frames by how many refresh periods they lasted: [0] under half a period, [n] n periods, [6] six or more.
struct Buckets {
    std::array<std::atomic<uint32_t>, 7> n{};
    int64_t last = 0; ///< the previous event (only its own thread touches it)

    void Count(int64_t now) {
        const int64_t previous = last;
        last = now;
        const int64_t p = int64_t(g_refresh_ns.load(std::memory_order_relaxed));
        if (!previous || !p || now <= previous || now - previous > 1'000'000'000) {
            return; // the first one, or after a pause
        }
        const int64_t periods = (now - previous + p / 2) / p;
        n[std::min<int64_t>(periods, 6)].fetch_add(1, std::memory_order_relaxed);
    }
    /// "a/b/c/d/e/f" for <=1/2/3/4/5/6+, and the counts reset.
    std::string Take(uint32_t& total) {
        std::array<uint32_t, 7> v{};
        for (size_t i = 0; i < v.size(); ++i) {
            v[i] = n[i].exchange(0, std::memory_order_relaxed);
        }
        total = 0;
        for (uint32_t x : v) {
            total += x;
        }
        char text[96];
        std::snprintf(text, sizeof(text), "%u/%u/%u/%u/%u/%u", v[0] + v[1], v[2], v[3], v[4], v[5],
                      v[6]);
        return text;
    }
};
Buckets g_flips, g_presents, g_shown;

/// A sum, count and maximum, added to from one thread and taken by the reporting one.
struct Stat {
    std::atomic<int64_t> sum{0}, max{0};
    std::atomic<uint32_t> n{0};

    void Add(int64_t v) {
        sum.fetch_add(v, std::memory_order_relaxed);
        n.fetch_add(1, std::memory_order_relaxed);
        int64_t m = max.load(std::memory_order_relaxed);
        while (v > m && !max.compare_exchange_weak(m, v, std::memory_order_relaxed)) {
        }
    }
    struct Taken {
        double mean = 0, max = 0;
        uint32_t n = 0;
    };
    /// Mean and maximum divided by `unit`, and the counts reset.
    Taken Take(double unit) {
        Taken t;
        t.n = n.exchange(0, std::memory_order_relaxed);
        const int64_t s = sum.exchange(0, std::memory_order_relaxed);
        t.max = double(max.exchange(0, std::memory_order_relaxed)) / unit;
        t.mean = t.n ? double(s) / t.n / unit : 0.0;
        return t;
    }
};
Stat g_queued;      ///< earlier flips not yet presented, at each flip
Stat g_held;        ///< B4S_LOW_LATENCY: the GPU thread held at the flip (ns)
Stat g_acquire;     ///< vkAcquireNextImageKHR (ns)
Stat g_to_release;  ///< flip queued -> released by the cap (ns)
Stat g_to_present;  ///< released -> vkQueuePresentKHR returned (ns)
Stat g_to_shown;    ///< vkQueuePresentKHR returned -> shown (display timing, ns)

bool Flag(const char* name) {
    const char* env = std::getenv(name);
    return env && env[0] == '1';
}

int64_t PhaseNs() {
    static const int64_t phase = [] {
        const char* env = std::getenv("B4S_PACE_VSYNC_PHASE_US");
        return int64_t(std::clamp(env && *env ? std::atoi(env) : 500, -20000, 20000)) * 1000;
    }();
    return phase;
}

/// B4S, 2026-12-09 (custom FPS lock, docs/research/fps-lock-2026-12-09.md): the whole number of refresh periods a
/// frame of `fps` lasts, or 0 when 1/fps is not one. Whole means within 1.5 % of n periods: a 121.38 Hz panel's
/// 4 x 8.24 ms = 32.95 ms counts for 30 fps (30.35 fps, the game's variable step absorbs it), 2.4 periods (50 fps
/// at 120 Hz, 25 at 60 Hz) does not. Before, the nearest whole number was taken whatever the remainder: 50 fps
/// at 120 Hz was paced at 2 periods = 60 fps, faster than the cap.
uint32_t WholePeriods(uint32_t fps, uint64_t refresh_ns) {
    if (!fps || !refresh_ns) {
        return 0;
    }
    const double ratio = 1e9 / double(fps) / double(refresh_ns);
    const double n = std::max(1.0, std::round(ratio));
    return std::fabs(ratio - n) <= 0.015 * n ? uint32_t(n) : 0;
}

/// "cap 40 fps paced at 3 refresh periods = 25.00 ms (40.00 fps)", or for a cap that is not a whole number of
/// periods "cap 50 fps = 2.40 refresh periods, not a whole number: paced at 1/fps = 20.00 ms (frames last 2 or 3
/// periods: uneven)". The phone test reads this (the "Pacing:" line every 5 s).
std::string DescribeCap(uint32_t fps, uint64_t refresh_ns) {
    char text[200];
    const double ms = refresh_ns / 1e6;
    if (const uint32_t n = WholePeriods(fps, refresh_ns)) {
        std::snprintf(text, sizeof(text), "cap %u fps paced at %u refresh periods = %.2f ms (%.2f fps)", fps, n,
                      n * ms, 1e3 / (n * ms));
    } else {
        const double ratio = 1e3 / fps / ms;
        const uint32_t shorter = uint32_t(std::max(1.0, std::floor(ratio)));
        std::snprintf(text, sizeof(text),
                      "cap %u fps = %.2f refresh periods, not a whole number: paced at 1/fps = %.2f ms (frames "
                      "last %u or %u periods: uneven)",
                      fps, ratio, 1e3 / fps, shorter, shorter + 1);
    }
    return text;
}

#if defined(__ANDROID__)
// The NDK's Choreographer (libandroid, API 29/30), looked up at run time like perf_android.c's ADPF: the
// headless adb test binary has no such dependency at link time.
using FrameCallback64 = void (*)(int64_t frame_time_nanos, void* data);
using RefreshRateCallback = void (*)(int64_t vsync_period_nanos, void* data);
struct Choreographer {
    void* (*get_instance)() = nullptr;
    void (*post64)(void*, FrameCallback64, void*) = nullptr;
    void (*post_delayed64)(void*, FrameCallback64, void*, uint32_t) = nullptr;
    void (*register_refresh)(void*, RefreshRateCallback, void*) = nullptr;
    void* (*looper_prepare)(int) = nullptr;
    int (*looper_poll_once)(int, int*, int*, void**) = nullptr;
    void* instance = nullptr;
};
Choreographer g_ch;
/// The frame callback chain in force: a callback of an older one (before a refresh change) does not post
/// again, so there is never more than one chain.
std::atomic<uint32_t> g_generation{0};

void OnVsync(int64_t frame_time_nanos, void* data) {
    g_vsync_ns.store(frame_time_nanos, std::memory_order_relaxed);
    if (uint32_t(uintptr_t(data)) == g_generation.load(std::memory_order_relaxed)) {
        g_ch.post_delayed64(g_ch.instance, OnVsync, data, 250); // four phase samples a second
    }
}

void OnRefreshRate(int64_t vsync_period_nanos, void*) {
    NoteRefresh(uint64_t(vsync_period_nanos), "Choreographer");
    // The phase of the new mode at once (NoteRefresh forgot the old vsync on a change).
    const uint32_t generation = g_generation.fetch_add(1, std::memory_order_relaxed) + 1;
    g_ch.post64(g_ch.instance, OnVsync, reinterpret_cast<void*>(uintptr_t(generation)));
}

void ChoreographerThread() {
    Common::SetCurrentThreadName("b4s:vsync");
    void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (lib) {
        g_ch.get_instance = reinterpret_cast<void* (*)()>(dlsym(lib, "AChoreographer_getInstance"));
        g_ch.post64 = reinterpret_cast<void (*)(void*, FrameCallback64, void*)>(
            dlsym(lib, "AChoreographer_postFrameCallback64"));
        g_ch.post_delayed64 = reinterpret_cast<void (*)(void*, FrameCallback64, void*, uint32_t)>(
            dlsym(lib, "AChoreographer_postFrameCallbackDelayed64"));
        g_ch.register_refresh = reinterpret_cast<void (*)(void*, RefreshRateCallback, void*)>(
            dlsym(lib, "AChoreographer_registerRefreshRateCallback"));
        g_ch.looper_prepare = reinterpret_cast<void* (*)(int)>(dlsym(lib, "ALooper_prepare"));
        g_ch.looper_poll_once =
            reinterpret_cast<int (*)(int, int*, int*, void**)>(dlsym(lib, "ALooper_pollOnce"));
    }
    if (!g_ch.get_instance || !g_ch.post64 || !g_ch.post_delayed64 || !g_ch.looper_prepare ||
        !g_ch.looper_poll_once) {
        g_choreo_state = -1;
        std::printf("B4S: B4S_PACE_VSYNC: no Choreographer in libandroid.so: refresh from display timing "
                    "only, flips not aligned to the vsync\n");
        std::fflush(stdout);
        return;
    }
    g_ch.looper_prepare(0);
    g_ch.instance = g_ch.get_instance();
    if (!g_ch.instance) {
        g_choreo_state = -1;
        std::printf("B4S: B4S_PACE_VSYNC: AChoreographer_getInstance failed: flips not aligned to the "
                    "vsync\n");
        std::fflush(stdout);
        return;
    }
    if (g_ch.register_refresh) {
        g_ch.register_refresh(g_ch.instance, OnRefreshRate, nullptr);
    }
    g_ch.post64(g_ch.instance, OnVsync, reinterpret_cast<void*>(uintptr_t(g_generation.load())));
    g_choreo_state = 1;
    std::printf("B4S: B4S_PACE_VSYNC: vsync phase from the Choreographer (refresh-rate callbacks %s), "
                "flips released %.2f ms after a vsync (B4S_PACE_VSYNC_PHASE_US)\n",
                g_ch.register_refresh ? "on" : "unavailable", PhaseNs() / 1e6);
    std::fflush(stdout);
    for (;;) {
        if (g_ch.looper_poll_once(-1, nullptr, nullptr, nullptr) == -4) { // ALOOPER_POLL_ERROR
            g_choreo_state = -1;
            g_vsync_ns = 0;
            return;
        }
    }
}
#endif

} // namespace

bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_PACE_VSYNC");
        return env && env[0] == '1';
    }();
    return on;
}

int64_t NowNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

void Start() {
    if (!Enabled()) {
        return;
    }
    static std::once_flag once;
    std::call_once(once, [] {
        std::printf("B4S: B4S_PACE_VSYNC=1: the frame cap paces on whole display refresh periods "
                    "(\"Pacing:\" line every 5 s)\n");
        std::fflush(stdout);
#if defined(__ANDROID__)
        std::thread(ChoreographerThread).detach();
#endif
    });
}

uint64_t PeriodNs(uint32_t fps) {
    if (fps == 0) {
        return 0;
    }
    const uint64_t target = 1'000'000'000ull / fps;
    const uint64_t refresh = Enabled() ? g_refresh_ns.load(std::memory_order_relaxed) : 0;
    // B4S, 2026-12-09: whole periods only when the cap is a whole number of them; else 1/fps (uneven, but never
    // faster than the cap), and Even() keeps such slots off the vsync grid.
    const uint32_t n = WholePeriods(fps, refresh);
    return n ? n * refresh : target;
}

bool Even(uint32_t fps) {
    return Enabled() && WholePeriods(fps, g_refresh_ns.load(std::memory_order_relaxed)) != 0;
}

int64_t Snap(int64_t slot_ns) {
    if (!Enabled()) {
        return slot_ns;
    }
    const int64_t vsync = g_vsync_ns.load(std::memory_order_relaxed);
    const int64_t p = int64_t(g_refresh_ns.load(std::memory_order_relaxed));
    // A vsync over 2 s from the slot: the grid would carry the period's error that far; not used.
    if (!vsync || !p || slot_ns - vsync > 2'000'000'000 || vsync - slot_ns > 2'000'000'000) {
        return slot_ns;
    }
    const int64_t base = vsync + PhaseNs();
    const int64_t d = slot_ns - base;
    const int64_t k = d >= 0 ? (d + p / 2) / p : -((-d + p / 2) / p);
    return base + k * p;
}

void NoteRefresh(uint64_t period_ns, const char* source) {
    if (period_ns < 1'000'000 || period_ns > 100'000'000) {
        return;
    }
    const uint64_t old = g_refresh_ns.exchange(period_ns, std::memory_order_relaxed);
    // The reported period wobbles by a few microseconds: only a mode change (over 0.5 %) is one.
    const uint64_t diff = old > period_ns ? old - period_ns : period_ns - old;
    if (old && diff * 200 <= old) {
        return;
    }
    g_refresh_source.store(source, std::memory_order_relaxed);
    g_vsync_ns.store(0, std::memory_order_relaxed); // the old mode's vsync grid no longer holds
    std::scoped_lock lock{g_log_mutex};
    const double ms = period_ns / 1e6;
    if (Enabled()) {
        // B4S, 2026-12-09: the cap in force (the last flip's; 30 before the first), whatever it is.
        const uint32_t cap = g_last_cap.load(std::memory_order_relaxed);
        std::printf("B4S: display refresh %.2f Hz (%s)%s: %s\n", 1e3 / ms, source, old ? ", changed" : "",
                    DescribeCap(cap ? cap : 30, period_ns).c_str());
    } else {
        std::printf("B4S: display refresh %.2f Hz (%s)\n", 1e3 / ms, source);
    }
    std::fflush(stdout);
}

namespace {
// B4S, 2026-12-10 (agent INPUTLAT): B4S_LOW_LATENCY in parts (b4s_pacing.h).
enum Part : unsigned { PartHold = 1, PartAhead = 2, PartSwapchain = 4, PartTiming = 8, PartAll = 15 };

unsigned Parts() {
    static const unsigned parts = [] {
        // On by default since 2026-12-07 (the owner, after dev24 on the Poco X6: flip to display 112 -> ~50 ms at
        // the same fps); B4S_LOW_LATENCY=0 turns it off.
        const char* env = std::getenv("B4S_LOW_LATENCY");
        if (env && env[0] == '0') {
            return 0u;
        }
        unsigned p = PartAll;
        const char* off = std::getenv("B4S_LOW_LATENCY_OFF");
        const std::string o = off ? off : "";
        if (o.find("hold") != std::string::npos) p &= ~PartHold;
        if (o.find("ahead") != std::string::npos) p &= ~PartAhead;
        if (o.find("swapchain") != std::string::npos) p &= ~PartSwapchain;
        if (o.find("timing") != std::string::npos) p &= ~PartTiming;
        const char* fg = std::getenv("B4S_FRAMEGEN");
        const bool framegen = fg && fg[0] == '1';
        if (framegen) p &= ~PartHold;
        std::printf("B4S: B4S_LOW_LATENCY (on; =0 turns it off): parts:%s%s%s%s%s%s%s%s\n",
                    p & PartHold ? " hold (the next flip waits for the previous present)" : "",
                    p & PartAhead ? " ahead (BB_FRAMES_AHEAD 1)" : "",
                    p & PartSwapchain ? " swapchain (minimum images, MAILBOX or FIFO_RELAXED when offered)" : "",
                    p & PartTiming ? " timing (no desired present time hold)" : "", p ? "" : " none",
                    o.empty() ? "" : "; B4S_LOW_LATENCY_OFF=", o.c_str(),
                    framegen ? "; no flip hold with frame generation (its presents wait for the display)" : "");
        std::fflush(stdout);
        return p;
    }();
    return parts;
}
} // namespace

bool LowLatency() {
    return Parts() != 0;
}

bool LowLatencyHold() {
    return (Parts() & PartHold) != 0;
}

bool InputStats() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_INPUT_STATS");
        return !(env && env[0] == '0');
    }();
    return on;
}

bool LatencyStats() {
    static const bool on = Flag("BB_FRAME_STATS") || LowLatency() || Enabled();
    return on;
}

bool NoDisplayHold() {
    g_swapchain_hold_calls.fetch_add(1, std::memory_order_relaxed);
    return (Parts() & PartTiming) || Enabled();
}

uint32_t ExtraSwapchainImages() {
    return (Parts() & PartSwapchain) ? 0 : 1;
}

const char* PresentModeRequest(bool mailbox_offered, bool fifo_relaxed_offered) {
    if (const char* want = std::getenv("B4S_PRESENT_MODE"); want && *want) {
        return want;
    }
    if (!(Parts() & PartSwapchain)) {
        return nullptr;
    }
    // MAILBOX: a newer frame replaces a queued one, nothing waits behind another. FIFO_RELAXED: a late frame
    // goes out at once instead of at the next vsync. Else FIFO, as without the mode.
    return mailbox_offered ? "mailbox" : fifo_relaxed_offered ? "fifo_relaxed" : nullptr;
}

uint32_t DefaultFramesAhead() {
    return (Parts() & PartAhead) ? 1 : 2;
}

void NoteFlipQueued(uint32_t earlier) {
    g_queued.Add(earlier);
}

void NoteFlipHeld(int64_t ns) {
    g_held.Add(ns);
}

void NoteAcquire(int64_t ns) {
    g_acquire.Add(ns);
}

void NotePresented(int64_t flip_ns, int64_t release_ns, int64_t returned_ns) {
    if (flip_ns && release_ns >= flip_ns) {
        g_to_release.Add(release_ns - flip_ns);
    }
    if (release_ns && returned_ns >= release_ns) {
        g_to_present.Add(returned_ns - release_ns);
    }
}

namespace {

void ReportPacing(int64_t now, double seconds, uint32_t fps) {
    uint32_t flips = 0, presents = 0, shown = 0;
    const std::string f = g_flips.Take(flips), p = g_presents.Take(presents), s = g_shown.Take(shown);
    const uint64_t refresh = g_refresh_ns.load(std::memory_order_relaxed);
    std::string cap;
    char text[256];
    if (!refresh) {
        cap = "display refresh unknown: the cap paces at 1/fps";
    } else if (fps) {
        std::snprintf(text, sizeof(text), "display %.2f Hz (%s); ", 1e9 / double(refresh), g_refresh_source.load());
        cap = text + DescribeCap(fps, refresh);
    } else {
        std::snprintf(text, sizeof(text), "display %.2f Hz (%s); no frame cap",
                      1e9 / double(refresh), g_refresh_source.load());
        cap = text;
    }
    std::string phase;
    const int64_t vsync = g_vsync_ns.load(std::memory_order_relaxed);
    if (g_choreo_state.load() == 1 && vsync) {
        std::snprintf(text, sizeof(text), "flips %.2f ms after a vsync (Choreographer, sampled %.2f s ago)",
                      PhaseNs() / 1e6, (now - vsync) / 1e9);
        phase = text;
    } else {
        phase = g_choreo_state.load() == -1 ? "flips not aligned to the vsync (no Choreographer)"
                                            : "flips not aligned to the vsync yet (no vsync time)";
    }
    const std::string shown_text =
        g_shown_fed.load() ? "shown " + s + " (display timing)"
                           : "shown n/a (no display times: they need a frame cap, VK_GOOGLE_display_timing and "
                             "vk_swapchain.cpp's bbgpu_pace_note_shown)";
    std::string note;
    const char* pace = std::getenv("B4S_PACE");
    if (refresh && fps && g_swapchain_hold_calls.load() == 0 && !(pace && pace[0] == '0')) {
        note = "; NOTE: the swapchain still holds frames to its own 1/fps display times (vk_swapchain.cpp does "
               "not ask NoDisplayHold): run with B4S_PACE=0";
    }
    std::printf("Pacing: %s; %s; refresh periods per frame (<=1/2/3/4/5/6+) over %.1f s: flips %s, "
                "presents %s, %s%s\n",
                cap.c_str(), phase.c_str(), seconds, f.c_str(), p.c_str(), shown_text.c_str(), note.c_str());
}

void ReportLatency(double seconds) {
    const auto queued = g_queued.Take(1.0);
    const auto held = g_held.Take(1e6);
    const auto acquire = g_acquire.Take(1e6);
    const auto to_release = g_to_release.Take(1e6);
    const auto to_present = g_to_present.Take(1e6);
    const auto to_shown = g_to_shown.Take(1e6);
    if (!to_present.n) {
        return;
    }
    const double fps = to_present.n / seconds;
    char shown[160];
    double total = to_release.mean + to_present.mean;
    if (to_shown.n) {
        std::snprintf(shown, sizeof(shown), "%.1f ms (max %.1f; %u frames, VK_GOOGLE_display_timing)",
                      to_shown.mean, to_shown.max, to_shown.n);
        total += to_shown.mean;
    } else {
        std::snprintf(shown, sizeof(shown), "n/a (no display times: they need a frame cap and "
                                            "VK_GOOGLE_display_timing)");
    }
    char held_text[128];
    if (LowLatencyHold()) {
        std::snprintf(held_text, sizeof(held_text), "B4S_LOW_LATENCY: the GPU thread held %.2f ms per flip (max %.1f)",
                      held.mean, held.max);
    } else if (LowLatency()) {
        std::snprintf(held_text, sizeof(held_text), "B4S_LOW_LATENCY without its flip hold");
    } else {
        std::snprintf(held_text, sizeof(held_text), "B4S_LOW_LATENCY off");
    }
    std::printf("Latency: %.1f presents/s; at each flip %.2f earlier flips not yet presented (max %.0f); flip -> "
                "cap release %.1f ms (max %.1f) -> present returned %.1f ms (max %.1f; acquire %.2f ms, max %.1f) "
                "-> shown %s; flip -> %s %.1f ms = %.2f frames; %s\n",
                fps, queued.mean, queued.max, to_release.mean, to_release.max, to_present.mean, to_present.max,
                acquire.mean, acquire.max, shown, to_shown.n ? "shown" : "present", total,
                fps > 0 ? total * fps / 1000.0 : 0.0, held_text);
}

} // namespace

void OnFlip(uint32_t fps) {
    g_last_cap.store(fps, std::memory_order_relaxed);
    const bool pacing = Enabled(), latency = LatencyStats(), input = InputStats();
    if (!pacing && !latency && !input) {
        return;
    }
    const int64_t now = NowNs();
    if (pacing) {
        g_flips.Count(now);
    }
    static int64_t window = 0;
    if (!window) {
        window = now;
        return;
    }
    if (now - window < 5'000'000'000) {
        return;
    }
    const double seconds = (now - window) / 1e9;
    window = now;
    if (pacing) {
        ReportPacing(now, seconds, fps);
    }
    if (latency) {
        ReportLatency(seconds);
    }
    if (input) {
        b4s_lat_report(seconds); // B4S, 2026-12-10: the "Input latency:" line (b4s/input_latency.c)
    }
    std::fflush(stdout);
}

void OnPresent() {
    if (Enabled()) {
        g_presents.Count(NowNs()); // the presenter's thread only
    }
}

// B4S, 2026-12-10 (agent INPUTLAT): B4S_INPUT_JIT's GPU watch (b4s_pacing.h).
namespace {
std::atomic<uint32_t> g_presenting{0};
struct GpuWatch {
    struct Item {
        uint32_t seq;
        VkDevice device;
        VkSemaphore semaphore;
        uint64_t tick;
    };
    std::mutex mutex;
    std::condition_variable cv;
    std::array<Item, 8> items{};
    uint32_t head = 0, tail = 0; ///< under mutex
    bool started = false;

    void Run() {
        Common::SetCurrentThreadName("b4s:gpuwatch");
        for (;;) {
            Item item;
            {
                std::unique_lock lock{mutex};
                cv.wait(lock, [this] { return head != tail; });
                item = items[tail % items.size()];
                ++tail;
            }
            const vk::Device device{item.device};
            const vk::Semaphore semaphore{item.semaphore};
            const vk::SemaphoreWaitInfo info = {
                .semaphoreCount = 1,
                .pSemaphores = &semaphore,
                .pValues = &item.tick,
            };
            // A frame's GPU work takes a few ms to a few hundred; one over 2 s is the stall watch's business.
            if (device.waitSemaphores(&info, 2'000'000'000ull) == vk::Result::eSuccess) {
                b4s_lat_note_gpu_done(item.seq, NowNs());
            }
        }
    }
};
GpuWatch g_watch;
} // namespace

void SetPresenting(uint32_t seq) {
    g_presenting.store(seq, std::memory_order_relaxed);
}

void WatchGpu(void* device, uint64_t semaphore, uint64_t tick, bool game_frame) {
    const uint32_t seq = g_presenting.load(std::memory_order_relaxed);
    if (!game_frame || !seq || !device || !semaphore || !b4s_lat_jit_enabled()) {
        return;
    }
    {
        std::scoped_lock lock{g_watch.mutex};
        if (!g_watch.started) {
            g_watch.started = true;
            std::thread([] { g_watch.Run(); }).detach();
        }
        if (g_watch.head - g_watch.tail >= g_watch.items.size()) {
            ++g_watch.tail; // the oldest is dropped (the watch fell behind)
        }
        g_watch.items[g_watch.head % g_watch.items.size()] = {seq, static_cast<VkDevice>(device),
                                                              reinterpret_cast<VkSemaphore>(semaphore), tick};
        ++g_watch.head;
    }
    g_watch.cv.notify_one();
}

} // namespace B4sPacing

extern "C" uint64_t bbgpu_pace_period_ns(unsigned fps) {
    B4sPacing::g_swapchain_period_calls.fetch_add(1, std::memory_order_relaxed);
    return B4sPacing::PeriodNs(fps);
}

extern "C" void bbgpu_pace_note_shown(uint64_t actual_present_ns, uint64_t present_returned_ns) {
    if (actual_present_ns == 0) {
        return;
    }
    if (present_returned_ns) {
        b4s_lat_note_shown(int64_t(present_returned_ns), int64_t(actual_present_ns)); // B4S, 2026-12-10
    }
    if (B4sPacing::LatencyStats() && present_returned_ns && actual_present_ns > present_returned_ns) {
        B4sPacing::g_to_shown.Add(int64_t(actual_present_ns - present_returned_ns));
    }
    if (B4sPacing::Enabled()) {
        B4sPacing::g_shown_fed.store(true, std::memory_order_relaxed);
        B4sPacing::g_shown.Count(int64_t(actual_present_ns)); // the swapchain's (present) thread only
    }
}

extern "C" uint64_t bbgpu_display_refresh_ns(void) {
    return B4sPacing::g_refresh_ns.load(std::memory_order_relaxed);
}
