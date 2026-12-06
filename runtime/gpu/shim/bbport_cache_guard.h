// B4S: the shader cache's start-up guard (PipelineCache's constructor, vk_pipeline_cache.cpp). Header-only and
// free of renderer types: tools/ndraw/test/test_cache_guard.cpp runs it on a PC.
//
// The warm-up creates every cached pipeline in the driver before the game shows anything, and then the driver's own
// cache (pipeline.bin) is loaded. A cache the driver crashes on (2026-12-06, Poco X6: slot-layout pipelines of
// B4S_NDRAW_NATIVE=mesh rebuilt in the sequential layout, SIGSEGV in libvulkan_freedreno during the warm-up) made
// every later start crash the same way until the files were deleted by hand. So:
//   - Begin, before the warm-up, writes a marker file into the cache directory (the archive folder's path in it);
//   - End, once the warm-up and the driver cache load are done, removes it;
//   - a marker found by Begin means the previous start died in between (a crash, or the player closing the app
//     while it loaded): that archive folder and pipeline.bin are renamed to *.bad (an older *.bad is removed
//     first: one is kept for a look), and the start goes on with an empty cache, which is rebuilt as the game
//     runs. A lost cache only costs compiles; a poisoned one cost every start.
#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace BbCacheGuard {

inline constexpr const char* kMarkerName = "warmup.inprogress";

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
    std::ofstream file{marker, std::ios::trunc};
    file << archive.string() << '\n';
    return died;
}

/// The warm-up and the driver cache load are done.
inline void End(const std::filesystem::path& cache_dir) {
    std::error_code ec;
    std::filesystem::remove(cache_dir / kMarkerName, ec);
}

} // namespace BbCacheGuard
