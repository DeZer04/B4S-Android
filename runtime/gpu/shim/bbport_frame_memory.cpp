// B4S BB_EARLY_LABEL: the game's rotating per-frame memory and the counts (bbport_frame_memory.h).
//
// Guest layout (Sengoku Basara 4 Sumeragi v1.02, image offsets; docs/research/ndraw-native-feasibility.md
// §11.4 and §12, verified in the disassembly):
//   [image + 0x1521d10] sRender* (MT singleton instance pointer; the render threads read it there)
//   sRender +0x678a0/+0x678a8/+0x678b0: cDraw's per-frame blocks, the one of frame number % 3 (bump
//     allocator 0xdc2100), u32 size at +0x678bc (lowered by 128 KB while sRender::render runs)
//   sRender +0x10678e0/e8/f0: nDraw::VertexBuffer*, +0x10678f8/+0x1067900/+0x1067908: nDraw::IndexBuffer*
//     (GPU address at +0x20, u32 size at +0x18), mapped for frame number % 3 by the frame begin 0xdbfb90 and
//     unmapped in present (0xdbfdf0) after the label wait
//   sRender +0x6789c: the frame number, incremented by the frame begin 0xdbfb90 (main thread), before the
//     frame's allocations
//   sRender +0x11008c8: the frame label's address (EVENT_WRITE_EOP from the frame end 0xdbf800, the frame
//     number; the main thread spins on it in 0xdbec30 before it submits the next frame); the two other
//     end-of-pipe writes per frame are GPU timestamps (+0x11008d8, +0x11008e0), read after the label
// Not rotating by three: the command buffers (the GfxContexts at sRender +0x1081960 + buffer·0x3f7a0
// alternate by frame parity: depth 2) and everything else (textures, buffers updated in place).
// The slot of frame N: blocks[N % 3], VBs[N % 3], IBs[N % 3] (the allocators 0xdc2100/0xdc2140/0xdc2170 and
// the frame begin's mapping use frame number % 3). sRender::render 0xdc2590 resets the three allocators'
// offsets at its start and builds the frame's lists and dynamic vertices there, after the frame begin.
// The command buffer of frame N's lists is built in the next iteration (the frame begin 0xdbfb90 increments
// the frame number, then wakes the render threads at +0xd8), so its label carries N+1 (bbport_frame_memory.h).
#include "bbport_frame_memory.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
extern "C" __attribute__((weak)) std::uintptr_t runtime_probe_image(std::uint64_t* size); // b4s/loader.c
#endif

namespace BbFrameMemory {
namespace {

constexpr std::uint64_t SRenderSlot = 0x1521d10;
constexpr std::uint64_t CDrawBlocks = 0x678a0, CDrawBlockSize = 0x678bc;
constexpr std::uint64_t VertexBuffers = 0x10678e0, IndexBuffers = 0x10678f8;
constexpr std::uint64_t PerFrame3 = 0x11008a0; // 3 more per-frame pointers (frame % 3), size unknown: reported only
constexpr std::uint64_t FrameLabel = 0x11008c8;

struct Region {
    std::atomic<std::uint64_t> lo{0}, hi{0};
};
Region regions[9]; // 3 cDraw blocks, 3 dynamic VBs, 3 dynamic IBs
std::atomic<std::uint64_t> frame_label{0};
std::atomic<std::int64_t> last_label{-1}; // L: the last frame label's value (the next command buffer reads slot L % 3)
std::atomic<std::uint32_t> flips;          // Refresh() calls (one per flip decoded)
std::uint32_t block_size; // the largest cDraw block size seen (GPU command thread)
bool reported;

template <typename T>
T Read(std::uint64_t address) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(address), sizeof v);
    return v;
}

