// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <source_location>
#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/string_literal.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_breadcrumbs.h"

namespace Frontend {
enum class WindowSystemType : u8;
class WindowSDL;
} // namespace Frontend

namespace Vulkan {

constexpr u32 TargetVulkanApiVersion = VK_API_VERSION_1_3;

vk::SurfaceKHR CreateSurface(vk::Instance instance, const Frontend::WindowSDL& emu_window);

vk::UniqueInstance CreateInstance(Frontend::WindowSystemType window_type, bool enable_validation,
                                  bool enable_crash_diagnostic);

vk::UniqueDebugUtilsMessengerEXT CreateDebugCallback(vk::Instance instance);

template <typename T>
concept VulkanHandleType = vk::isVulkanHandleType<T>::value;

template <VulkanHandleType HandleType>
void SetObjectName(vk::Device device, const HandleType& handle, std::string_view debug_name) {
    const vk::DebugUtilsObjectNameInfoEXT name_info = {
        .objectType = HandleType::objectType,
        .objectHandle = reinterpret_cast<u64>(static_cast<typename HandleType::NativeType>(handle)),
        .pObjectName = debug_name.data(),
    };
    auto result = device.setDebugUtilsObjectNameEXT(name_info);
    if (result != vk::Result::eSuccess) {
        LOG_DEBUG(Render_Vulkan, "Could not set object debug name: {}", vk::to_string(result));
    }
}

template <VulkanHandleType HandleType, typename... Args>
void SetObjectName(vk::Device device, const HandleType& handle, const char* format,
                   const Args&... args) {
    const std::string debug_name = fmt::vformat(format, fmt::make_format_args(args...));
    SetObjectName(device, handle, debug_name);
}

/// B4S, 2026-12-02: where a failed Check was called from ("file:line function"): a tester's log only
/// said "vk_platform.h:73 Check ... ErrorOutOfHostMemory" (the Qualcomm driver on an Adreno 830).
inline std::string CheckSite(const std::source_location& loc) {
    const char* file = loc.file_name();
    const char* slash = std::strrchr(file, '/');
    return fmt::format("{}:{} {}", slash ? slash + 1 : file, loc.line(), loc.function_name());
}

template <StringLiteral msg = "">
static void Check(vk::Result r, std::source_location loc = std::source_location::current()) {
    if (r == vk::Result::eErrorDeviceLost) {
        Breadcrumbs::ReportDeviceLost("a Vulkan call");
    }
    if constexpr (msg.len <= 1) {
        ASSERT_MSG(r == vk::Result::eSuccess, "vk::Result={} at {}", vk::to_string(r), CheckSite(loc));
    } else {
        ASSERT_MSG(r == vk::Result::eSuccess, "Failed to {}: vk::Result={} at {}", msg.value,
                   vk::to_string(r), CheckSite(loc));
    }
}

template <StringLiteral msg = "", typename T>
static T Check(vk::ResultValue<T> r, std::source_location loc = std::source_location::current()) {
    if (r.result == vk::Result::eErrorDeviceLost) {
        Breadcrumbs::ReportDeviceLost("a Vulkan call");
    }
    if constexpr (msg.len <= 1) {
        ASSERT_MSG(r.result == vk::Result::eSuccess, "vk::Result={} at {}", vk::to_string(r.result),
                   CheckSite(loc));
    } else {
        ASSERT_MSG(r.result == vk::Result::eSuccess, "Failed to {}: vk::Result={} at {}", msg.value,
                   vk::to_string(r.result), CheckSite(loc));
    }
    return std::move(r.value);
}

} // namespace Vulkan
