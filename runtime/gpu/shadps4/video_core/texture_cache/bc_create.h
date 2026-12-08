// SPDX-FileCopyrightText: Copyright 2026 B4S-Android
// SPDX-License-Identifier: GPL-2.0-or-later
//
// B4S, 2026-12-09 (B4S_XCLIPSE_BC, docs/research/xclipse-bc-2026-12-09.md): the create flags and usage a guest image
// is made with, from the driver's image format query. Samsung Xclipse GPUs sample BC1-BC3 in hardware only.
// JimVulkan's radv-xclipse decodes BC4-BC7 into a hidden plane at each upload and, like Mesa's RADV for every format
// it emulates, refuses them with block texel views (`radv_get_image_format_properties`); Samsung's own driver (SPAL
// 25.3.21) has no BC4-BC7 at all. The renderer made such images with the refused flags anyway, with one
// "is not supported (flags ...)" error each. Header only, so a host test can run it against a stub query (the doc's
// section 5).
#pragma once

#include <iterator>
#include "video_core/renderer_vulkan/vk_common.h"

namespace VideoCore::BcCreate {

enum class Mode {
    Usual,     ///< made as asked: the driver takes the flags and usage (or answered with another error than
               ///< "format not supported", which the renderer never retried)
    NoStorage, ///< engine: the same without storage usage (AMD's Windows driver and BC6H)
    Plain,     ///< B4S_XCLIPSE_BC: a BC image with fewer flags the driver takes (see Choose)
    Refused,   ///< nothing the driver takes: made as asked, as before (the caller logs it)
};

struct Choice {
    Mode mode = Mode::Refused;
    vk::ImageCreateFlags flags{};
    vk::ImageUsageFlags usage{};
};

/// The flags and usage to make an image with. `query(flags, usage)` is the driver's image format query for the
/// image's format, type and tiling (vkGetPhysicalDeviceImageFormatProperties2's result). In this order:
/// 1. `flags` and `usage` as asked: taken unless the answer is "format not supported";
/// 2. without storage usage (when asked for): taken when supported; any other error than "format not supported"
///    makes the image as asked. Steps 1 and 2 are what the renderer did before 2026-12-09 (engine);
/// 3. B4S_XCLIPSE_BC (`plain_on`), BC formats only: no storage and no extended usage (the image is filled by buffer
///    copies and never written by a shader), then also no block texel views (views in its own compatibility class
///    only), then also no mutable format (views in its own format only); the first one supported. Flags that do
///    not concern the format (2D array / 2D view compatibility of a 3D image) are kept.
/// Refused: none of them; the caller makes the image as asked, as before.
template <typename Query>
Choice Choose(vk::ImageCreateFlags flags, vk::ImageUsageFlags usage, bool is_block, bool plain_on, Query&& query) {
    using F = vk::ImageCreateFlagBits;
    using U = vk::ImageUsageFlagBits;
    constexpr vk::Result NotSupported = vk::Result::eErrorFormatNotSupported;
    if (query(flags, usage) != NotSupported) {
        return {Mode::Usual, flags, usage};
    }
    const vk::ImageUsageFlags no_storage = usage & ~vk::ImageUsageFlags{U::eStorage};
    if (usage & U::eStorage) {
        const vk::Result result = query(flags, no_storage);
        if (result == vk::Result::eSuccess) {
            return {Mode::NoStorage, flags, no_storage};
        }
        if (result != NotSupported) {
            return {Mode::Usual, flags, usage};
        }
    }
    if (!is_block || !plain_on) {
        return {Mode::Refused, flags, usage};
    }
    const vk::ImageUsageFlags sampled = usage & (U::eTransferSrc | U::eTransferDst | U::eSampled);
    const vk::ImageCreateFlags no_extended = flags & ~vk::ImageCreateFlags{F::eExtendedUsage};
    const vk::ImageCreateFlags no_block = no_extended & ~vk::ImageCreateFlags{F::eBlockTexelViewCompatible};
    const vk::ImageCreateFlags no_mutable = no_block & ~vk::ImageCreateFlags{F::eMutableFormat};
    const vk::ImageCreateFlags candidates[] = {no_extended, no_block, no_mutable};
    for (size_t i = 0; i < std::size(candidates); ++i) {
        const vk::ImageCreateFlags candidate = candidates[i];
        // Asked already: as step 1 or 2, or as the previous candidate (the flag dropped was not there).
        if ((candidate == flags && (sampled == usage || sampled == no_storage)) ||
            (i != 0 && candidate == candidates[i - 1])) {
            continue;
        }
        if (query(candidate, sampled) == vk::Result::eSuccess) {
            return {Mode::Plain, candidate, sampled};
        }
    }
    return {Mode::Refused, flags, usage};
}

} // namespace VideoCore::BcCreate