// Counts for the report (the GPU command thread writes, the presenter reads).
std::atomic<std::uint64_t> sources[NumClasses], source_bytes[NumClasses];
std::atomic<std::uint64_t> labels[3], skipped_copies, other_writes, other_early;
std::atomic<std::uint64_t> snapshots, snapshot_bytes, snapshot_ticks;
// Rotating sources by slot relative to L: 0 the lists' own slot, 1 the next one (deferrable), 2 the other one.
std::atomic<std::uint64_t> slot_sources[3][NumClasses], slot_bytes[3][NumClasses];
std::atomic<std::uint64_t> checked, changed[NumClasses], change_logs;
// The largest fixed sources by MiB: a small direct-mapped table, replaced each window.
struct Granule {
    std::uint64_t mib = 0, bytes = 0;
};
std::mutex granules_mutex;
Granule granules[64];
std::uint64_t unlisted_bytes;

} // namespace

Mode GetMode() {
    static const Mode mode = [] {
        const char* env = std::getenv("BB_EARLY_LABEL");
        if (!env || !*env || env[0] == '0') {
            return Mode::Off;
        }
        const Mode m = std::strcmp(env, "stats") == 0    ? Mode::Stats
                       : std::strcmp(env, "strict") == 0 ? Mode::Strict
                                                         : Mode::Early;
        std::printf("GPU: end-of-pipe labels %s (BB_EARLY_LABEL=%s): copies of guest memory the game rewrites "
                    "only every third frame need not be done before the frame's label\n",
                    m == Mode::Early    ? "early, other memory snapshotted at decode"
                    : m == Mode::Strict ? "early while only such copies are pending"
                                        : "classified, waiting as before",
                    env);
        return m;
    }();
    return mode;
}

void Refresh() {
    flips.fetch_add(1, std::memory_order_relaxed);
#ifndef _WIN32
    if (!runtime_probe_image) {
        return;
    }
    std::uint64_t image_size = 0;
    const std::uint64_t image = runtime_probe_image(&image_size);
    if (!image || image_size <= SRenderSlot) {
        return;
    }
    const std::uint64_t srender = Read<std::uint64_t>(image + SRenderSlot);
    if (!srender || (srender & 7)) {
        return; // not created yet
    }
    frame_label.store(Read<std::uint64_t>(srender + FrameLabel), std::memory_order_relaxed);
    block_size = std::max(block_size, Read<std::uint32_t>(srender + CDrawBlockSize));
    for (int k = 0; k < 3; ++k) {
        const std::uint64_t block = Read<std::uint64_t>(srender + CDrawBlocks + 8 * k);
        regions[k].lo.store(block, std::memory_order_relaxed);
        regions[k].hi.store(block ? block + block_size : 0, std::memory_order_relaxed);
        for (int kind = 0; kind < 2; ++kind) {
            const std::uint64_t buffer = Read<std::uint64_t>(srender + (kind ? IndexBuffers : VertexBuffers) + 8 * k);
            const std::uint64_t address = buffer ? Read<std::uint64_t>(buffer + 0x20) : 0;
            const std::uint32_t size = buffer ? Read<std::uint32_t>(buffer + 0x18) : 0;
            Region& r = regions[3 + 3 * kind + k];
            r.lo.store(address, std::memory_order_relaxed);
            r.hi.store(address && size ? address + size : 0, std::memory_order_relaxed);
        }
    }
    if (!reported && regions[0].lo.load(std::memory_order_relaxed) && regions[3].lo.load(std::memory_order_relaxed)) {
        reported = true;
        std::string line = "GPU: BB_EARLY_LABEL: the game's memory that rotates every third frame:";
        static const char* const names[3] = {" cDraw blocks", "; dynamic VBs", "; dynamic IBs"};
        for (int i = 0; i < 9; ++i) {
            if (i % 3 == 0) {
                line += names[i / 3];
            }
            const std::uint64_t lo = regions[i].lo.load(std::memory_order_relaxed);
            char item[64];
            std::snprintf(item, sizeof item, " %#llx+%#llx", static_cast<unsigned long long>(lo),
                          static_cast<unsigned long long>(regions[i].hi.load(std::memory_order_relaxed) - lo));
            line += item;
        }
        line += "; sRender +0x11008a0 (per frame % 3, not used):";
        for (int k = 0; k < 3; ++k) {
            char item[32];
            std::snprintf(item, sizeof item, " %#llx",
                          static_cast<unsigned long long>(Read<std::uint64_t>(srender + PerFrame3 + 8 * k)));
            line += item;
        }
        std::printf("%s\n", line.c_str());
    }
#endif
}

