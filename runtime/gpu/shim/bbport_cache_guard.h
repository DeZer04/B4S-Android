// B4S: the shader cache's start-up guard (PipelineCache's constructor, vk_pipeline_cache.cpp). Header-only and
// free of renderer types: tools/ndraw/test/test_cache_guard.cpp runs it on a PC.
//
// The warm-up creates every cached pipeline in the driver before the game shows anything, and then the driver's own
// cache (pipeline.bin) is loaded. A cache the driver crashes on (2026-12-06, Poco X6: slot-layout pipelines of
// B4S_NDRAW_NATIVE=mesh rebuilt in the sequential layout, SIGSEGV in libvulkan_freedreno during the warm-up) made
// every later start crash the same way until the files were deleted by hand. So:
//   - Begin, before the warm-up, writes a marker file into the cache directory (the archive folder's path in it);
//   - End, once the warm-up and the driver cache load are done, removes it;
//   - a marker found by Begin means the previous start died in between (a crash, or the process killed while it
//     loaded): that archive folder and pipeline.bin are renamed to *.bad (an older *.bad is removed first: one is
//     kept for a look), and the start goes on with an empty cache, which is rebuilt as the game runs. A lost cache
//     only costs compiles; a poisoned one cost every start.
// B4S, 2026-12-10 (round 2, docs/research/native-engine-2026-12-10.md §9): a clean end of the game while it loads
// (SDL's quit event: the activity finished or is recreated; bbgpu.cpp calls CleanExit before _Exit) is not a death. A
// Helio G99 tester closed the game during the warm-up and the next start set a 50 MB cache aside ("previous start
// died"), then compiled for 8 minutes. CleanExit removes the marker, so the cache is kept, unless the loading had made
// no progress for a while (Progress: every shader module and pipeline the driver made, and the driver cache load):
// a driver call that hangs on a cache entry still sets that cache aside at the next start, as a crash does.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>

namespace BbCacheGuard {

inline constexpr const char* kMarkerName = "warmup.inprogress";

/// No progress for this long when the game ends cleanly during the loading: taken as a driver call that hangs.
inline constexpr std::uint64_t kStuckNs = 10'000'000'000ull;

inline std::uint64_t NowNs() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count());
}

/// This process's loading between Begin and End: the cache directory (empty: not loading) and the last progress.
struct Live {
    std::mutex mutex;
    std::filesystem::path cache_dir;
    std::atomic<std::uint64_t> progress_ns{0};
};
inline Live& State() {
    static Live live;
    return live;
}

/// The loading made progress (a shader module or pipeline made by the driver, the driver cache loaded). Any thread;
/// also after End (a relaxed store, ignored then).
inline void Progress(std::uint64_t now = NowNs()) {
    State().progress_ns.store(now, std::memory_order_relaxed);
}

/// `path` (a file or a folder) renamed to `path`.bad, an older .bad removed first. False when nothing was there.
/// If the rename fails, `path` is removed instead.
inline bool SetAside(const std::filesystem::path& path) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        return false;
    }
    std::filesystem::path bad = path;
    bad += ".bad";
    std::filesystem::remove_all(bad, ec);
    ec.clear();
    std::filesystem::rename(path, bad, ec);
    if (ec) {
        std::filesystem::remove_all(path, ec);
    }
    return true;
}

/// Before the warm-up. `archive`: the cache folder (or file) this start warms up from; `driver_cache`: the driver's
/// pipeline cache file. Returns true when the previous start died between Begin and End; `aside` then names what
/// was set aside. Writes the marker for this start either way.
inline bool Begin(const std::filesystem::path& cache_dir, const std::filesystem::path& archive,
                  const std::filesystem::path& driver_cache, std::string* aside = nullptr) {
    std::error_code ec;
    const std::filesystem::path marker = cache_dir / kMarkerName;
    const bool died = std::filesystem::exists(marker, ec);
    if (died) {
        // The marker names the archive the dying start used (another shader translation set has a folder of its
        // own). Only a path inside the cache directory is taken from it.
        std::string recorded;
        {
            std::ifstream file{marker};
            std::getline(file, recorded);
        }
        std::filesystem::path previous{recorded};
        if (recorded.empty() || !std::filesystem::equivalent(previous.parent_path(), cache_dir, ec) || ec) {
            previous = archive;
        }
        std::string what;
        if (SetAside(previous)) {
            what = previous.filename().string();
        }
        if (SetAside(driver_cache)) {
            what += what.empty() ? "" : ", ";
            what += driver_cache.filename().string();
        }
        if (aside) {
            *aside = what.empty() ? std::string{"nothing was there"} : what + " -> *.bad";
        }
    }
    ec.clear();
    std::filesystem::create_directories(cache_dir, ec);
    {
        std::ofstream file{marker, std::ios::trunc};
        file << archive.string() << '\n';
    }
    auto& live = State();
    std::scoped_lock lock{live.mutex};
    live.cache_dir = cache_dir;
    live.progress_ns.store(NowNs(), std::memory_order_relaxed);
    return died;
}

/// The warm-up and the driver cache load are done.
inline void End(const std::filesystem::path& cache_dir) {
    auto& live = State();
    std::scoped_lock lock{live.mutex};
    std::error_code ec;
    std::filesystem::remove(cache_dir / kMarkerName, ec);
    live.cache_dir.clear();
}

enum class Exit {
    NotLoading, ///< no loading in progress: nothing to do
    Kept,       ///< the loading was making progress: the marker is removed, the next start keeps the cache
    Stuck,      ///< no progress for `stuck_ns`: the marker stays, the next start sets the cache aside
};

/// The game ends cleanly (SDL's quit event) while the cache may be loading. `stuck_seconds` (out): how long the loading
/// had made no progress.
inline Exit CleanExit(double* stuck_seconds = nullptr, std::uint64_t stuck_ns = kStuckNs, std::uint64_t now = NowNs()) {
    auto& live = State();
    std::scoped_lock lock{live.mutex};
    if (live.cache_dir.empty()) {
        return Exit::NotLoading;
    }
    const std::uint64_t last = live.progress_ns.load(std::memory_order_relaxed);
    const std::uint64_t idle = now > last ? now - last : 0;
    if (stuck_seconds) {
        *stuck_seconds = double(idle) / 1e9;
    }
    if (idle >= stuck_ns) {
        return Exit::Stuck;
    }
    std::error_code ec;
    std::filesystem::remove(live.cache_dir / kMarkerName, ec);
    live.cache_dir.clear();
    return Exit::Kept;
}

} // namespace BbCacheGuard
