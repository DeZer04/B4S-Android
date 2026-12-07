// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/sampler.h"
#include "bbport_desc_cache.h" // B4S M2: sampler serials

namespace VideoCore {

namespace {

// B4S, 2026-12-07 (docs/research/adreno6xx-menu-hang.md): a Snapdragon 732G's Adreno 618 lost the device on the main
// menu scene's first 3D draw (pixel shader bfb438c9) every time: two Turnip builds, TU_DEBUG=sysmem,nolrz, every
// B4S_SHADER_NANSAFE set, with and without --menu-res. That shader is plain straight-line code (no loop; ir3 gives it
// 146 instructions for the a618, in the simplest 11 % of the recipe's pixel shaders). The draw is the session's first
// with an anisotropic sampler (AnisoLinear min filter, linear mips, 16x; the Android default forces none), and the
// last line before each device loss is the renderer's "Sampler: game uses min filter 3, mip filter 2, anisotropy
// 16x". The Adreno 710 runs the same draw at ~1 ms, the cost of 16x anisotropic taps over a grazing plane.
// The cap on anisotropy: B4S_MAX_ANISO=<n> on any GPU (1 = none; also the A/B switch). Unset: none on an Adreno 6xx
// (model 600-699 in the device name), the game's own everywhere else.
float AnisoCap(const Vulkan::Instance& instance) {
    static const float cap = [&instance] {
        if (const char* value = std::getenv("B4S_MAX_ANISO")) {
            return float(std::max(std::atoi(value), 1));
        }
        // "Turnip Adreno (TM) 618", "Adreno (TM) 618": the model is the first number after "Adreno".
        const std::string_view name = instance.GetModelName();
        int model = 0;
        for (size_t i = std::min(name.find("Adreno"), name.size()); i < name.size(); ++i) {
            if (name[i] >= '0' && name[i] <= '9') {
                for (; i < name.size() && name[i] >= '0' && name[i] <= '9'; ++i) {
                    model = model * 10 + (name[i] - '0');
                }
                break;
            }
        }
        if (model < 600 || model >= 700) {
            return 0.0f;
        }
        LOG_WARNING(Render_Vulkan, "{} (Adreno {}): anisotropic filtering off (B4S_MAX_ANISO=<n> sets a cap; "
                    "docs/research/adreno6xx-menu-hang.md)", name, model);
        return 1.0f;
    }();
    return cap;
}

} // namespace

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
    // phone's GPU; 1 = none). Unset: no cap, except none at all on an Adreno 6xx (AnisoCap).
    const float aniso_cap = AnisoCap(instance);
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
    const vk::Filter mag_filter = shadow_sampler ? vk::Filter::eLinear : LiverpoolToVK::Filter(sampler.xy_mag_filter);
    const vk::Filter min_filter = shadow_sampler ? vk::Filter::eLinear : LiverpoolToVK::Filter(sampler.xy_min_filter);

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