bool IsFrameLabel(std::uint64_t address) {
    const std::uint64_t label = frame_label.load(std::memory_order_relaxed);
    return !label || address == label;
}

void NoteFrameLabel(std::uint64_t address, std::uint64_t value) {
    const std::uint64_t label = frame_label.load(std::memory_order_relaxed);
    if (label && address == label) {
        last_label.store(static_cast<std::int64_t>(value & 0xffffffffu), std::memory_order_relaxed);
    }
}

namespace {
// The region [address, address + size) lies in (0..8: cDraw blocks, VBs, IBs, each by slot), or -1.
int RegionOf(std::uint64_t address, std::uint64_t size) {
    for (int i = 0; i < 9; ++i) {
        const std::uint64_t lo = regions[i].lo.load(std::memory_order_relaxed);
        const std::uint64_t hi = regions[i].hi.load(std::memory_order_relaxed);
        if (lo && address >= lo && address + size <= hi) {
            return i;
        }
    }
    return -1;
}
} // namespace

Class Classify(std::uint64_t address, std::uint64_t size, bool count) {
    const int i = RegionOf(address, size);
    if (i < 0) {
        return Fixed;
    }
    const auto cls = static_cast<Class>(1 + i / 3);
    // The command buffer decoded now reads the lists of frame L (slot L % 3), which render(L+3) rewrites right
    // after this command buffer's own label; only slot (L + 1) % 3 is rewritten after a later label.
    const std::int64_t label = last_label.load(std::memory_order_relaxed);
    if (label < 0) {
        return Fixed;
    }
    const int relative = static_cast<int>((i % 3 - label % 3 + 3) % 3);
    if (count) {
        slot_sources[relative][cls].fetch_add(1, std::memory_order_relaxed);
        slot_bytes[relative][cls].fetch_add(size, std::memory_order_relaxed);
    }
    return relative == 1 ? cls : Fixed;
}

void NoteSource(Class cls, std::uint64_t address, std::uint64_t size) {
    sources[cls].fetch_add(1, std::memory_order_relaxed);
    source_bytes[cls].fetch_add(size, std::memory_order_relaxed);
    if (cls != Fixed) {
        return;
    }
    const std::uint64_t mib = address >> 20;
    std::scoped_lock lk{granules_mutex};
    Granule& g = granules[(mib * 0x9E3779B97F4A7C15ull) >> 58];
    if (g.mib == mib || g.bytes == 0) {
        g.mib = mib;
        g.bytes += size;
    } else {
        unlisted_bytes += size;
    }
}

void NoteLabel(Label kind, std::uint64_t skipped, bool is_frame_label) {
    if (!is_frame_label) {
        other_writes.fetch_add(1, std::memory_order_relaxed);
        other_early.fetch_add(kind == Label::Early, std::memory_order_relaxed);
        return;
    }
    labels[static_cast<int>(kind)].fetch_add(1, std::memory_order_relaxed);
    skipped_copies.fetch_add(skipped, std::memory_order_relaxed);
}

void NoteSnapshot(std::uint64_t bytes, std::uint64_t ticks) {
    snapshots.fetch_add(1, std::memory_order_relaxed);
    snapshot_bytes.fetch_add(bytes, std::memory_order_relaxed);
    snapshot_ticks.fetch_add(ticks, std::memory_order_relaxed);
}

std::uint64_t Ticks() {
#if defined(__aarch64__)
    std::uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
#endif
}

bool Checking() {
    static const bool on = [] {
        const char* env = std::getenv("BB_EARLY_LABEL_CHECK");
        const bool enabled = env && env[0] == '1' && Classifying();
        if (enabled) {
            std::printf("GPU: BB_EARLY_LABEL_CHECK=1: every deferred copy of rotating memory is hashed when queued "
                        "and when it runs (diagnostic)\n");
        }
        return enabled;
    }();
    return on;
}

