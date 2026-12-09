// B4S FRAMEGEN (docs/research/frame-generation.md): optional frame generation at present time, for phones whose
// GPU has headroom at the game's 30 fps (e.g. Snapdragon 8 Elite): the frames in between are interpolated and
// shown evenly between the real ones (~60 fps on screen from 30).
//
// The interpolation is Bloodframe (libbloodframe.so, MIT: Lossless Scaling Frame Generation 3.1 on Vulkan, after
// lsfg-vk by PancakeTAS via GameNative's Android fork), dlopen()ed only when B4S_FRAMEGEN=1 and the player's own
// Lossless.dll is there (B4S_FRAMEGEN_DLL; the launcher imports it): the library reads the shaders from that dll
// at run time. Neither the dll nor its shaders are part of this project.
//
// How it hooks in (vk_swapchain.cpp): each real frame, after the presenter rendered it into its swapchain image,
// is copied into an AHardwareBuffer the library reads (its own VkDevice on the same GPU and driver); the library
// returns the generated frames in AHardwareBuffers with sync files. They are copied into swapchain images of
// their own and presented first, then the real frame.
//
// Pacing: FIFO (forced while this is on), which shows one queued image per refresh in queue order and drops none,
// with automatic timestamps (no desiredPresentTime: Android's BufferQueue drops a queued frame whose successor is
// already due, and its WSI leaves an explicit timestamp on the window). Display refresh aware: when the real
// frames' period is a whole number of refreshes, each frame is presented for an equal share of them (30 fps at
// 60 Hz: real + 1 generated, one refresh each; at 120 Hz: the same, two refreshes each; at 90 Hz: real + 2
// generated). VK_GOOGLE_display_timing's reports of what was shown keep the queue short when the game runs a
// little faster than the panel. Nothing here runs, and the library is not loaded, when frame generation is off.
//
// Environment (env.txt can set them all):
//   B4S_FRAMEGEN=1           on (the launcher: Pengaturan > Grafis > Frame generation)
//   B4S_FRAMEGEN_DLL=<path>  the Lossless.dll (default: $B4S_PRIVATE_DIR/framegen/Lossless.dll)
//   B4S_FRAMEGEN_LIB=<path>  libbloodframe.so (default: the one in the APK)
//   B4S_FRAMEGEN_FPS=60      the output rate aimed at; B4S_FRAMEGEN_MULT=2|3|4 fixes the multiplier instead
//   B4S_FRAMEGEN_FLOW=0.25..1 the flow scale (default by size: 1 up to 720 lines, 0.5 above)
//   B4S_FRAMEGEN_QUALITY=1   LSFG's quality model (default: the performance model)
//   B4S_FRAMEGEN_FP16=0      the dll's full-precision shaders (default: half precision where the GPU has it)
// Log: "B4S framegen:" lines; every 5 s one with the real and generated frames per second and the cost.
// Overlays (B4S, 2026-12-09): the same counts as running totals, extern "C" b4s_framegen_totals
// (b4s/b4s_fg_readout.h): the corner FPS counter and the performance bar show "30/60 FPS" and "FG x2".
#pragma once

#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace B4sFramegen {

/// B4S_FRAMEGEN=1, the Lossless.dll present and libbloodframe.so loaded (done once, on the first call). Asked
/// before the device exists (its extensions), by the swapchain (FIFO, extra images) and per present.
bool Wanted();

/// vk_instance.cpp: whether the device got the interop extensions (AHardwareBuffer import, sync files).
void SetDeviceSupport(bool ahb_import, bool sync_fd);

/// Extra swapchain images frame generation needs (one real frame's extra presents queued at once), 0 when off.
uint32_t ExtraImages();

struct Host {
    PFN_vkGetInstanceProcAddr get_instance_proc_addr; ///< the renderer's (the driver the process loaded)
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    VkQueue queue;          ///< the present queue; the caller holds its lock in BeforePresent
    uint32_t queue_family;
};

struct Chain {
    VkSwapchainKHR swapchain;
    const VkImage* images;
    uint32_t image_count;
    VkFormat format;
    VkExtent2D extent;
    bool display_timing; ///< VK_GOOGLE_display_timing is enabled
};

/// After the swapchain was (re)created. A new extent rebuilds the frame generation context (on a thread of
/// its own: the shaders compile there); the same extent keeps it (BB_PRESENT_SUBOPTIMAL=recreate makes a new
/// swapchain on every present).
void OnSwapchain(const Host& host, const Chain& chain);

/// Before the swapchain and its images go (the device is idle).
void OnSwapchainDestroyed();

/// The swapchain itself goes (the device is idle): everything released, the library's runtime ended.
void Shutdown();

struct RealPresent {
    VkSemaphore wait;    ///< what the real frame's present waits for (in place of the image's own semaphore)
    uint64_t desired_ns; ///< its desiredPresentTime: 0 (automatic, see Pacing above)
    uint32_t present_id; ///< its presentID (VkPresentTimeGOOGLE, with desiredPresentTime 0), 0: none
};

/// Swapchain::Present, before the real frame's vkQueuePresentKHR (under the present queue's lock): `rendered`
/// is the semaphore the frame's rendering into images[image_index] signals, `frame_cap` the cap in force
/// (bbgpu_frame_cap, 0: none). When frame generation takes the frame it copies it to the library, presents the
/// generated frames (and the repeats) and returns true with what the real present waits for.
/// False: not taken (off, still building, nothing to generate at this rate); the caller presents as usual.
bool BeforePresent(uint32_t image_index, VkSemaphore rendered, uint32_t frame_cap, RealPresent* out);

} // namespace B4sFramegen
