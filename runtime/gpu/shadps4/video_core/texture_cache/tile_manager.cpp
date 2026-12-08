// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/tex_mem.h"
#include "video_core/texture_cache/tile_manager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#ifndef _WIN32
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#ifdef B4S_ANDROID
#include "../../../../b4s/gpu_stall.h" // B4S: runtime/b4s (not on bbgpu's include path)
#endif

// B4S, 2026-12-08 (B4S_BC_TRANSCODE): the BC -> EAC/ETC2 transcode shaders.
#include "video_core/host_shaders/bc45_to_eac_comp.h"
#include "video_core/host_shaders/bc_to_etc2_bc1_comp.h"
#include "video_core/host_shaders/bc_to_etc2_bc2_comp.h"
#include "video_core/host_shaders/bc_to_etc2_bc3_comp.h"
#include "video_core/host_shaders/bc_to_etc2_bc7_comp.h"

#include "video_core/host_shaders/tiling_macro_128_comp.h"
#include "video_core/host_shaders/tiling_macro_16_comp.h"
#include "video_core/host_shaders/tiling_macro_32_comp.h"
#include "video_core/host_shaders/tiling_macro_64_comp.h"
#include "video_core/host_shaders/tiling_macro_8_comp.h"
#include "video_core/host_shaders/tiling_macro_96_comp.h"
#include "video_core/host_shaders/tiling_micro_128_comp.h"
#include "video_core/host_shaders/tiling_micro_16_comp.h"
#include "video_core/host_shaders/tiling_micro_32_comp.h"
#include "video_core/host_shaders/tiling_micro_64_comp.h"
#include "video_core/host_shaders/tiling_micro_8_comp.h"
#include "video_core/host_shaders/tiling_micro_96_comp.h"

#include <magic_enum/magic_enum.hpp>
#include <vk_mem_alloc.h>

