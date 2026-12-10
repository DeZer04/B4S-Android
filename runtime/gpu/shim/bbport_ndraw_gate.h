// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-10 (round 3, docs/research/native-engine-2026-12-10.md §10): the native modes of B4S_NDRAW_NATIVE
// (1, m2, mesh: draws built from the game's objects) stay off on Arm Mali GPUs unless B4S_NDRAW_MALI=1. On a Helio
// G99 (Mali-G57 MC2, PanVK faux123 v1.1.9) `=mesh` ran 30 % slower than without it in the same build and the tester
// saw more visual errors; the Adreno phones measured were neutral or faster. Shadow and compare modes (nothing drawn
// natively) are not affected. Header-only and free of renderer types: tools/ndraw/test/test_ndraw_gate.cpp.
#pragma once

#include <cstdint>

namespace BbNdrawGate {

/// The Vulkan vendor ID of Arm (Mali GPUs, with Arm's driver or Mesa's PanVK).
inline constexpr std::uint32_t kVendorArm = 0x13B5;

/// Whether a native mode may engage: not on an Arm GPU unless `mali_override` (B4S_NDRAW_MALI=1). An unknown vendor
/// (0: no Vulkan device yet) is not held back, as before.
constexpr bool NativeAllowed(std::uint32_t vendor_id, bool mali_override) {
    return vendor_id != kVendorArm || mali_override;
}

} // namespace BbNdrawGate
