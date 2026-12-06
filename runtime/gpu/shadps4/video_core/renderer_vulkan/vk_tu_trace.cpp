// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06: BB_TU_TRACE=1, Turnip's render pass trace summed every 5 s (vk_tu_trace.h).

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "video_core/renderer_vulkan/vk_tu_trace.h"

#ifdef _WIN32
namespace Vulkan::TuTrace {
void Prepare() {}
} // namespace Vulkan::TuTrace
#else

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include "bbport_toggles.h"
#include "common/types.h"

namespace Vulkan::TuTrace {
namespace {

using Clock = std::chrono::steady_clock;
using Counts = std::unordered_map<std::string, u64>;

/// One kind of pass: size, attachments, Turnip's load/store/clear bytes per pixel.
struct Kind {
    u64 passes = 0, tiled = 0;
    u64 ns = 0, tiled_ns = 0;
    u64 draws = 0, bins = 0, lrz = 0;
    Counts reasons, lrz_off;
};

struct Window {
    std::unordered_map<std::string, Kind> kinds;
    Counts reasons;
    /// Other start_X/end_X pairs (gmem_load, gmem_store, ... when TU_GPU_TRACEPOINT adds them).
    std::unordered_map<std::string, std::pair<u64, u64>> others;
    u64 passes = 0, tiled = 0, ns = 0, tiled_ns = 0, lines = 0, unmatched = 0;
    u32 frame = 0;
    Clock::time_point since = Clock::now();
};

using Args = std::vector<std::pair<std::string, std::string>>;

/// "key=value, key=value, ...": a piece without '=' before its first space continues the value
/// before it (a reason string with ", " in it).
Args ParseArgs(const char* text) {
    Args args;
    std::string rest = text;
    while (!rest.empty() && (rest.back() == '\n' || rest.back() == '\r' || rest.back() == ' ')) {
        rest.pop_back();
    }
    size_t at = 0;
    while (at <= rest.size()) {
        size_t end = rest.find(", ", at);
        if (end == std::string::npos) {
            end = rest.size();
        }
        const std::string piece = rest.substr(at, end - at);
        const size_t eq = piece.find('=');
        const size_t space = piece.find(' ');
        if (eq != std::string::npos && (space == std::string::npos || eq < space)) {
            args.emplace_back(piece.substr(0, eq), piece.substr(eq + 1));
        } else if (!args.empty()) {
            args.back().second += ", " + piece;
        }
        if (end == rest.size()) {
            break;
        }
        at = end + 2;
    }
    return args;
}

const std::string& Get(const Args& args, const char* key) {
    static const std::string empty;
    for (const auto& [k, v] : args) {
        if (k == key) {
            return v;
        }
    }
    return empty;
}

u64 Number(const Args& args, const char* key) {
    return std::strtoull(Get(args, key).c_str(), nullptr, 10);
}

std::string Top(const Counts& counts, double frames, size_t n) {
    std::vector<std::pair<u64, std::string>> sorted;
    for (const auto& [name, count] : counts) {
        sorted.emplace_back(count, name);
    }
    std::ranges::sort(sorted, std::greater{});
    std::string text;
    for (size_t i = 0; i < std::min(n, sorted.size()); ++i) {
        char part[200];
        std::snprintf(part, sizeof(part), "%s%s %.1f", text.empty() ? "" : "; ",
                      sorted[i].second.c_str(), double(sorted[i].first) / frames);
        text += part;
    }
    return text.empty() ? std::string{"-"} : text;
}

std::string Reason(const std::string& reason, bool tiled) {
    if (reason.empty() || reason == "(null)") {
        return tiled ? "autotuner: GMEM" : "autotuner: sysmem";
    }
    return reason;
}

void Print(Window& w) {
    const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    const double frames = std::max<u32>(frame - w.frame, 1);
    const double seconds = std::chrono::duration<double>(Clock::now() - w.since).count();
    const auto ms = [&](u64 ns) { return double(ns) / 1e6 / frames; };
    std::printf("Turnip passes (BB_TU_TRACE, %.1f s, %.0f frames shown): %.1f passes/frame, %.2f "
                "ms/frame between their start and end timestamps; GMEM %.1f passes %.2f ms, sysmem "
                "%.1f passes %.2f ms; mode reasons per frame: %s\n",
                seconds, frames, double(w.passes) / frames, ms(w.ns), double(w.tiled) / frames,
                ms(w.tiled_ns), double(w.passes - w.tiled) / frames, ms(w.ns - w.tiled_ns),
                Top(w.reasons, frames, 6).c_str());
    std::vector<std::pair<u64, const std::string*>> order;
    for (const auto& [name, kind] : w.kinds) {
        order.emplace_back(kind.ns, &name);
    }
    std::ranges::sort(order, [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < std::min<size_t>(order.size(), 14); ++i) {
        const Kind& k = w.kinds[*order[i].second];
        std::printf("  %6.3f ms/frame %6.1f/frame  %s: GMEM %.0f%% of them (%.3f ms/frame, %.1f bins), "
                    "%.1f draws each, LRZ on %.0f%%; mode: %s; LRZ off: %s\n",
                    ms(k.ns), double(k.passes) / frames, order[i].second->c_str(),
                    100.0 * double(k.tiled) / double(std::max<u64>(k.passes, 1)), ms(k.tiled_ns),
                    double(k.bins) / double(std::max<u64>(k.tiled, 1)),
                    double(k.draws) / double(std::max<u64>(k.passes, 1)),
                    100.0 * double(k.lrz) / double(std::max<u64>(k.passes, 1)),
                    Top(k.reasons, frames, 3).c_str(), Top(k.lrz_off, frames, 2).c_str());
    }
    if (!w.others.empty()) {
        std::string text;
        for (const auto& [name, total] : w.others) {
            char part[160];
            std::snprintf(part, sizeof(part), "%s%s %.3f ms (%.1f)", text.empty() ? "" : ", ",
                          name.c_str(), ms(total.first), double(total.second) / frames);
            text += part;
        }
        std::printf("  other trace events per frame: %s\n", text.c_str());
    }
    std::fflush(stdout);
    w = Window{};
    w.frame = frame;
}

void Reader(int fd) {
    pthread_setname_np(pthread_self(), "bb:TuTrace");
    FILE* in = fdopen(fd, "r");
    if (!in) {
        std::printf("GPU: BB_TU_TRACE=1: cannot read the trace pipe (%s)\n", std::strerror(errno));
        return;
    }
    Window w;
    w.frame = BbStats::frame_number.load(std::memory_order_relaxed);
    bool first = true;
    bool open = false;
    u64 open_ns = 0, open_bins = 0;
    std::string open_kind;
    std::unordered_map<std::string, u64> starts;
    char* line = nullptr;
    size_t capacity = 0;
    while (getline(&line, &capacity, in) > 0) {
        // "%016lu %+9d: " + indentation + "name " + "key=value, ..." (u_trace print_txt_event).
        char* end = nullptr;
        const u64 ns = std::strtoull(line, &end, 10);
        if (end == line || *end != ' ') {
            continue; // batch header, ELAPSED, END OF FRAME
        }
        char* colon = std::strchr(end, ':');
        if (!colon) {
            continue;
        }
        char* p = colon + 1;
        while (*p == ' ') {
            ++p;
        }
        char* name_end = p;
        while (*name_end && *name_end != ' ' && *name_end != '\n') {
            ++name_end;
        }
        const std::string name(p, name_end);
        const char* args_text = *name_end == ' ' ? name_end + 1 : name_end;
        ++w.lines;
        if (first) {
            first = false;
            std::printf("GPU: BB_TU_TRACE=1: Turnip's trace is arriving (first event %s)\n",
                        name.c_str());
            std::fflush(stdout);
        }
        if (name == "start_render_pass") {
            const Args args = ParseArgs(args_text);
            char kind[160];
            std::snprintf(kind, sizeof(kind), "%sx%s %s att%s, B/px load %s store %s clear %s",
                          Get(args, "width").c_str(), Get(args, "height").c_str(),
                          Get(args, "attachment_count").c_str(),
                          Get(args, "hasDepth") == "true" ? " +depth" : "",
                          Get(args, "loadCPP").c_str(), Get(args, "storeCPP").c_str(),
                          Get(args, "clearCPP").c_str());
            w.unmatched += open ? 1 : 0;
            open = true;
            open_ns = ns;
            open_bins = Number(args, "numberOfBins");
            open_kind = kind;
        } else if (name == "end_render_pass") {
            if (!open || ns < open_ns) {
                ++w.unmatched;
                open = false;
                continue;
            }
            open = false;
            const Args args = ParseArgs(args_text);
            const bool tiled = Get(args, "tiledRender") == "true";
            const u64 duration = ns - open_ns;
            const std::string reason = Reason(Get(args, "forceRenderModeReason"), tiled);
            Kind& k = w.kinds[open_kind];
            ++k.passes;
            k.ns += duration;
            k.draws += Number(args, "drawCount");
            ++k.reasons[reason];
            ++w.reasons[reason];
            ++w.passes;
            w.ns += duration;
            if (tiled) {
                ++k.tiled;
                k.tiled_ns += duration;
                k.bins += open_bins;
                ++w.tiled;
                w.tiled_ns += duration;
            }
            if (Get(args, "lrz") == "true") {
                ++k.lrz;
            } else {
                const std::string& why = Get(args, "lrzDisableReason");
                ++k.lrz_off[why.empty() || why == "(null)" ? "no depth or not used" : why];
            }
        } else if (name.rfind("start_", 0) == 0) {
            starts[name.substr(6)] = ns;
        } else if (name.rfind("end_", 0) == 0) {
            const auto found = starts.find(name.substr(4));
            if (found != starts.end() && ns >= found->second) {
                auto& total = w.others[found->first];
                total.first += ns - found->second;
                ++total.second;
                starts.erase(found);
            }
        }
        if (Clock::now() - w.since >= std::chrono::seconds(5) && w.passes > 0) {
            Print(w);
        }
    }
    std::printf("GPU: BB_TU_TRACE=1: the trace pipe closed\n");
    std::free(line);
    std::fclose(in);
}

} // namespace

void Prepare() {
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    const char* env = std::getenv("BB_TU_TRACE");
    if (!env || env[0] != '1') {
        return;
    }
    if (const char* file = std::getenv("MESA_GPU_TRACEFILE")) {
        std::printf("GPU: BB_TU_TRACE=1: MESA_GPU_TRACEFILE is set already (%s): the trace goes "
                    "there and is not summed\n",
                    file);
        return;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) {
        std::printf("GPU: BB_TU_TRACE=1: pipe failed (%s)\n", std::strerror(errno));
        return;
    }
#ifdef F_SETPIPE_SZ
    fcntl(fds[0], F_SETPIPE_SZ, 1 << 20); // room for bursts while the reader parses
#endif
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/fd/%d", fds[1]);
    // The driver fopen()s the path; when that fails u_trace writes to stdout, the game log. Check it.
    FILE* probe = std::fopen(path, "w");
    if (!probe) {
        std::printf("GPU: BB_TU_TRACE=1: cannot open %s (%s): no trace\n", path, std::strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return;
    }
    std::fclose(probe);
    setenv("MESA_GPU_TRACEFILE", path, 1);
    setenv("MESA_GPU_TRACES", "print", 1);
    setenv("TU_GPU_TRACEPOINT", "-all,+render_pass", 0);
    std::thread(Reader, fds[0]).detach();
    std::printf("GPU: BB_TU_TRACE=1: Turnip's render pass trace (TU_GPU_TRACEPOINT=%s) is read from "
                "%s and summed every 5 s\n",
                std::getenv("TU_GPU_TRACEPOINT"), path);
    std::fflush(stdout);
}

} // namespace Vulkan::TuTrace

#endif // _WIN32
