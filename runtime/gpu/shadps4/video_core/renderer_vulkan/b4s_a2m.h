// B4S (agent A2M, 2026-12-03): GCN alpha-to-mask for the PM4 path (docs/research/shader-offline.md,
// "Alpha-to-mask (B4S_A2M)").
//
// The game sets DB_ALPHA_TO_MASK (0xA2DC) from its nDraw BlendState (+0x2c, written by the state-set helper
// 0xdc0b10 through Gnm's setAlphaToMaskControl 0xee78f0). The renderer used to ignore it, so a draw that
// relies on it wrote every pixel its shader did not kill. B4S_A2M=1|msaa|dither emulates it:
// - one host sample (BB_NO_MSAA, the default): a test in the translated pixel shader (RuntimeInfo
//   hw.fs.b4s_a2m, the B4sA2m shader flag, emit_spirv_context_get_set.cpp EmitB4sAlphaToMask);
// - the game's MSAA on: Vulkan's alphaToCoverageEnable (GraphicsPipelineKey::b4s_alpha_to_coverage).
// BB_FRAME_STATS=1 prints an "A2M:" line every 5 s, toggle on or off: draws per frame with alpha-to-mask
// and the register values seen.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>

#include "common/types.h"
#include "shader_recompiler/b4s_shader_flags.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/amdgpu/resource.h"

