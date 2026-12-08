// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <unordered_map>
#include <utility>
#include <boost/container_hash/hash.hpp>

#include "common/types.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/buffer_cache/buffer.h"

namespace Vulkan {
struct Runtime;
}

namespace VideoCore {

struct ImageInfo;
struct Image;

class TileManager {
    struct TilingKey {
        AmdGpu::TileMode tile_mode;
        u32 num_bits;
        u32 num_samples;
        bool is_tiler;

        bool operator==(const TilingKey&) const = default;

        struct Hash {
            size_t operator()(const TilingKey& key) const {
                size_t hash = 0;
                boost::hash_combine(hash, key.tile_mode);
                boost::hash_combine(hash, key.num_bits);
                boost::hash_combine(hash, key.num_samples);
                boost::hash_combine(hash, key.is_tiler);
                return hash;
            }
        };
    };

public:
    explicit TileManager(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, StreamBuffer& stream_buffer);
    ~TileManager();

    void TileImage(Image& in_image, std::span<vk::BufferImageCopy> buffer_copies,
                   const VideoCore::Buffer* out_buffer, u64 out_offset);

    std::pair<const Buffer*, u64> DetileImage(const VideoCore::Buffer* in_buffer, u64 in_offset,
                                              const ImageInfo& info);

    /// B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): the detiled BC blocks of `info` (`info.guest_size` bytes at
    /// `in_offset`) transcoded into a scratch buffer of the same size and layout, as the EAC R11/RG11 or ETC2
    /// RGB8A1/RGBA8 blocks TexMem::TranscodeFor gives the guest format, by one compute dispatch. The first `skip`
    /// bytes (the top mips a reduced image leaves out) are not converted. Returns the scratch buffer and the offset
    /// of the image's byte 0 in it.
    std::pair<const Buffer*, u64> TranscodeImage(const VideoCore::Buffer* in_buffer, u64 in_offset,
                                                 const ImageInfo& info, u64 skip);

private:
    void RecordTilingDispatch(vk::Pipeline pipeline, const vk::DescriptorBufferInfo& tiled,
                              const vk::DescriptorBufferInfo& linear,
                              const vk::DescriptorBufferInfo& params, u32 dim_x);

    vk::Pipeline GetTilingPipeline(const ImageInfo& info, bool is_tiler);

    /// B4S, 2026-12-08 (B4S_BC_TRANSCODE): the transcode shaders: 0 BC4/BC5 -> EAC, 1 BC1, 2 BC2, 3 BC3, 4 BC7
    /// -> ETC2 (made on first use, with the tiling pipelines' layout).
    vk::Pipeline GetTranscodePipeline(u32 kind);

private:
    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    StreamBuffer& stream_buffer;
    vk::UniqueDescriptorSetLayout desc_layout;
    vk::UniquePipelineLayout pl_layout;
    std::unordered_map<TilingKey, vk::UniquePipeline, TilingKey::Hash> tiling_pipelines;
    std::array<vk::UniquePipeline, 5> transcode_pipelines; ///< B4S, 2026-12-08: B4S_BC_TRANSCODE
};

} // namespace VideoCore