namespace VideoCore {

struct TilingInfo {
    u32 bank_swizzle;
    u32 micro_tiled_mips;
    u32 num_mips;
    std::array<ImageInfo::MipInfo, 16> mips;
};

TileManager::TileManager(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, StreamBuffer& stream_buffer_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, stream_buffer{stream_buffer_} {
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {{
        {
            .binding = 0,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        {
            .binding = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        {
            .binding = 2,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
    }};

    const vk::DescriptorSetLayoutCreateInfo desc_layout_ci = {
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    };
    auto desc_layout_result = device.createDescriptorSetLayoutUnique(desc_layout_ci);
    ASSERT_MSG(desc_layout_result.result == vk::Result::eSuccess,
               "Failed to create descriptor set layout: {}",
               vk::to_string(desc_layout_result.result));
    desc_layout = std::move(desc_layout_result.value);

    const vk::DescriptorSetLayout set_layout = *desc_layout;
    const vk::PipelineLayoutCreateInfo layout_info = {
        .setLayoutCount = 1U,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 0U,
        .pPushConstantRanges = nullptr,
    };
    auto [layout_result, layout] = device.createPipelineLayoutUnique(layout_info);
    ASSERT_MSG(layout_result == vk::Result::eSuccess, "Failed to create pipeline layout: {}",
               vk::to_string(layout_result));
    pl_layout = std::move(layout);
}

namespace {
// B4S, 2026-12-08 (docs/research/permanent-freeze-2026-12-08.md): the transcode shaders, by kind (TranscodeImage's
// numbering): 0 BC4/BC5 -> EAC, 1 BC1, 2 BC2, 3 BC3, 4 BC7 -> ETC2.
constexpr u32 NumTranscodeKinds = 5;
constexpr std::array<const char*, NumTranscodeKinds> kTranscodeNames = {
    "BC4/BC5 -> EAC", "BC1 -> ETC2 RGB8A1", "BC2 -> ETC2 RGBA8", "BC3 -> ETC2 RGBA8", "BC7 -> ETC2 RGBA8"};

/// The kind of shader a guest BC format is transcoded with, or -1.
int TranscodeKindOf(vk::Format format) {
    switch (format) {
    case vk::Format::eBc4UnormBlock:
    case vk::Format::eBc4SnormBlock:
    case vk::Format::eBc5UnormBlock:
    case vk::Format::eBc5SnormBlock:
        return 0;
    case vk::Format::eBc1RgbaUnormBlock:
    case vk::Format::eBc1RgbaSrgbBlock:
        return 1;
    case vk::Format::eBc2UnormBlock:
    case vk::Format::eBc2SrgbBlock:
        return 2;
    case vk::Format::eBc3UnormBlock:
    case vk::Format::eBc3SrgbBlock:
        return 3;
    case vk::Format::eBc7UnormBlock:
    case vk::Format::eBc7SrgbBlock:
        return 4;
    default:
        return -1;
    }
}

s64 TranscodeNowNs() {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}

/// B4S, 2026-12-08: B4S_TRANSCODE_HANG_TEST=<kind>,<ms> (test only): making the shader of that kind spins <ms> first,
/// as a driver compiler that does not come back would (a full core, no system call). With B4S_TRANSCODE_ASYNC=0 the
/// GPU command thread spins there holding the texture cache's lock, and the game stops at its frame label (the
/// Mali-G925 freeze); with the default only the shader's own thread does, and that kind stays BC meanwhile.
void TranscodeHangTest(u32 kind) {
    static const auto test = [] {
        struct Test {
            int kind = -1;
            u64 ms = 0;
        } t;
        if (const char* env = std::getenv("B4S_TRANSCODE_HANG_TEST"); env && env[0]) {
            char* end = nullptr;
            t.kind = int(std::strtol(env, &end, 10));
            if (end && *end == ',') {
                t.ms = std::strtoull(end + 1, nullptr, 10);
            }
        }
        return t;
    }();
    if (test.kind != int(kind) || test.ms == 0) {
        return;
    }
    std::printf("B4S_TRANSCODE_HANG_TEST: the %s shader spins %llu ms before it is made (test)\n",
                kTranscodeNames[kind], (unsigned long long)test.ms);
    std::fflush(stdout);
    const s64 until = TranscodeNowNs() + s64(test.ms) * 1000000;
    for (volatile u64 spins = 0; TranscodeNowNs() < until; spins = spins + 1) {
    }
}

/// One transcode shader made by the driver (its compiler runs here, on the calling thread).
std::pair<vk::Result, vk::UniquePipeline> MakeTranscodePipeline(vk::Device device, vk::PipelineLayout layout,
                                                                u32 kind) {
#ifdef B4S_ANDROID
    // B4S, 2026-12-08: the stall snapshot names it (a compile is no wait, and the thread shows as running).
    B4sWaitScope wait_scope{"the GPU driver making a texture transcode shader (kind 0-4)", kind};
#endif
    TranscodeHangTest(kind);
    std::span<const u32> code;
    switch (kind) {
    case 0:
        code = BC45_TO_EAC_COMP;
        break;
    case 1:
        code = BC_TO_ETC2_BC1_COMP;
        break;
    case 2:
        code = BC_TO_ETC2_BC2_COMP;
        break;
    case 3:
        code = BC_TO_ETC2_BC3_COMP;
        break;
    default:
        code = BC_TO_ETC2_BC7_COMP;
        break;
    }
    const auto module = Vulkan::CompileSPV(code, device);
    LOG_INFO(Render_Vulkan, "Creating transcode pipeline {}", kTranscodeNames[kind]);
    Vulkan::SetObjectName(device, module, "transcode {}", kTranscodeNames[kind]);
    const vk::ComputePipelineCreateInfo compute_pipeline_ci = {
        .stage =
            {
                .stage = vk::ShaderStageFlagBits::eCompute,
                .module = module,
                .pName = "main",
            },
        .layout = layout,
    };
    auto [result, pipeline] = device.createComputePipelineUnique(VK_NULL_HANDLE, compute_pipeline_ci);
    device.destroyShaderModule(module);
    return {result, std::move(pipeline)};
}
} // namespace

/// B4S, 2026-12-08 (B4S_TRANSCODE_ASYNC): shared by the TileManager and the threads making its shaders, which may
/// outlive it (a driver that never returns); `closed` once the TileManager is gone.
struct TileManager::TranscodeBuild {
    std::mutex mutex;
    bool closed = false;
    std::array<std::atomic<bool>, NumTranscodeKinds> ready{};
    std::array<std::atomic<bool>, NumTranscodeKinds> warned{};
    std::array<vk::Pipeline, NumTranscodeKinds> pipelines{};
    s64 start_ns = 0;
};

TileManager::~TileManager() {
    if (transcode_build) {
        // B4S, 2026-12-08: the shaders made are destroyed with the device still there; one still being made is
        // left to its thread (exit only).
        std::scoped_lock lk{transcode_build->mutex};
        transcode_build->closed = true;
        for (u32 kind = 0; kind < NumTranscodeKinds; ++kind) {
            if (transcode_build->ready[kind].load(std::memory_order_acquire)) {
                instance.GetDevice().destroyPipeline(transcode_build->pipelines[kind]);
            }
        }
    }
}

// B4S, 2026-12-08 (docs/research/permanent-freeze-2026-12-08.md): made at the first upload of their kind, the
// transcode shaders were compiled on the GPU command thread inside TextureCache::RefreshImage, under the texture
// cache's lock, with no timeout. On a Mali-G925 with PanVK r10 (app 1.0, the title screen after the opening movie,
// twice in a row) that thread stayed on a full core for good while a sound loader waited for the lock: the game
// stopped at its frame label. Each shader the mode uses is now made on a thread of its own from the start, at a low
// priority; a texture is made in EAC/ETC2 only once its shader is there (it stays BC before, as with the transcode
// off). B4S_TRANSCODE_ASYNC=0: made on first use on the GPU command thread, as before.
void TileManager::StartTranscodePipelines() {
    static const bool async = [] {
        const char* env = std::getenv("B4S_TRANSCODE_ASYNC");
        return !(env && env[0] == '0' && env[1] == '\0');
    }();
    if (!TexMem::TranscodeOn()) {
        return;
    }
    if (!async) {
        std::printf("Texture transcode: B4S_TRANSCODE_ASYNC=0: each shader made at the first upload of its kind on "
                    "the GPU command thread\n");
        return;
    }
    static constexpr std::array<std::array<vk::Format, 4>, NumTranscodeKinds> kFormats = {{
        {vk::Format::eBc4UnormBlock, vk::Format::eBc4SnormBlock, vk::Format::eBc5UnormBlock,
         vk::Format::eBc5SnormBlock},
        {vk::Format::eBc1RgbaUnormBlock, vk::Format::eBc1RgbaSrgbBlock},
        {vk::Format::eBc2UnormBlock, vk::Format::eBc2SrgbBlock},
        {vk::Format::eBc3UnormBlock, vk::Format::eBc3SrgbBlock},
        {vk::Format::eBc7UnormBlock, vk::Format::eBc7SrgbBlock},
    }};
    auto build = std::make_shared<TranscodeBuild>();
    build->start_ns = TranscodeNowNs();
    transcode_build = build;
    const vk::Device device = instance.GetDevice();
    const vk::PipelineLayout layout = *pl_layout;
    for (u32 kind = 0; kind < NumTranscodeKinds; ++kind) {
        if (std::ranges::none_of(kFormats[kind], [](vk::Format f) {
                return f != vk::Format::eUndefined && TexMem::TranscodesFormat(f);
            })) {
            continue; // not transcoded: never asked for (TexMem::TranscodeFor)
        }
        try {
            std::thread([build, device, layout, kind] {
#ifndef _WIN32
                pthread_setname_np(pthread_self(), "b4s:Transcode");
                setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 10); // behind the game's threads
#endif
                const s64 start = TranscodeNowNs();
                auto [result, pipeline] = MakeTranscodePipeline(device, layout, kind);
                const double ms = double(TranscodeNowNs() - start) / 1e6;
                if (result != vk::Result::eSuccess) {
                    std::printf("Texture transcode: the driver could not make the %s shader (%s): that kind stays "
                                "BC\n",
                                kTranscodeNames[kind], vk::to_string(result).c_str());
                    return;
                }
                {
                    std::scoped_lock lk{build->mutex};
                    if (build->closed) {
                        (void)pipeline.release(); // the device may be gone (exit)
                        return;
                    }
                    build->pipelines[kind] = pipeline.release();
                    build->ready[kind].store(true, std::memory_order_release);
                }
                std::printf("Texture transcode: the %s shader made in %.0f ms on its own thread "
                            "(B4S_TRANSCODE_ASYNC)\n",
                            kTranscodeNames[kind], ms);
                std::fflush(stdout);
            }).detach();
        } catch (const std::exception& e) {
            std::printf("Texture transcode: no thread for the %s shader (%s): that kind stays BC\n",
                        kTranscodeNames[kind], e.what());
        }
    }
}

bool TileManager::TranscodeReady(vk::Format guest_format) {
    if (!transcode_build) {
        return true; // B4S_TRANSCODE_ASYNC=0: made on first use
    }
    const int kind = TranscodeKindOf(guest_format);
    if (kind < 0) {
        return false;
    }
    TranscodeBuild& build = *transcode_build;
    if (build.ready[kind].load(std::memory_order_acquire)) {
        return true;
    }
    // Said once a kind when the driver takes long: a compiler that never comes back is the case this is for.
    const double seconds = double(TranscodeNowNs() - build.start_ns) / 1e9;
    if (seconds >= 10.0 && !build.warned[kind].exchange(true, std::memory_order_relaxed)) {
        std::printf("Texture transcode: the GPU driver has been making the %s shader for %.0f s (thread "
                    "b4s:Transcode): textures of that kind stay BC until it is done (before 2026-12-08 the GPU "
                    "command thread waited for it: B4S_TRANSCODE_ASYNC)\n",
                    kTranscodeNames[kind], seconds);
        std::fflush(stdout);
    }
    return false;
}

vk::Pipeline TileManager::GetTilingPipeline(const ImageInfo& info, bool is_tiler) {
    const TilingKey key{
        .tile_mode = info.tile_mode,
        .num_bits = info.num_bits,
        .num_samples = info.num_samples,
        .is_tiler = is_tiler,
    };
    if (const auto it = tiling_pipelines.find(key); it != tiling_pipelines.end()) {
        return *it->second;
    }

    const auto device = instance.GetDevice();
    const auto micro_tile_mode = AmdGpu::GetMicroTileMode(info.tile_mode);
    const bool is_macro = AmdGpu::IsMacroTiled(info.array_mode);
    std::array<u32, 12> spec_data{
        info.num_samples,
        u32(micro_tile_mode),
        AmdGpu::GetMicroTileThickness(info.array_mode),
        u32(is_tiler),
    };
    if (is_macro) {
        const auto macro_tile_mode =
            AmdGpu::CalculateMacrotileMode(info.tile_mode, info.num_bits, info.num_samples);
        spec_data[4] = u32(info.array_mode);
        spec_data[5] = u32(AmdGpu::GetPipeConfig(info.tile_mode));
        spec_data[6] = AmdGpu::GetBankWidth(macro_tile_mode);
        spec_data[7] = AmdGpu::GetBankHeight(macro_tile_mode);
        spec_data[8] = AmdGpu::GetNumBanks(macro_tile_mode);
        spec_data[9] = std::bit_width(spec_data[8]) - 1;
        spec_data[10] = AmdGpu::CalculateTileSplit(info.tile_mode, info.array_mode, micro_tile_mode,
                                                   info.num_bits);
        spec_data[11] = AmdGpu::GetMacrotileAspect(macro_tile_mode);
    }

    std::span<const u32> code;
    switch (info.num_bits) {
    case 8:
        code = is_macro ? std::span<const u32>{TILING_MACRO_8_COMP}
                        : std::span<const u32>{TILING_MICRO_8_COMP};
        break;
    case 16:
        code = is_macro ? std::span<const u32>{TILING_MACRO_16_COMP}
                        : std::span<const u32>{TILING_MICRO_16_COMP};
        break;
    case 32:
        code = is_macro ? std::span<const u32>{TILING_MACRO_32_COMP}
                        : std::span<const u32>{TILING_MICRO_32_COMP};
        break;
    case 64:
        code = is_macro ? std::span<const u32>{TILING_MACRO_64_COMP}
                        : std::span<const u32>{TILING_MICRO_64_COMP};
        break;
    case 96:
        code = is_macro ? std::span<const u32>{TILING_MACRO_96_COMP}
                        : std::span<const u32>{TILING_MICRO_96_COMP};
        break;
    case 128:
        code = is_macro ? std::span<const u32>{TILING_MACRO_128_COMP}
                        : std::span<const u32>{TILING_MICRO_128_COMP};
        break;
    default:
        UNREACHABLE_MSG("Unsupported tiling pixel width {}", info.num_bits);
    }

    const auto module = Vulkan::CompileSPV(code, device);
    static constexpr auto spec_entries = [] {
        std::array<vk::SpecializationMapEntry, 12> entries{};
        for (u32 i = 0; i < entries.size(); ++i) {
            entries[i] = vk::SpecializationMapEntry{i, i * u32(sizeof(u32)), sizeof(u32)};
        }
        return entries;
    }();

    const u32 spec_count = is_macro ? 12 : 4;
    const vk::SpecializationInfo specialization{
        .mapEntryCount = spec_count,
        .pMapEntries = spec_entries.data(),
        .dataSize = spec_count * sizeof(u32),
        .pData = spec_data.data(),
    };

    const auto module_name = fmt::format("{}_{} {}", magic_enum::enum_name(info.tile_mode),
                                         info.num_bits, is_tiler ? "tiler" : "detiler");
    LOG_INFO(Render_Vulkan, "Creating tiling pipeline {}", module_name);
    Vulkan::SetObjectName(device, module, module_name);

    const vk::PipelineShaderStageCreateInfo shader_ci = {
        .stage = vk::ShaderStageFlagBits::eCompute,
        .module = module,
        .pName = "main",
        .pSpecializationInfo = &specialization,
    };
    const vk::ComputePipelineCreateInfo compute_pipeline_ci = {
        .stage = shader_ci,
        .layout = *pl_layout,
    };

#ifdef B4S_ANDROID
    // B4S, 2026-12-08 (docs/research/permanent-freeze-2026-12-08.md): a compile that lasts shows in the stall snapshot.
    B4sWaitScope wait_scope{"the GPU driver making a tiling shader (tile mode, bits)", u64(info.tile_mode),
                            info.num_bits};
#endif
    auto [result, pipeline] =
        device.createComputePipelineUnique(VK_NULL_HANDLE, compute_pipeline_ci);
    ASSERT_MSG(result == vk::Result::eSuccess, "Detiler pipeline creation failed {}",
               vk::to_string(result));
    const auto handle = *pipeline;
    tiling_pipelines.emplace(key, std::move(pipeline));
    device.destroyShaderModule(module);
    return handle;
}

void TileManager::RecordTilingDispatch(vk::Pipeline pipeline, const vk::DescriptorBufferInfo& tiled,
                                       const vk::DescriptorBufferInfo& linear,
                                       const vk::DescriptorBufferInfo& params, u32 dim_x) {
    scheduler.RecordCrumb({.name = "tiling"}, [pipeline, layout = *pl_layout, tiled, linear,
                                              params, dim_x](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        const std::array<vk::WriteDescriptorSet, 3> set_writes = {{
            {
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &tiled,
            },
            {
                .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &linear,
            },
            {
                .dstBinding = 2,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eUniformBuffer,
                .pBufferInfo = &params,
            },
        }};
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, set_writes);
        cmdbuf.dispatch(dim_x, 1, 1);
    });
}

std::pair<const Buffer*, u64> TileManager::DetileImage(const VideoCore::Buffer* in_buffer,
                                                       u64 in_offset, const ImageInfo& info) {
    if (!info.props.is_tiled) {
        return {in_buffer, in_offset};
    }

    TilingInfo params{};
    params.bank_swizzle = info.bank_swizzle;
    params.micro_tiled_mips = info.micro_tiled_mips;
    params.num_mips = info.resources.levels;
    for (u32 mip = 0; mip < params.num_mips; ++mip) {
        auto& mip_info = params.mips[mip];
        mip_info = info.mips_layout[mip];
        if (info.props.is_block) {
            mip_info.pitch = std::max((mip_info.pitch + 3) / 4, 1U);
            mip_info.height = std::max((mip_info.height + 3) / 4, 1U);
        }
    }

    const vk::DescriptorBufferInfo params_buffer_info{
        .buffer = stream_buffer.Handle(),
        .offset = stream_buffer.Copy(&params, sizeof(params), instance.UniformMinAlignment()),
        .range = sizeof(params),
    };

    const auto staging = runtime.GetStagingPool().Request(info.guest_size, MemoryType::DeviceLocal);

    scheduler.EndRendering();
    runtime.FlushBarriers();

    const vk::DescriptorBufferInfo tiled_buffer_info{
        .buffer = in_buffer->Handle(),
        .offset = in_offset,
        .range = info.guest_size,
    };
    const vk::DescriptorBufferInfo linear_buffer_info{
        .buffer = staging.buffer->Handle(),
        .offset = staging.offset,
        .range = info.guest_size,
    };
    const auto dim_x = static_cast<u32>((info.guest_size / (info.num_bits / 8)) / 64);
    // engine: recorded with copies of the descriptor infos (threaded recording).
    RecordTilingDispatch(GetTilingPipeline(info, false), tiled_buffer_info, linear_buffer_info,
                         params_buffer_info, dim_x);
    // engine: the source may be the arena (BB_PREUPLOAD), which later uploads write: a copy into
    // it must wait for this read.
    runtime.AccessBuffer(in_buffer, in_offset, info.guest_size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);

    runtime.AccessBuffer(staging.buffer, staging.offset, info.guest_size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);

    return {staging.buffer, staging.offset};
}

vk::Pipeline TileManager::GetTranscodePipeline(u32 kind) {
    // B4S, 2026-12-08 (B4S_TRANSCODE_ASYNC): made on its own thread (TranscodeReady let the image be transcoded).
    if (transcode_build && transcode_build->ready[kind].load(std::memory_order_acquire)) {
        return transcode_build->pipelines[kind];
    }
    if (transcode_pipelines[kind]) {
        return *transcode_pipelines[kind];
    }
    auto [result, pipeline] = MakeTranscodePipeline(instance.GetDevice(), *pl_layout, kind);
    ASSERT_MSG(result == vk::Result::eSuccess, "Transcode pipeline creation failed {}", vk::to_string(result));
    transcode_pipelines[kind] = std::move(pipeline);
    return *transcode_pipelines[kind];
}

std::pair<const Buffer*, u64> TileManager::TranscodeImage(const VideoCore::Buffer* in_buffer, u64 in_offset,
                                                          const ImageInfo& info, u64 skip) {
    // The shader and its variant (bc45: bit 0 SNORM, bit 1 two channels) for the guest format.
    u32 kind = 0, variant = 0;
    switch (info.pixel_format) {
    case vk::Format::eBc4SnormBlock:
        variant = 1;
        break;
    case vk::Format::eBc5UnormBlock:
        variant = 2;
        break;
    case vk::Format::eBc5SnormBlock:
        variant = 3;
        break;
    case vk::Format::eBc1RgbaUnormBlock:
    case vk::Format::eBc1RgbaSrgbBlock:
        kind = 1;
        break;
    case vk::Format::eBc2UnormBlock:
    case vk::Format::eBc2SrgbBlock:
        kind = 2;
        break;
    case vk::Format::eBc3UnormBlock:
    case vk::Format::eBc3SrgbBlock:
        kind = 3;
        break;
    case vk::Format::eBc7UnormBlock:
    case vk::Format::eBc7SrgbBlock:
        kind = 4;
        break;
    default: // BC4 UNORM
        break;
    }
    struct Params {
        u32 num_blocks;
        u32 src_offset; ///< in words, from the source binding's (aligned) offset
        u32 dst_offset; ///< in words, from the destination binding's offset
        u32 variant;
    };
    const u64 block_bytes = info.num_bits / 8; // 8 or 16 (BC and EAC/ETC2 alike)
    const u64 begin = std::min<u64>(skip, info.guest_size) / block_bytes * block_bytes;
    const u64 size = (info.guest_size - begin) / block_bytes * block_bytes;
    const u64 align = std::max<u64>(instance.StorageMinAlignment(), 4);
    const auto staging =
        runtime.GetStagingPool().Request(info.guest_size, MemoryType::DeviceLocal, align);
    if (size == 0) {
        return {staging.buffer, staging.offset};
    }
    // Storage buffer bindings start at aligned offsets; the shader skips the words up to the blocks.
    const u64 src_at = in_offset + begin, dst_at = staging.offset + begin;
    const u64 src_base = src_at / align * align, dst_base = dst_at / align * align;
    if ((src_at - src_base) % 4 != 0) {
        LOG_ERROR(Render_Vulkan, "TranscodeImage: {:#x} at buffer offset {:#x}, not a multiple of 4: not transcoded",
                  info.guest_address, src_at);
        return {staging.buffer, staging.offset};
    }
    const Params params{
        .num_blocks = static_cast<u32>(size / block_bytes),
        .src_offset = static_cast<u32>((src_at - src_base) / 4),
        .dst_offset = static_cast<u32>((dst_at - dst_base) / 4),
        .variant = variant,
    };
    const vk::DescriptorBufferInfo params_buffer_info{
        .buffer = stream_buffer.Handle(),
        .offset = stream_buffer.Copy(&params, sizeof(params), instance.UniformMinAlignment()),
        .range = sizeof(params),
    };

    scheduler.EndRendering();
    runtime.FlushBarriers();

    const vk::DescriptorBufferInfo src_buffer_info{
        .buffer = in_buffer->Handle(),
        .offset = src_base,
        .range = src_at - src_base + size,
    };
    const vk::DescriptorBufferInfo dst_buffer_info{
        .buffer = staging.buffer->Handle(),
        .offset = dst_base,
        .range = dst_at - dst_base + size,
    };
    // One thread per 4x4 block, 64 a group (the tiling layout: source, destination, parameters).
    RecordTilingDispatch(GetTranscodePipeline(kind), src_buffer_info, dst_buffer_info, params_buffer_info,
                         (params.num_blocks + 63) / 64);
    runtime.AccessBuffer(in_buffer, src_at, size, vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
    runtime.AccessBuffer(staging.buffer, dst_at, size, vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);
    TexMem::NoteTranscodeUpload(params.num_blocks);
    return {staging.buffer, staging.offset};
}

void TileManager::TileImage(Image& in_image, std::span<vk::BufferImageCopy> buffer_copies,
                            const VideoCore::Buffer* out_buffer, u64 out_offset) {
    const auto& info = in_image.info;
    if (!info.props.is_tiled) {
        for (auto& copy : buffer_copies) {
            copy.bufferOffset += out_offset;
        }
        runtime.DownloadImage(&in_image, out_buffer, buffer_copies);
        return;
    }

    TilingInfo params{};
    params.bank_swizzle = info.bank_swizzle;
    params.micro_tiled_mips = info.micro_tiled_mips;
    params.num_mips = static_cast<u32>(buffer_copies.size());
    for (u32 mip = 0; mip < params.num_mips; ++mip) {
        auto& mip_info = params.mips[mip];
        mip_info = info.mips_layout[mip];
        if (info.props.is_block) {
            mip_info.pitch = std::max((mip_info.pitch + 3) / 4, 1U);
            mip_info.height = std::max((mip_info.height + 3) / 4, 1U);
        }
    }

    const vk::DescriptorBufferInfo params_buffer_info{
        .buffer = stream_buffer.Handle(),
        .offset = stream_buffer.Copy(&params, sizeof(params), instance.UniformMinAlignment()),
        .range = sizeof(params),
    };

    const auto staging = runtime.GetStagingPool().Request(info.guest_size, MemoryType::DeviceLocal);
    for (auto& copy : buffer_copies) {
        copy.bufferOffset += staging.offset;
    }

    runtime.DownloadImage(&in_image, staging.buffer, buffer_copies);
    runtime.FlushBarriers();

    const vk::DescriptorBufferInfo tiled_buffer_info{
        .buffer = out_buffer->Handle(),
        .offset = out_offset,
        .range = info.guest_size,
    };
    const vk::DescriptorBufferInfo linear_buffer_info{
        .buffer = staging.buffer->Handle(),
        .offset = staging.offset,
        .range = info.guest_size,
    };
    const auto dim_x = static_cast<u32>((info.guest_size / (info.num_bits / 8)) / 64);
    // engine: recorded with copies of the descriptor infos (threaded recording).
    RecordTilingDispatch(GetTilingPipeline(info, true), tiled_buffer_info, linear_buffer_info,
                         params_buffer_info, dim_x);

    runtime.AccessBuffer(out_buffer, out_offset, info.guest_size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);
}

} // namespace VideoCore