namespace B4sA2m {

inline Shader::B4sA2mMode Mode() {
    static const Shader::B4sA2mMode mode = Shader::B4sA2mModeFromEnv();
    return mode;
}

/// The draw asks for alpha-to-mask: ALPHA_TO_MASK_ENABLE, not overridden by
/// DB_SHADER_CONTROL.ALPHA_TO_MASK_DISABLE.
inline bool Enabled(const AmdGpu::Regs& regs) {
    return regs.alpha_to_mask.enable && !regs.depth_shader_control.alpha_to_mask_disable;
}

/// log2 of the guest target's samples: colour buffer 0's, else the depth buffer's (the PS4 count, before
/// BB_NO_MSAA).
inline u32 TargetLog2Samples(const AmdGpu::Regs& regs) {
    const u32 samples = regs.color_buffers[0] ? regs.color_buffers[0].NumSamples()
                        : regs.depth_buffer.DepthValid() ? regs.depth_buffer.NumSamples()
                                                         : 1u;
    return u32(std::countr_zero(std::max(samples, 1u)));
}

/// The fragment runtime info's b4s_a2m for this draw; 0 unless B4S_A2M is on (the B4sA2m flag in the
/// profile's shader flags), so default pipeline keys and SPIR-V stay as they were.
inline u16 State(const AmdGpu::Regs& regs, u8 shader_flags) {
    if (!(shader_flags & Shader::B4sA2m) || !Enabled(regs)) {
        return 0;
    }
    u32 log2_samples = regs.depth_eqaa.alpha_to_mask_num_samples;
    if (Mode() == Shader::B4sA2mMode::Msaa) {
        log2_samples = std::max(log2_samples, TargetLog2Samples(regs));
    }
    return Shader::B4sA2mPack(Mode(), regs.alpha_to_mask.raw, log2_samples,
                              static_cast<u32>(regs.color_export_format.GetFormat(0)));
}

// ---- BB_FRAME_STATS ----
struct Stats {
    std::atomic<u64> draws{0};    ///< ALPHA_TO_MASK_ENABLE and not disabled
    std::atomic<u64> disabled{0}; ///< ALPHA_TO_MASK_ENABLE overridden by ALPHA_TO_MASK_DISABLE
    std::atomic<u64> no_alpha{0}; ///< enabled, but COL0's export format has no float alpha
    /// Distinct (DB_ALPHA_TO_MASK & 0x1ff01) | PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES << 17 | EQAA a2m log2 samples
    /// << 20 | COL0 format << 24 | target log2 samples << 28, plus 1 (0 = free slot).
    std::array<std::atomic<u32>, 6> keys{};
    std::array<std::atomic<u64>, 6> counts{};
    std::atomic<u64> other{0};
};
inline Stats stats;

/// The GPU command thread, at every draw (Rasterizer::Draw), with BB_FRAME_STATS=1 only.
inline void Note(const AmdGpu::Regs& regs) {
    if (!regs.alpha_to_mask.enable) {
        return;
    }
    if (regs.depth_shader_control.alpha_to_mask_disable) {
        stats.disabled.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    stats.draws.fetch_add(1, std::memory_order_relaxed);
    const u32 col0 = static_cast<u32>(regs.color_export_format.GetFormat(0));
    if (!Shader::B4sA2mPack(Shader::B4sA2mMode::Game, regs.alpha_to_mask.raw, 0, col0)) {
        stats.no_alpha.fetch_add(1, std::memory_order_relaxed);
    }
    const u32 key = ((regs.alpha_to_mask.raw & 0x1ff01) | u32(regs.aa_config.msaa_num_samples) << 17 |
                     u32(regs.depth_eqaa.alpha_to_mask_num_samples) << 20 |
                     (col0 & 0xf) << 24 | std::min(TargetLog2Samples(regs), 7u) << 28) +
                    1;
    for (u32 i = 0; i < stats.keys.size(); ++i) {
        u32 seen = stats.keys[i].load(std::memory_order_relaxed);
        if (seen == 0) {
            stats.keys[i].store(key, std::memory_order_relaxed); // one writer: this thread
            seen = key;
        }
        if (seen == key) {
            stats.counts[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    stats.other.fetch_add(1, std::memory_order_relaxed);
}

/// The flip thread, with the other 5-second lines (videoout driver.cpp).
inline void Report(u32 frames) {
    const double per_frame = frames ? 1.0 / frames : 0.0;
    static constexpr const char* modes[] = {"off", "1", "dither", "msaa"};
    static constexpr const char* formats[16] = {"zero", "32_R", "32_GR", "32_AR", "FP16_ABGR", "UNORM16_ABGR",
                                                "SNORM16_ABGR", "UINT16_ABGR", "SINT16_ABGR", "32_ABGR"};
    const u64 draws = stats.draws.exchange(0);
    std::printf("A2M: %.1f draws/frame with DB_ALPHA_TO_MASK on (%.1f/frame without a float COL0 alpha), "
                "%.1f/frame disabled by DB_SHADER_CONTROL; B4S_A2M=%s (%s)",
                draws * per_frame, stats.no_alpha.exchange(0) * per_frame,
                stats.disabled.exchange(0) * per_frame, modes[static_cast<u32>(Mode())],
                Mode() == Shader::B4sA2mMode::Off ? "not emulated"
                : AmdGpu::BbNoMsaa()              ? "test in the shader"
                                                  : "Vulkan alpha-to-coverage");
    const char* separator = "; seen:";
    for (u32 i = 0; i < stats.keys.size(); ++i) {
        const u32 key = stats.keys[i].load(std::memory_order_relaxed);
        const u64 count = stats.counts[i].exchange(0);
        if (key == 0 || count == 0) {
            continue;
        }
        const u32 value = key - 1;
        const char* format = formats[(value >> 24) & 0xf];
        std::printf("%s 0x%x (offsets %u,%u,%u,%u round %u, EQAA a2m samples %u, AA_CONFIG samples %u, COL0 %s, "
                    "target samples %u) %.1f/frame",
                    separator, value & 0x1ff01, (value >> 8) & 3, (value >> 10) & 3, (value >> 12) & 3,
                    (value >> 14) & 3, (value >> 16) & 1, 1u << ((value >> 20) & 7), 1u << ((value >> 17) & 7),
                    format ? format : "?", 1u << ((value >> 28) & 7), count * per_frame);
        separator = ";";
    }
    if (const u64 other = stats.other.exchange(0)) {
        std::printf("; other values %.1f/frame", other * per_frame);
    }
    std::printf("\n");
}

} // namespace B4sA2m
