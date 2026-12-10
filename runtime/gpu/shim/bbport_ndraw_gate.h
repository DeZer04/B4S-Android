// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-10 (round 3, docs/research/native-engine-2026-12-10.md §10): the native modes of B4S_NDRAW_NATIVE
// (1, m2, mesh: draws built from the game's objects) stay off on Arm Mali GPUs unless B4S_NDRAW_MALI=1. On a Helio
// G99 (Mali-G57 MC2, PanVK faux123 v1.1.9) `=mesh` ran 30 % slower than without it in the same build and the tester
// saw more visual errors; the Adreno phones measured were neutral or faster.
// Round 4 (§11): they also stay off where the draw-preparation workers are off (BB_PREP_WORKERS=0: the light presets
// and phones with two fast cores), unless B4S_NDRAW_NO_WORKERS=1. Without the workers every native draw takes the
// slowest path (no prepared or identity draw): on a POCO X3 NFC (Adreno 618, two fast cores) `=mesh` gave 17.2 against
// 20.0 fps and a heavier GPU command thread, on an Adreno, so the rule is not about the GPU.
// Shadow and compare modes (nothing drawn natively) are not affected. Header-only and free of renderer types:
// tools/ndraw/test/test_ndraw_gate.cpp.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace BbNdrawGate {

/// The Vulkan vendor ID of Arm (Mali GPUs, with Arm's driver or Mesa's PanVK).
inline constexpr std::uint32_t kVendorArm = 0x13B5;

/// Whether a native mode may engage on this GPU: not on an Arm GPU unless `mali_override` (B4S_NDRAW_MALI=1). An
/// unknown vendor (0: no Vulkan device yet) is not held back, as before.
constexpr bool NativeAllowed(std::uint32_t vendor_id, bool mali_override) {
    return vendor_id != kVendorArm || mali_override;
}

/// The draw-preparation workers DrawPreparation starts (vk_draw_prep.cpp DefaultWorkerCount uses this, so the two
/// never disagree): BB_PREP_WORKERS when set (0-16), else half the hardware threads (1-8).
inline unsigned PrepWorkers(const char* env, unsigned hardware_threads) {
    if (env) {
        return static_cast<unsigned>(std::clamp(std::atoi(env), 0, 16));
    }
    return std::clamp<unsigned>(hardware_threads / 2, 1, 8);
}

/// Why a native mode stays off, if it does.
enum class Gate {
    Allowed,
    Mali,      ///< an Arm Mali GPU, no B4S_NDRAW_MALI=1
    NoWorkers, ///< no draw-preparation workers, no B4S_NDRAW_NO_WORKERS=1
};

/// The whole rule: the Mali gate first (its own reason), then the workers.
constexpr Gate Check(std::uint32_t vendor_id, bool mali_override, unsigned prep_workers, bool no_workers_override) {
    if (!NativeAllowed(vendor_id, mali_override)) {
        return Gate::Mali;
    }
    if (prep_workers == 0 && !no_workers_override) {
        return Gate::NoWorkers;
    }
    return Gate::Allowed;
}

} // namespace BbNdrawGate