namespace {
// A fast 64-bit hash of guest memory (4 lanes of multiply-xorshift, 32 bytes a step).
std::uint64_t Hash(std::uint64_t address, std::uint64_t size) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(address);
    std::uint64_t h[4] = {0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, size};
    std::uint64_t n = size;
    for (; n >= 32; n -= 32, p += 32) {
        for (int k = 0; k < 4; ++k) {
            std::uint64_t v;
            std::memcpy(&v, p + 8 * k, 8);
            h[k] = (h[k] ^ v) * 0xFF51AFD7ED558CCDull;
            h[k] ^= h[k] >> 29;
        }
    }
    std::uint64_t tail[4] = {};
    std::memcpy(tail, p, n);
    std::uint64_t r = 0;
    for (int k = 0; k < 4; ++k) {
        r = (r ^ h[k] ^ tail[k]) * 0xC4CEB9FE1A85EC53ull;
        r ^= r >> 31;
    }
    return r;
}
} // namespace

Check CheckDefer(std::uint64_t address, std::uint64_t size) {
    return {Hash(address, size), flips.load(std::memory_order_relaxed), last_label.load(std::memory_order_relaxed)};
}

void CheckRun(const Check& check, std::uint64_t address, std::uint64_t size) {
    checked.fetch_add(1, std::memory_order_relaxed);
    if (Hash(address, size) == check.hash) {
        return;
    }
    const int i = RegionOf(address, size);
    const int cls = i < 0 ? Fixed : 1 + i / 3;
    changed[cls].fetch_add(1, std::memory_order_relaxed);
    if (change_logs.fetch_add(1, std::memory_order_relaxed) >= 40) {
        return;
    }
    static const char* const names[NumClasses] = {"fixed", "cDraw block", "dynamic VB", "dynamic IB"};
    const std::uint64_t base = i < 0 ? 0 : regions[i].lo.load(std::memory_order_relaxed);
    std::printf("GPU: BB_EARLY_LABEL_CHECK: a deferred copy's source changed before it ran: %#llx+%#llx (%s, slot %d "
                "+%#llx), queued after label %lld (slot %lld deferrable), ran %u flips later, now after label "
                "%lld\n",
                static_cast<unsigned long long>(address), static_cast<unsigned long long>(size), names[cls],
                i < 0 ? -1 : i % 3, static_cast<unsigned long long>(address - base),
                static_cast<long long>(check.label), static_cast<long long>(check.label < 0 ? -1 : (check.label + 1) % 3),
                flips.load(std::memory_order_relaxed) - check.flips,
                static_cast<long long>(last_label.load(std::memory_order_relaxed)));
}

namespace {
double TicksPerMs() {
#if defined(__aarch64__)
    std::uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f / 1000.0;
#else
    return 1e6;
#endif
}
} // namespace

