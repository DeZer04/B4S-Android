// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/sampler.h"
#include "bbport_desc_cache.h" // B4S M2: sampler serials

namespace VideoCore {

// B4S, 2026-12-11 (docs/research/shadow-smooth-2026-12-11.md): the filter of a comparison sampler. shadPS4 forces
// LINEAR on them (hardware 2x2 PCF, below). LINEAR on a depth view needs VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT,
// which not every driver gives: the Poco X6's stock Adreno driver has none on D16/D32/D32S8 (docs/devices/poco-x6-vkjson.json),
// so there they take NEAREST instead of an undefined result. B4S_SHADOW_PCF=0 (off, mati): the guest's own filter.
// Basara's shadow receivers do not reach this: their PCF taps use a point sampler (SSShadowDepth) with the compare in the
// shader; the comparison sampler state (SSShadowDepthComp) belongs to the "Comp" PCF variants, which the PS4 build never
// selects (uShadow +0xb2 stays 0). The "first compare sampler" line shows whether anything does.
enum class ComparePcf { Linear, Nearest, Guest };

static ComparePcf CompareSamplerFilter(const Vulkan::Instance& instance) {
    static const ComparePcf mode = [&instance] {
        const char* env = std::getenv("B4S_SHADOW_PCF");
        if (env && (env[0] == '0' || env[0] == 'o' || env[0] == 'O' || env[0] == 'm' || env[0] == 'M')) {
            std::printf("Shadows: compare samplers keep the game's filter (B4S_SHADOW_PCF=%s)\n", env);
            return ComparePcf::Guest;
        }
        std::string missing;
        for (const auto format : {vk::Format::eD16Unorm, vk::Format::eD32Sfloat, vk::Format::eD32SfloatS8Uint}) {
            if (!instance.IsFormatSupported(format, vk::FormatFeatureFlagBits2::eSampledImageFilterLinear)) {
                missing += (missing.empty() ? "" : ", ") + vk::to_string(format);
            }
        }
        if (!missing.empty()) {
            std::printf("Shadows: compare samplers NEAREST: the driver has no linear filtering on %s "
                        "(B4S_SHADOW_PCF=0: the game's filter)\n",
                        missing.c_str());
            return ComparePcf::Nearest;
        }
        std::printf("Shadows: compare samplers LINEAR (PCF 2x2 in the sampler; B4S_SHADOW_PCF=0: the game's filter)\n");
        return ComparePcf::Linear;
    }();
    return mode;
}

Sampler::Sampler(const Vulkan::Instance& instance, const AmdGpu::Sampler& sampler,
                 const AmdGpu::BorderColorBuffer border_color_base, const bool is_depth, float extra_lod_bias) {
    using namespace Vulkan;
    // A depth texture is not automatically a shadow map. SSAO/post-processing read the depth
    // buffer with depth_compare_func == Never: forcing clamp-to-white/linear/compare on those
    // samplers breaks ordinary depth reads. Only hardware PCF (compare != Never) gets the
    // shadow-specific treatment.
    const bool shadow_sampler = sampler.depth_compare_func != AmdGpu::DepthCompare::Never;
    const bool is_depth_sampler = is_depth || shadow_sampler;
    const bool game_anisotropy = AmdGpu::IsAnisoFilter(sampler.xy_mag_filter) ||
                                 AmdGpu::IsAnisoFilter(sampler.xy_min_filter);
    const int forced = BbSettings::Get().anisotropy.load();
    const bool force_anisotropy = forced > 1 && !is_depth_sampler &&
                                  sampler.xy_min_filter != AmdGpu::Filter::Point &&
                                  sampler.mip_filter != AmdGpu::MipFilter::None;
    const bool anisotropy_enable =
        !is_depth_sampler && instance.IsAnisotropicFilteringSupported() &&
        (game_anisotropy || force_anisotropy);
    // B4S: B4S_MAX_ANISO=<n> caps every sampler's anisotropy, the game's own 16x included (A/B on the
    // phone's GPU; 1 = none). Unset: no cap.
    static const float aniso_cap = [] {
        const char* value = std::getenv("B4S_MAX_ANISO");
        return value ? float(std::max(std::atoi(value), 1)) : 0.0f;
    }();
    const float requested = std::max(game_anisotropy ? sampler.MaxAniso() : 1.0f,
                                     force_anisotropy ? float(forced) : 1.0f);
    const float max_anisotropy =
        anisotropy_enable
            ? std::clamp(aniso_cap > 0.0f ? std::min(requested, aniso_cap) : requested, 1.0f,
                         instance.MaxSamplerAnisotropy())
            : 1.0f;

    auto border_color = LiverpoolToVK::BorderColor(sampler.border_color_type);
    if (border_color == vk::BorderColor::eFloatCustomEXT &&
        !instance.IsCustomBorderColorSupported()) {
        LOG_WARNING(Render_Vulkan, "Custom border color is not supported, falling back to black");
        border_color = vk::BorderColor::eFloatOpaqueBlack;
    }

    auto address_mode_u = LiverpoolToVK::ClampMode(sampler.clamp_x);
    auto address_mode_v = LiverpoolToVK::ClampMode(sampler.clamp_y);
    auto address_mode_w = LiverpoolToVK::ClampMode(sampler.clamp_z);

    if (shadow_sampler) {
        // Shadow map cascade sampling: sampling outside [0, 1] must never repeat or stretch edge shadows.
        // Force ClampToBorder with Opaque White (depth = 1.0f) so outside-cascade regions are 100% lit.
        auto sanitize_depth_clamp = [](vk::SamplerAddressMode mode) {
            if (mode == vk::SamplerAddressMode::eRepeat ||
                mode == vk::SamplerAddressMode::eMirroredRepeat ||
                mode == vk::SamplerAddressMode::eClampToEdge ||
                mode == vk::SamplerAddressMode::eMirrorClampToEdge) {
                return vk::SamplerAddressMode::eClampToBorder;
            }
            return mode;
        };
        address_mode_u = sanitize_depth_clamp(address_mode_u);
        address_mode_v = sanitize_depth_clamp(address_mode_v);
        address_mode_w = sanitize_depth_clamp(address_mode_w);

        // In shadow maps, 1.0f corresponds to the far plane (unshadowed).
        // Using Opaque White guarantees that UV coordinates outside the shadow map cascade
        // evaluate as unshadowed (depth comparison ref <= 1.0f returns true), eliminating
        // infinite stretched shadow lines along the terrain edges.
        border_color = vk::BorderColor::eFloatOpaqueWhite;
    }

    const auto custom_color = [&]() -> std::optional<vk::SamplerCustomBorderColorCreateInfoEXT> {
        if (!is_depth_sampler && border_color == vk::BorderColor::eFloatCustomEXT) {
            const auto border_color_index = sampler.border_color_ptr.Value();
            const auto border_color_buffer = border_color_base.Address<std::array<float, 4>*>();
            const auto custom_border_color_array = border_color_buffer[border_color_index];

            const vk::SamplerCustomBorderColorCreateInfoEXT ret{
                .customBorderColor =
                    vk::ClearColorValue{
                        .float32 = custom_border_color_array,
                    },
                .format = vk::Format::eR32G32B32A32Sfloat,
            };
            return ret;
        } else {
            return std::nullopt;
        }
    }();

    // Hardware PCF (Percentage-Closer Filtering): only a comparison sampler (depth_compare_func
    // != Never) gets linear filtering for the GPU's 2x2 comparison filter. Plain depth reads keep
    // the guest's filter modes.
    // B4S, 2026-12-11: LINEAR only where the driver filters the depth formats, else NEAREST (CompareSamplerFilter).
    vk::Filter mag_filter = LiverpoolToVK::Filter(sampler.xy_mag_filter);
    vk::Filter min_filter = LiverpoolToVK::Filter(sampler.xy_min_filter);
    if (shadow_sampler) {
        const ComparePcf pcf = CompareSamplerFilter(instance);
        if (pcf != ComparePcf::Guest) {
            mag_filter = min_filter = pcf == ComparePcf::Linear ? vk::Filter::eLinear : vk::Filter::eNearest;
        }
        static std::atomic<bool> told{false};
        if (!told.exchange(true, std::memory_order_relaxed)) {
            std::printf("Shadows: first compare sampler (compare op %s, guest filter %s/%s): %s\n",
                        vk::to_string(LiverpoolToVK::DepthCompare(sampler.depth_compare_func)).c_str(),
                        vk::to_string(LiverpoolToVK::Filter(sampler.xy_mag_filter)).c_str(),
                        vk::to_string(LiverpoolToVK::Filter(sampler.xy_min_filter)).c_str(),
                        vk::to_string(mag_filter).c_str());
        }
    }

    const vk::SamplerCreateInfo sampler_ci = {
        .pNext = custom_color ? &*custom_color : nullptr,
        .magFilter = mag_filter,
        .minFilter = min_filter,
        .mipmapMode = LiverpoolToVK::MipFilter(sampler.mip_filter),
        .addressModeU = address_mode_u,
        .addressModeV = address_mode_v,
        .addressModeW = address_mode_w,
        .mipLodBias = std::clamp(sampler.LodBias() + extra_lod_bias, -instance.MaxSamplerLodBias(),
                                 instance.MaxSamplerLodBias()),
        .anisotropyEnable = anisotropy_enable,
        .maxAnisotropy = max_anisotropy,
        // GCN compares per instruction; only an explicit compare sampler enables Vulkan's
        // compareEnable. Never is an ordinary depth read (SSAO/post), not a shadow map.
        .compareEnable = shadow_sampler,
        .compareOp = LiverpoolToVK::DepthCompare(sampler.depth_compare_func),
        .minLod = sampler.MinLod(),
        .maxLod = sampler.MaxLod(),
        .borderColor = border_color,
        .unnormalizedCoordinates = false, // Handled in shader due to Vulkan limitations.
    };
    auto [sampler_result, smplr] = instance.GetDevice().createSamplerUnique(sampler_ci);
    ASSERT_MSG(sampler_result == vk::Result::eSuccess, "Failed to create sampler: {}",
               vk::to_string(sampler_result));
    handle = std::move(smplr);
    serial = BbDescCache::NextSerial(); // B4S M2: the descriptor-set cache's key for this sampler
}

Sampler::~Sampler() = default;

} // namespace VideoCore
