// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <mutex>
#include <vector>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Frontend {
class WindowSDL;
}

VK_DEFINE_HANDLE(VmaAllocation)

namespace Vulkan {

class Instance;
class Scheduler;

class Swapchain {
public:
    explicit Swapchain(const Instance& instance, const Frontend::WindowSDL& window);
    ~Swapchain();

    /// Creates (or recreates) the swapchain with a given size.
    void Create(u32 width, u32 height);

    /// Recreates the swapchain with a given size and current surface.
    void Recreate(u32 width, u32 height);

    /// Acquires the next image in the swapchain.
    bool AcquireNextImage();

    /// Presents the current image and move to the next one
    bool Present(u64 present_id = 0);

    /// Engine: frame generation paces its two presents itself unless FIFO does.
    vk::PresentModeKHR GetPresentMode() const {
        return present_mode;
    }

    vk::SurfaceKHR GetSurface() const {
        return surface;
    }

    vk::Image Image() const {
        return images[image_index];
    }

    vk::ImageView ImageView() const {
        return images_view[image_index];
    }

    vk::SurfaceFormatKHR GetSurfaceFormat() const {
        return surface_format;
    }

    vk::SwapchainKHR GetHandle() const {
        return swapchain;
    }

    /// engine: false while the window is minimised (0x0 surface): frames are not presented.
    /// B4S: also false once the app has a new Android surface (the next Recreate makes a new
    /// VkSurfaceKHR on it).
    bool IsPresentable() const {
#ifdef B4S_ANDROID
        if (!headless && surface_generation != CurrentSurfaceGeneration()) {
            return false;
        }
#endif
        return !zero_extent && (swapchain || headless);
    }

    u32 GetWidth() const {
        return width;
    }

    u32 GetHeight() const {
        return height;
    }

    u32 GetImageCount() const {
        return image_count;
    }

    u32 GetFrameIndex() const {
        return frame_index;
    }

    vk::Extent2D GetExtent() const {
        return extent;
    }

    [[nodiscard]] vk::Semaphore GetImageAcquiredSemaphore() const {
        return headless ? vk::Semaphore{} : image_acquired[frame_index];
    }

    [[nodiscard]] vk::Semaphore GetPresentReadySemaphore() const {
        return headless ? vk::Semaphore{} : present_ready[image_index];
    }

    bool HasHDR() const {
        return supports_hdr;
    }

    void SetHDR(bool hdr);

    bool GetHDR() const {
        return needs_hdr;
    }

private:
    /// Selects the best available swapchain image format
    void FindPresentFormat();

    /// Selects the best available present mode
    void FindPresentMode();

    /// Sets the surface properties according to device capabilities
    void SetSurfaceProperties();

    /// Destroys current swapchain resources
    void Destroy();

    /// Performs creation of image views and framebuffers from the swapchain images
    void SetupImages();

    /// Creates the image acquired and present ready semaphores
    void RefreshSemaphores();

    /// B4S: offscreen images in place of the swapchain's (no surface: B4S_HEADLESS=1).
    void CreateHeadlessImages();
    void DestroyHeadlessImages();

#ifdef B4S_ANDROID
    /// B4S: the app's surface generation (Frontend::WindowSDL::GetSurfaceGeneration).
    static u32 CurrentSurfaceGeneration();
    /// B4S: a new VkSurfaceKHR on the app's current ANativeWindow (after a pause), the old
    /// swapchain and surface destroyed first.
    /// B4S: false when the new VkSurfaceKHR could not be made or queried (`surface_lost`).
    bool RecreateSurface();
#endif

private:
    const Instance& instance;
    const Frontend::WindowSDL& window;
    vk::SwapchainKHR swapchain{};
    vk::SurfaceKHR surface{};
    vk::SurfaceFormatKHR surface_format;
    vk::Format view_format;
    vk::PresentModeKHR present_mode;
    vk::Extent2D extent;
    vk::SurfaceTransformFlagBitsKHR transform;
    vk::CompositeAlphaFlagBitsKHR composite_alpha;
    std::vector<vk::Image> images;
    std::vector<vk::ImageView> images_view;
    std::vector<vk::Semaphore> image_acquired;
    std::vector<vk::Semaphore> present_ready;
    u32 width = 0;
    u32 height = 0;
    u32 image_count = 0;
    u32 image_index = 0;
    u32 frame_index = 0;
    bool needs_recreation = true;
    bool zero_extent = false; ///< bbport: the surface was 0x0 (minimised) at the last Create
    int active_fps_limit = -1; ///< bbport: fps_limit the current present mode was chosen for
    bool needs_hdr = false;    // The game requested HDR swapchain
    bool supports_hdr = false; // SC supports HDR output
    bool headless = false;     ///< B4S: no surface, offscreen images (adb shell test)
    std::vector<VmaAllocation> headless_memory; ///< B4S: the offscreen images' memory
    u32 surface_generation = 0; ///< B4S: the app surface `surface` was made on
    /// B4S: Vulkan said the surface is lost (or it could not be made): the next Create makes a new
    /// VkSurfaceKHR even if the app's surface generation did not change.
    bool surface_lost = false;
};

} // namespace Vulkan