void Report(double frames, double seconds) {
    if (frames <= 0) {
        return;
    }
    const std::uint64_t taken = snapshots.exchange(0);
    const std::uint64_t taken_bytes = snapshot_bytes.exchange(0), taken_ticks = snapshot_ticks.exchange(0);
    char snapshots_text[128] = "";
    if (taken) {
        std::snprintf(snapshots_text, sizeof snapshots_text,
                      "%.0f/frame (%.0f KB, %.2f ms/frame on the GPU command thread)", taken / frames,
                      taken_bytes / frames / 1024.0, taken_ticks / TicksPerMs() / frames);
    }
    if (!Classifying()) {
        if (taken) {
            std::printf("Decode-time snapshots (BB_DECODE_COPIES): %s\n", snapshots_text);
        }
        return;
    }
    const double clean = labels[0].exchange(0) / frames, early = labels[1].exchange(0) / frames,
                 waited = labels[2].exchange(0) / frames;
    const double skipped = skipped_copies.exchange(0) / frames;
    const double others = other_writes.exchange(0) / frames, others_early = other_early.exchange(0) / frames;
    double count[NumClasses], kb[NumClasses];
    for (int c = 0; c < NumClasses; ++c) {
        count[c] = sources[c].exchange(0) / frames;
        kb[c] = source_bytes[c].exchange(0) / frames / 1024.0;
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> top;
    std::uint64_t unlisted;
    {
        std::scoped_lock lk{granules_mutex};
        for (Granule& g : granules) {
            if (g.bytes) {
                top.emplace_back(g.bytes, g.mib);
            }
            g = {};
        }
        unlisted = std::exchange(unlisted_bytes, 0);
    }
    std::sort(top.rbegin(), top.rend());
    std::string fixed;
    for (std::size_t i = 0; i < top.size() && i < 6; ++i) {
        char item[64];
        std::snprintf(item, sizeof item, "%s%#llx %.0f KB", i ? ", " : "", static_cast<unsigned long long>(top[i].second << 20),
                      top[i].first / frames / 1024.0);
        fixed += item;
    }
    const char* const verb = GetMode() == Mode::Stats ? "would be early" : "early";
    std::string slots;
    static const char* const slot_names[3] = {"the lists' own (L % 3, taken at decode)", "the next ((L + 1) % 3, deferred)",
                                              "the other ((L + 2) % 3, taken at decode)"};
    for (int r = 0; r < 3; ++r) {
        char item[200];
        double n[NumClasses], kbs[NumClasses];
        for (int c = 1; c < NumClasses; ++c) {
            n[c] = slot_sources[r][c].exchange(0) / frames;
            kbs[c] = slot_bytes[r][c].exchange(0) / frames / 1024.0;
        }
        std::snprintf(item, sizeof item, "%s%s: cDraw %.0f (%.0f KB), VB %.0f (%.0f KB), IB %.0f (%.0f KB)", r ? "; " : "",
                      slot_names[r], n[CDrawFrame], kbs[CDrawFrame], n[DynamicVertices], kbs[DynamicVertices],
                      n[DynamicIndices], kbs[DynamicIndices]);
        slots += item;
    }
    char check_text[192] = "";
    if (Checking()) {
        std::snprintf(check_text, sizeof check_text,
                      "; BB_EARLY_LABEL_CHECK: %.0f deferred copies/frame checked, sources changed before the copy: "
                      "cDraw %llu, VB %llu, IB %llu, other %llu",
                      checked.exchange(0) / frames, static_cast<unsigned long long>(changed[CDrawFrame].exchange(0)),
                      static_cast<unsigned long long>(changed[DynamicVertices].exchange(0)),
                      static_cast<unsigned long long>(changed[DynamicIndices].exchange(0)),
                      static_cast<unsigned long long>(changed[Fixed].exchange(0)));
    }
    std::printf("Early labels (BB_EARLY_LABEL=%s): %.2f frame labels/frame: %.2f %s (%.0f pending copies skipped/frame), "
                "%.2f waited (a copy from other memory pending), %.2f with nothing pending; other end-of-pipe writes "
                "%.1f/frame (%.1f %s); deferred copy sources/frame: cDraw blocks %.0f (%.0f KB), dynamic VBs %.0f "
                "(%.0f KB), dynamic IBs %.0f (%.0f KB), other %.0f (%.0f KB; by MiB: %s%s); rotating sources/frame by "
                "slot (L = the last label): %s%s%s%s\n",
                GetMode() == Mode::Early ? "1" : GetMode() == Mode::Strict ? "strict" : "stats", clean + early + waited,
                early, verb, skipped, waited, clean, others, others_early, verb, count[CDrawFrame],
                kb[CDrawFrame], count[DynamicVertices], kb[DynamicVertices], count[DynamicIndices], kb[DynamicIndices],
                count[Fixed], kb[Fixed], fixed.empty() ? "-" : fixed.c_str(), unlisted ? ", more unlisted" : "",
                slots.c_str(), taken ? "; decode-time snapshots " : "",
                snapshots_text, check_text);
    (void)seconds;
}

} // namespace BbFrameMemory
