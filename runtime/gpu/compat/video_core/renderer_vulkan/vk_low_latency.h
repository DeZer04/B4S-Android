// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: stand-in for the PC port's low-latency module (NVIDIA Reflex through
// VK_NV_low_latency2, AMD Anti-Lag 2), whose source is not in the published repository.
// Neither exists on Android GPUs: nothing is wanted and every hook does nothing.
#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
}

namespace Vulkan::LowLatency {

inline bool Wanted(u32 /*vendor_id*/) {
    return false;
}
inline void Init(const Instance& /*instance*/) {}
inline const void* SwapchainCreateNext() {
    return nullptr;
}
inline void OnSwapchain(vk::SwapchainKHR /*swapchain*/) {}
inline void WatchGpu(u64 /*latency_id*/, vk::Semaphore /*semaphore*/, u64 /*tick*/) {}
inline void PresentStart(u64 /*latency_id*/) {}
inline void PresentEnd(u64 /*latency_id*/) {}
inline void FrameSubmitted() {}

} // namespace Vulkan::LowLatency
