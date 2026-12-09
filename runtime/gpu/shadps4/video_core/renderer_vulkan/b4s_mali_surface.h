// B4S, 2026-12-09 (docs/research/mali-0x88-native-surface-2026-12-09.md): the swapchain size on a Mali.
//
// JimVulkan's PanVK r10 lost the device with kbase exception 0x88 (GPU_SHAREABILITY_FAULT, an atomic access, no
// address space named, so every GPU context in the process was killed) in every session that let the surface take
// the screen's own size ("Resolusi layar HP"): 6 of 6 sessions on three MediaTek Malis (G615, G720, G925), after
// 0.1 to 2.9 minutes. With a fixed surface of 1080 lines or fewer the same driver ran 42 sessions, 382 minutes,
// without one (the POCO X7 Pro: 17 minutes of battle at 1080p, same build and settings otherwise). The mechanism in
// the driver is not known (suspected: the imported swapchain buffers at the screen's unaligned size).
//
// The app gives the surface a fixed size on a Mali (GameActivity.applyDisplayResolution). This is the renderer's
// backstop for a surface that still comes at more than 1080 lines: the swapchain gets at most 1080 lines and a
// width that is a multiple of 16, of the window's shape; Android's swapchain scales it to the window as it does for
// a fixed-size surface. Sizes of 1080 lines or fewer stay as they are (the game-size surfaces, 720p, 1080p).
// B4S_MALI_SURFACE: "auto" (default) = that on an Arm GPU (Vulkan vendor 0x13B5); "native" (off, 0) = the
// window's size as before, for the A/B.
#pragma once

#include <cstdlib>
#include <cstring>

#include "common/types.h"

namespace B4sMaliSurface {

/// Arm's Vulkan vendor ID (Mali GPUs, with Arm's driver or Mesa's PanVK).
constexpr u32 kVendorArm = 0x13B5;
/// The most lines a Mali's swapchain gets with the guard on.
constexpr u32 kMaxLines = 1080;

enum class Mode : u8 { Auto, Native };

/// B4S_MALI_SURFACE: "native", "off", "0" or "mati" = Native; anything else, or unset = Auto.
inline Mode ModeFromValue(const char* value) {
    if (value && (!std::strcmp(value, "native") || !std::strcmp(value, "off") || !std::strcmp(value, "0") ||
                  !std::strcmp(value, "mati"))) {
        return Mode::Native;
    }
    return Mode::Auto;
}

inline Mode ModeFromEnv() {
    return ModeFromValue(std::getenv("B4S_MALI_SURFACE"));
}

struct Extent {
    u32 width;
    u32 height;
};

/// The swapchain extent for a surface of `width` x `height` (pure: the host test). Unchanged unless the mode is Auto,
/// the GPU is Arm's and the short side has more than kMaxLines; then the short side becomes kMaxLines and the long
/// side keeps the shape, rounded to the nearest multiple of 16 (never 0).
constexpr Extent Fit(u32 width, u32 height, u32 vendor_id, Mode mode) {
    if (mode != Mode::Auto || vendor_id != kVendorArm || width == 0 || height == 0) {
        return {width, height};
    }
    const bool landscape = width >= height;
    const u64 long_side = landscape ? width : height;
    const u64 short_side = landscape ? height : width;
    if (short_side <= kMaxLines) {
        return {width, height};
    }
    u64 fitted = (long_side * kMaxLines + short_side / 2) / short_side; // the same shape, rounded
    fitted = (fitted + 8) / 16 * 16;
    if (fitted < 16) {
        fitted = 16;
    }
    const u32 fitted_long = static_cast<u32>(fitted);
    return landscape ? Extent{fitted_long, kMaxLines} : Extent{kMaxLines, fitted_long};
}

} // namespace B4sMaliSurface
