// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <ranges>
#include <string>
#include <thread>
#include <unordered_set>

#include "bbport_cache_guard.h"
#include "bbport_ndraw.h"
#include "bbport_pm4_fast.h"
#include "common/elf_info.h"
#include "common/hash.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/b4s_shader_flags.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/b4s_a2m.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/motion_history.h"
#include "video_core/renderer_vulkan/vk_draw_prep.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "bbport_toggles.h"
#include "bbport_settings.h"
#include "bbport_sections.h"
#include "bbport_select_memo_sharps.h"
#include "shader_recompiler/frontend/fetch_shader.h"

// B4S B4S_SELECT_MEMO: a register's word in Regs::reg_array (as regs.cpp's GFX6_3D_REG_INDEX).
#define B4S_MEMO_REG(field) u32(offsetof(AmdGpu::Regs, field) / sizeof(u32))

namespace Vulkan {

using Shader::HwStage;
using Shader::Output;
using Shader::SwStage;

constexpr static auto SpirvVersion1_6 = 0x00010600U;

// B4S, 2026-12-10: the constructor has loaded the shader cache (warm-up, recipe prebuild, driver cache). The launcher's
// ShaderPrepare (b4s/shader_prepare.c nativeCacheReady) reads the cache folder and writes the recipe only after that.
namespace {
std::atomic<bool> g_shader_cache_ready{false};
} // namespace

extern "C" int bbgpu_shader_cache_ready(void) {
    return g_shader_cache_ready.load(std::memory_order_acquire) ? 1 : 0;
}

/// B4S: whether a selection's stages are in the slot layout (nDraw native). Such pipelines, their permutations'
/// metas and SPIR-V are not stored in the shader cache (vk_pipeline_serialization.cpp RegisterShaderMeta).
static bool AnySlotStage(const PipelineSelection& selection) {
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        if (selection.infos[i] && selection.runtime_infos[i].slot_layout.Enabled()) {
            return true;
        }
    }
    return false;
}

constexpr static std::array DescriptorHeapSizes = {
    vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer, 512},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampledImage, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 1024},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampler, 1024},
};

static u32 MapOutputs(std::span<Shader::OutputMap, 3> outputs, const AmdGpu::VsOutputControl& ctl) {
    u32 num_outputs = 0;

    if (ctl.vs_out_misc_enable) {
        auto& misc_vec = outputs[num_outputs++];
        misc_vec[0] = ctl.use_vtx_point_size ? Output::PointSize : Output::None;
        misc_vec[1] = ctl.use_vtx_edge_flag
                          ? Output::EdgeFlag
                          : (ctl.use_vtx_gs_cut_flag ? Output::GsCutFlag : Output::None);
        misc_vec[2] =
            ctl.use_vtx_kill_flag
                ? Output::KillFlag
                : (ctl.use_vtx_render_target_idx ? Output::RenderTargetIndex : Output::None);
        misc_vec[3] = ctl.use_vtx_viewport_idx ? Output::ViewportIndex : Output::None;
    }

    if (ctl.vs_out_ccdist0_enable) {
        auto& ccdist0 = outputs[num_outputs++];
        ccdist0[0] = ctl.IsClipDistEnabled(0)
                         ? Output::ClipDist0
                         : (ctl.IsCullDistEnabled(0) ? Output::CullDist0 : Output::None);
        ccdist0[1] = ctl.IsClipDistEnabled(1)
                         ? Output::ClipDist1
                         : (ctl.IsCullDistEnabled(1) ? Output::CullDist1 : Output::None);
        ccdist0[2] = ctl.IsClipDistEnabled(2)
                         ? Output::ClipDist2
                         : (ctl.IsCullDistEnabled(2) ? Output::CullDist2 : Output::None);
        ccdist0[3] = ctl.IsClipDistEnabled(3)
                         ? Output::ClipDist3
                         : (ctl.IsCullDistEnabled(3) ? Output::CullDist3 : Output::None);
    }

    if (ctl.vs_out_ccdist1_enable) {
        auto& ccdist1 = outputs[num_outputs++];
        ccdist1[0] = ctl.IsClipDistEnabled(4)
                         ? Output::ClipDist4
                         : (ctl.IsCullDistEnabled(4) ? Output::CullDist4 : Output::None);
        ccdist1[1] = ctl.IsClipDistEnabled(5)
                         ? Output::ClipDist5
                         : (ctl.IsCullDistEnabled(5) ? Output::CullDist5 : Output::None);
        ccdist1[2] = ctl.IsClipDistEnabled(6)
                         ? Output::ClipDist6
                         : (ctl.IsCullDistEnabled(6) ? Output::CullDist6 : Output::None);
        ccdist1[3] = ctl.IsClipDistEnabled(7)
                         ? Output::ClipDist7
                         : (ctl.IsCullDistEnabled(7) ? Output::CullDist7 : Output::None);
    }

    return num_outputs;
}

const Shader::RuntimeInfo& PipelineCache::BuildRuntimeInfo(PipelineSelection& sel, HwStage stage,
                                                             SwStage l_stage) {
    auto& info = sel.runtime_infos[u32(l_stage)];
    const auto& regs = (*sel.regs);
    const auto BuildCommon = [&](const auto& program) {
        info.props.num_user_data = program.settings.num_user_regs;
        info.props.num_input_vgprs = program.settings.vgpr_comp_cnt;
        info.props.num_allocated_vgprs = program.NumVgprs();
        info.props.fp_denorm_mode32 = program.settings.fp_denorm_mode32;
        info.props.fp_denorm_mode16_64 = program.settings.fp_denorm_mode64;
        info.props.fp_round_mode32 = program.settings.fp_round_mode32;
        info.props.fp_round_mode16_64 = program.settings.fp_round_mode64;
    };
    info.Initialize(stage, l_stage);
    switch (stage) {
    case HwStage::Local: {
        BuildCommon(regs.ls_program);
        Shader::TessellationDataConstantBuffer tess_constants{};
        const auto* hull_info = sel.infos[u32(SwStage::TessellationControl)];
        hull_info->ReadTessConstantBuffer(tess_constants);
        info.hw.ls.ls_stride = tess_constants.ls_stride;
        break;
    }
    case HwStage::Hull:
        BuildCommon(regs.hs_program);
        break;
    case HwStage::Export:
        BuildCommon(regs.es_program);
        info.hw.es.vertex_data_size = regs.vgt_esgs_ring_itemsize;
        break;
    case HwStage::Geometry: {
        BuildCommon(regs.gs_program);
        info.hw.gs.num_outputs = MapOutputs(info.hw.gs.outputs, regs.vs_output_control);
        info.hw.gs.output_vertices = regs.vgt_gs_max_vert_out;
        info.hw.gs.num_invocations =
            regs.vgt_gs_instance_cnt.IsEnabled() ? regs.vgt_gs_instance_cnt.count : 1;
        if (regs.stage_enable.raw == AmdGpu::ShaderStageEnable::LsHsEsGs) {
            info.hw.gs.in_primitive = [&]() {
                switch (regs.tess_config.topology) {
                case AmdGpu::TessellationTopology::Point:
                    return AmdGpu::PrimitiveType::PointList;
                case AmdGpu::TessellationTopology::Line:
                    return AmdGpu::PrimitiveType::LineList;
                case AmdGpu::TessellationTopology::TriangleCw:
                case AmdGpu::TessellationTopology::TriangleCcw:
                    return AmdGpu::PrimitiveType::TriangleList;
                default:
                    UNREACHABLE();
                }
            }();
        } else {
            info.hw.gs.in_primitive = regs.primitive_type;
        }
        for (u32 stream_id = 0; stream_id < Shader::GsMaxOutputStreams; ++stream_id) {
            info.hw.gs.out_primitive[stream_id] =
                regs.vgt_gs_out_prim_type.GetPrimitiveType(stream_id);
        }
        info.hw.gs.in_vertex_data_size = regs.vgt_esgs_ring_itemsize;
        info.hw.gs.out_vertex_data_size = regs.vgt_gs_vert_itemsize[0];
        info.hw.gs.mode = regs.vgt_gs_mode.mode;
        const auto params_vc = AmdGpu::GetParams(regs.vs_program);
        info.hw.gs.vs_copy = params_vc.code;
        info.hw.gs.vs_copy_hash = params_vc.hash;
        DumpShader(info.hw.gs.vs_copy, info.hw.gs.vs_copy_hash, Shader::HwStage::Vertex, 0,
                   "copy.bin");
        break;
    }
    case HwStage::Vertex: {
        BuildCommon(regs.vs_program);
        info.hw.vs.user_clip_plane_mask = regs.clipper_control.user_clip_plane_enable;
        info.hw.vs.num_outputs = MapOutputs(info.hw.vs.outputs, regs.vs_output_control);
        info.hw.vs.emulate_depth_negative_one_to_one =
            !instance.IsDepthClipControlSupported() &&
            regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW;
        info.hw.vs.clip_disable = regs.IsClipDisabled();
        info.hw.vs.motion_vectors = sel.motion;
        break;
    }
    case HwStage::Fragment: {
        BuildCommon(regs.ps_program);
        info.hw.fs.en_flags = regs.ps_input_ena;
        info.hw.fs.addr_flags = regs.ps_input_addr;
        info.hw.fs.num_inputs = regs.num_interp;
        info.hw.fs.front_face_all_bits = regs.barycentric_control.front_face_all_bits;
        info.hw.fs.num_samples =
            regs.ps_input_addr.sample_coverage_ena && regs.ps_input_ena.sample_coverage_ena &&
                    !AmdGpu::BbNoMsaa()
                ? regs.aa_config.NumSamples()
                : 1;
        info.hw.fs.z_export_format = regs.z_export_format;
        info.hw.fs.motion_vectors = sel.motion;
        // B4S_A2M (b4s_a2m.h): alpha-to-mask as a test in the shader when the host draws one sample;
        // with the game's MSAA on, RefreshGraphicsKey asks for Vulkan's alpha-to-coverage instead.
        if (AmdGpu::BbNoMsaa()) {
            info.hw.fs.b4s_a2m = B4sA2m::State(regs, profile.b4s_shader_flags);
        }
        u8 stencil_ref_export_enable = regs.depth_shader_control.stencil_op_val_export_enable |
                                       regs.depth_shader_control.stencil_test_val_export_enable;
        info.hw.fs.mrtz_mask = regs.depth_shader_control.z_export_enable |
                               (stencil_ref_export_enable << 1) |
                               (regs.depth_shader_control.mask_export_enable << 2) |
                               (regs.depth_shader_control.coverage_to_mask_enable << 3);
        const auto& cb0_blend = regs.blend_control[0];
        if (cb0_blend.enable) {
            info.hw.fs.dual_source_blending =
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_dst_factor) ||
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_src_factor);
            if (cb0_blend.separate_alpha_blend) {
                info.hw.fs.dual_source_blending |=
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_dst_factor) ||
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_src_factor);
            }
        } else {
            info.hw.fs.dual_source_blending = false;
        }
        const auto& ps_inputs = regs.ps_inputs;
        for (u32 i = 0; i < regs.num_interp; i++) {
            info.hw.fs.inputs[i] = {
                .param_index = u8(ps_inputs[i].input_offset),
                .is_default = bool(ps_inputs[i].use_default),
                .is_flat = bool(ps_inputs[i].flat_shade),
                .default_value = u8(ps_inputs[i].default_value),
            };
        }
        for (u32 i = 0; i < Shader::MaxColorBuffers; i++) {
            info.hw.fs.color_buffers[i] = sel.graphics_key.color_buffers[i];
        }
        // Lowered user clip planes ride the same emulation path as guest-exported distances, so
        // the fragment side arms whenever the hardware vertex stage lowers them, keeping its input
        // locations in sync with the shifted vertex outputs.
        const bool lowers_user_clip_planes =
            regs.clipper_control.user_clip_plane_enable &&
            !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Geometry));
        info.hw.fs.clip_distance_emulation =
            ((regs.vs_output_control.clip_distance_enable &&
              !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Local))) ||
             lowers_user_clip_planes) &&
            profile.needs_clip_distance_emulation;
        break;
    }
    case HwStage::Compute: {
        const auto& cs_pgm = liverpool->GetCsRegs();
        info.props.num_user_data = cs_pgm.settings.num_user_regs;
        info.props.num_allocated_vgprs = cs_pgm.settings.num_vgprs * 4;
        info.props.fp_denorm_mode32 = cs_pgm.settings.fp_denorm_mode32;
        info.props.fp_denorm_mode16_64 = cs_pgm.settings.fp_denorm_mode64;
        info.props.fp_round_mode32 = cs_pgm.settings.fp_round_mode32;
        info.props.fp_round_mode16_64 = cs_pgm.settings.fp_round_mode64;
        info.hw.cs.workgroup_size = {cs_pgm.num_thread_x.full, cs_pgm.num_thread_y.full,
                                     cs_pgm.num_thread_z.full};
        info.hw.cs.tgid_enable = {cs_pgm.IsTgidEnabled(0), cs_pgm.IsTgidEnabled(1),
                                  cs_pgm.IsTgidEnabled(2)};
        info.hw.cs.shared_memory_size = cs_pgm.SharedMemSize();
        break;
    }
    default:
        break;
    }
    switch (l_stage) {
    case SwStage::Vertex:
        info.sw.vs.step_rate_0 = regs.vgt_instance_step_rate_0;
        info.sw.vs.step_rate_1 = regs.vgt_instance_step_rate_1;
        info.sw.vs.vertex_sgpr_offset = sel.draw_indirect_params.vertex_sgpr_offset;
        info.sw.vs.instance_sgpr_offset = sel.draw_indirect_params.instance_sgpr_offset;
        info.sw.vs.tess_emulated_primitive =
            regs.primitive_type == AmdGpu::PrimitiveType::RectList ||
            regs.primitive_type == AmdGpu::PrimitiveType::QuadList;
        break;
    case SwStage::TessellationControl: {
        info.sw.tcs.num_input_control_points = regs.ls_hs_config.hs_input_control_points;
        info.sw.tcs.num_threads = regs.ls_hs_config.hs_output_control_points;
        info.sw.tcs.tess_type = regs.tess_config.type;
        info.sw.tcs.offchip_lds_enable = regs.hs_program.settings.oc_lds_en;
        break;
    }
    case SwStage::TessellationEval: {
        info.sw.tes.tess_type = regs.tess_config.type;
        info.sw.tes.tess_topology = regs.tess_config.topology;
        info.sw.tes.tess_partitioning = regs.tess_config.partitioning;
        break;
    }
    default:
        break;
    }
    return info;
}

// Defined before the constructor: libc++ needs the complete type where ~unique_ptr is
// instantiated (the constructor's cleanup path).
/// engine BB_ASYNC_PIPELINES: worker threads creating graphics pipelines (the driver's compile,
/// vkCreateGraphicsPipelines, with its own VkPipelineCache synchronization). Jobs run in order.
class PipelineCompiler {
public:
    explicit PipelineCompiler(u32 threads) {
        for (u32 i = 0; i < threads; ++i) {
            workers.emplace_back([this] { Run(); });
        }
    }
    ~PipelineCompiler() {
        {
            std::scoped_lock lk{mutex};
            stop = true;
        }
        cv.notify_all();
        for (auto& worker : workers) {
            worker.join();
        }
    }
    /// B4S, 2026-12-08: `front`: ahead of the jobs queued (a translation, which the draw's pipeline waits for).
    void Submit(std::function<void()> job, bool front = false) {
        {
            std::scoped_lock lk{mutex};
            if (front) {
                jobs.push_front(std::move(job));
            } else {
                jobs.push_back(std::move(job));
            }
        }
        cv.notify_one();
    }
    bool IsIdle() {
        std::scoped_lock lk{mutex};
        return jobs.empty() && active_workers == 0;
    }

private:
    void Run() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock lk{mutex};
                cv.wait(lk, [&] { return stop || !jobs.empty(); });
                if (jobs.empty()) {
                    return; // stopping, every job done
                }
                job = std::move(jobs.front());
                jobs.pop_front();
                ++active_workers;
            }
            job();
            {
                std::scoped_lock lk{mutex};
                --active_workers;
            }
        }
    }
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::function<void()>> jobs;
    std::vector<std::thread> workers;
    u32 active_workers = 0;
    bool stop = false;
};

// B4S B4S_SELECT_MEMO (shim/bbport_select_memo.h, docs/research/native-engine-2026-12-10.md §6). Defined before the
// constructor, like PipelineCompiler: the unique_ptr's destructor needs the complete type there.
struct PipelineCache::SelectMemo {
    struct Entry {
        const GraphicsPipeline* pipeline = nullptr;
        std::array<const Program*, MaxShaderStages> programs{};
    };
    /// A fetch shader's parse, by code address, with the code it was parsed from (compared on every use: a scene
    /// may load other code at the same address).
    struct Fetch {
        std::vector<u32> code;
        Shader::Gcn::FetchShaderData data;
    };
    BbSelectMemo::Mode mode = BbSelectMemo::Mode::Off;
    /// B4S_SELECT_MEMO_NATIVE (default 1): nDraw native draws (B4S_NDRAW_NATIVE) ask the memo too; 0: they keep the
    /// regular selection (an A/B of the memo on native draws alone).
    bool native = true;
    BbSelectMemo::StateHash state;
    BbSelectMemo::Table<Entry> table;
    BbSelectMemo::Stats stats;
    std::unordered_map<const u32*, Fetch> fetches;
    u32 report_frame = 0;
    u32 differences_told = 0;
};

/// What MemoKey found for one selection.
struct PipelineCache::MemoProbe {
    bool keyed = false;
    BbSelectMemo::Key key{};
    std::array<const Program*, MaxShaderStages> programs{};
    /// Per stage, the program Info's slot-layout state when keyed (GetSlotState reads it; a translation in the
    /// regular path may change it, and then the result is not stored under this key).
    std::array<std::pair<u64, bool>, MaxShaderStages> slot_state{};
};

namespace {
/// B4S_SELECT_MEMO's clock: the generic timer's raw count on arm64 (BbSections::Now), steady_clock elsewhere.
u64 MemoNow() {
#if defined(__aarch64__)
    return BbSections::Now();
#else
    return u64(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}
double MemoTicksPerUs() {
#if defined(__aarch64__)
    return BbSections::TicksPerSecond(0.0) / 1e6;
#else
    using Period = std::chrono::steady_clock::period;
    return double(Period::den) / double(Period::num) / 1e6;
#endif
}

} // namespace

PipelineCache::PipelineCache(const Instance& instance_, Scheduler& scheduler_,
                             AmdGpu::Liverpool* liverpool_, u32 sparse_page_shift)
    : instance{instance_}, scheduler{scheduler_}, liverpool{liverpool_},
      desc_heap{instance, scheduler.GetWorkSemaphore(), DescriptorHeapSizes} {
    sel.regs = &liverpool->regs;
    // B4S B4S_SELECT_MEMO (docs/research/native-engine-2026-12-10.md §6): unset or 0 leaves select_memo null, and the
    // selection exactly as before.
    if (const auto mode = BbSelectMemo::ParseMode(std::getenv("B4S_SELECT_MEMO")); mode != BbSelectMemo::Mode::Off) {
        select_memo = std::make_unique<SelectMemo>();
        select_memo->mode = mode;
        if (const char* native = std::getenv("B4S_SELECT_MEMO_NATIVE"); native && native[0] == '0') {
            select_memo->native = false;
        }
        auto& state = select_memo->state;
        // Every context register, the pixel and vertex shaders' program registers (their blocks), the uconfig block
        // of the primitive type; then the words no selection reads that change from draw to draw.
        state.Track(AmdGpu::Regs::ContextRegWordOffset, 0x400);
        state.Track(B4S_MEMO_REG(ps_program), sizeof(AmdGpu::ShaderProgram) / sizeof(u32));
        state.Track(B4S_MEMO_REG(vs_program), sizeof(AmdGpu::ShaderProgram) / sizeof(u32));
        state.Track(B4S_MEMO_REG(primitive_type), 1);
        constexpr u32 UserDataWords = sizeof(AmdGpu::UserData) / sizeof(u32);
        state.Exclude(B4S_MEMO_REG(ps_program.user_data), UserDataWords); // MemoKey reads what they point to
        state.Exclude(B4S_MEMO_REG(vs_program.user_data), UserDataWords);
        state.Exclude(B4S_MEMO_REG(index_offset));
        state.Exclude(B4S_MEMO_REG(index_base_address), sizeof(AmdGpu::IndexBufferBase) / sizeof(u32));
        state.Exclude(B4S_MEMO_REG(draw_initiator));
        state.Exclude(B4S_MEMO_REG(index_size));
        state.Exclude(B4S_MEMO_REG(max_index_size));
        state.Exclude(B4S_MEMO_REG(index_buffer_type));
        state.Exclude(B4S_MEMO_REG(num_indices));
        state.Exclude(B4S_MEMO_REG(num_instances));
        std::printf("GPU: pipeline selection memo (B4S_SELECT_MEMO=%s): draws without a prepared pipeline take the "
                    "pipeline by the identity of the registers, programs, sharps and fetch shader the selection "
                    "reads (%zu register blocks compared per key)%s%s\n",
                    BbSelectMemo::ModeName(mode), state.Blocks(),
                    select_memo->native ? "" : "; nDraw native draws keep the regular selection (B4S_SELECT_MEMO_NATIVE=0)",
                    mode == BbSelectMemo::Mode::Check ? "; check: every hit is compared with the regular selection, "
                                                        "whose pipeline is drawn with"
                                                      : "");
        std::fflush(stdout);
    }
    const auto& vk12_props = instance.GetVk12Properties();
    profile = Shader::Profile{
        .max_viewport_width = instance.GetMaxViewportWidth(),
        .max_viewport_height = instance.GetMaxViewportHeight(),
        .max_shared_memory_size = instance.MaxComputeSharedMemorySize(),
        .supported_spirv = SpirvVersion1_6,
        .subgroup_size = instance.SubgroupSize(),
        .sparse_page_shift = sparse_page_shift,
        .support_int8 = instance.IsShaderInt8Supported(),
        .support_int16 = instance.IsShaderInt16Supported(),
        .support_int64 = instance.IsShaderInt64Supported(),
        .support_float16 = instance.IsShaderFloat16Supported(),
        .support_float64 = instance.IsShaderFloat64Supported(),
        .supports_denorm_behavior_independence =
            vk12_props.denormBehaviorIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .supports_rounding_mode_independence =
            vk12_props.roundingModeIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .support_fp16_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat16),
        .support_fp16_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat16),
        .support_fp16_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat16),
        .support_fp32_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat32),
        .support_fp32_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat32),
        .support_fp32_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat32),
        .support_fp64_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat64),
        .support_fp64_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat64),
        .support_fp64_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat64),
        .support_fp16_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat16),
        .support_fp32_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat32),
        .support_fp64_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat64),
        .supports_image_load_store_lod = instance_.IsImageLoadStoreLodSupported(),
        .supports_native_cube_calc = instance_.IsAmdGcnShaderSupported(),
        .supports_trinary_minmax = instance_.IsAmdShaderTrinaryMinMaxSupported(),
        .supports_buffer_fp32_atomic_min_max =
            instance_.IsShaderAtomicFloatBuffer32MinMaxSupported(),
        .supports_image_fp32_atomic_min_max = instance_.IsShaderAtomicFloatImage32MinMaxSupported(),
        .supports_buffer_int64_atomics = instance_.IsBufferInt64AtomicsSupported(),
        .supports_shared_int64_atomics = instance_.IsSharedInt64AtomicsSupported(),
        .supports_workgroup_explicit_memory_layout =
            instance_.IsWorkgroupMemoryExplicitLayoutSupported(),
        .supports_amd_shader_explicit_vertex_parameter =
            instance_.IsAmdShaderExplicitVertexParameterSupported(),
        .supports_fragment_shader_barycentric = instance_.IsFragmentShaderBarycentricSupported(),
        .supports_shader_subgroup_clock = instance_.IsShaderSubgroupClockSupported(),
        .needs_manual_interpolation = instance.IsFragmentShaderBarycentricSupported() &&
                                      instance.GetDriverID() == vk::DriverId::eNvidiaProprietary,
        // engine: older NVIDIA (Pascal) has no barycentrics; BB_INTERP_INT_FIX=0/1 overrides.
        .needs_integer_interpolation_fix = [&] {
            if (const char* env = std::getenv("BB_INTERP_INT_FIX")) {
                return env[0] == '1';
            }
            return !instance.IsFragmentShaderBarycentricSupported() &&
                   instance.GetDriverID() == vk::DriverId::eNvidiaProprietary;
        }(),
        .needs_lds_barriers = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ||
                              instance.GetDriverID() == vk::DriverId::eMesaKosmickrisp,
        .needs_buffer_offsets = instance.StorageMinAlignment() > 4,
        .needs_unorm_fixup = instance.GetDriverID() == vk::DriverId::eMesaKosmickrisp,
        .needs_clip_distance_emulation = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary,
        .supports_shader_stencil_export = instance_.IsShaderStencilExportSupported(),
    };
    // B4S: GCN NaN rules by default; B4S_SHADER_NANSAFE / NANVIS / INVARIANT change the set
    // (shader_recompiler/b4s_shader_flags.h). The same function sets b4s-shaderc's.
    profile.b4s_shader_flags = Shader::B4sShaderFlagsFromEnv();
    // B4S, 2026-12-07 (docs/research/adreno6xx-menu-hang.md): pixel shaders without subgroup operations where the
    // device has none in fragment shaders (B4S_FRAG_SUBGROUP=auto|off|on). Before the cache folder is named.
    {
        const bool device_has = instance.IsFragmentSubgroupSupported();
        const auto mode = Shader::B4sFragSubgroupModeFromEnv();
        const bool without = Shader::B4sSetNoFragSubgroups(device_has);
        std::printf("Shaders: pixel shaders %s subgroup operations (B4S_FRAG_SUBGROUP=%s; the GPU %s them in "
                    "fragment shaders)%s\n",
                    without ? "without" : "with",
                    mode == Shader::B4sFragSubgroupMode::Off  ? "off"
                    : mode == Shader::B4sFragSubgroupMode::On ? "on"
                                                              : "auto",
                    device_has ? "offers" : "does not offer",
                    without ? ": s_wqm_b64 as the identity, cache folder suffix -nfsg" : "");
        std::fflush(stdout);
    }
    // B4S, 2026-12-09 (docs/research/effect-flood-2026-12-09.md): NaN in colour exports to UNORM/SNORM/SRGB targets
    // turned into 0 as GCN's colour buffer does (B4S_NAN_EXPORT=auto|on|off; auto: Arm GPUs). Before the cache folder
    // is named.
    {
        const auto mode = Shader::B4sNanExportModeFromEnv();
        const bool on = Shader::B4sSetNanExport(instance.GetVendorID());
        const char* vis = std::getenv("B4S_SHADER_NANVIS");
        std::printf("Shaders: NaN in fixed-point colour exports %s (B4S_NAN_EXPORT=%s; %s GPU%s)%s\n",
                    on ? "becomes 0 as on GCN" : "left to the driver",
                    mode == Shader::B4sNanExportMode::Off  ? "off"
                    : mode == Shader::B4sNanExportMode::On ? "on"
                                                           : "auto",
                    instance.GetVendorID() == Shader::B4sVendorArm ? "an Arm" : "not an Arm",
                    vis && vis[0] == '1' ? ", B4S_SHADER_NANVIS=1" : "", on ? ", cache folder suffix -nx" : "");
        std::fflush(stdout);
    }
    // B4S, 2026-12-10 (round 3, docs/research/native-engine-2026-12-10.md §10): B4S_SLOT_CB_CHECK=0, slot-layout
    // constant-buffer reads without the shader's bounds check (an A/B). Before the cache folder is named.
    if (Shader::B4sSetSlotCbUnchecked()) {
        std::printf("Shaders: slot-layout constant-buffer reads without the shader's bounds check (B4S_SLOT_CB_CHECK=0; "
                    "%s), cache folder suffix -ncb\n",
                    instance.IsNullDescriptorSupported()
                        ? "VK_EXT_robustness2: a read past the bound range returns zero, as the check did"
                        : "no VK_EXT_robustness2: a read past the bound range is unspecified");
        std::fflush(stdout);
    }
    // B4S, 2026-12-08 (docs/research/opt-plan-A-stutter.md L2 d): what the driver reports for
    // VK_EXT_graphics_pipeline_library (fast-linked pipelines from precompiled stages). Not used yet; the line says
    // whether it could be.
    {
        const auto physical = instance.GetPhysicalDevice();
        bool has_gpl = false;
        if (auto [ext_result, extensions] = physical.enumerateDeviceExtensionProperties();
            ext_result == vk::Result::eSuccess) {
            for (const auto& extension : extensions) {
                has_gpl |= std::strcmp(extension.extensionName.data(),
                                       VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) == 0;
            }
        }
        bool feature = false, fast_linking = false, independent_interpolation = false;
        if (has_gpl) {
            const auto features = physical.getFeatures2<vk::PhysicalDeviceFeatures2,
                                                        vk::PhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>();
            feature = features.get<vk::PhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>().graphicsPipelineLibrary;
            const auto properties = physical.getProperties2<vk::PhysicalDeviceProperties2,
                                                            vk::PhysicalDeviceGraphicsPipelineLibraryPropertiesEXT>();
            const auto& gpl = properties.get<vk::PhysicalDeviceGraphicsPipelineLibraryPropertiesEXT>();
            fast_linking = gpl.graphicsPipelineLibraryFastLinking;
            independent_interpolation = gpl.graphicsPipelineLibraryIndependentInterpolationDecoration;
        }
        std::printf("GPU: VK_EXT_graphics_pipeline_library %s (feature %s, fast linking %s, independent "
                    "interpolation decoration %s); not used by the renderer\n",
                    has_gpl ? "offered" : "not offered", feature ? "yes" : "no", fast_linking ? "yes" : "no",
                    independent_interpolation ? "yes" : "no");
        std::fflush(stdout);
    }
    if (profile.b4s_shader_flags != Shader::B4sDefaultShaderFlags) {
        LOG_INFO(Render_Vulkan, "Shader translation set {:#x} (B4S_SHADER_*; default {:#x}): cache folder {}",
                 profile.b4s_shader_flags, Shader::B4sDefaultShaderFlags,
                 Shader::B4sShaderCacheSuffix(profile.b4s_shader_flags));
    }
    // B4S: the start-up guard (bbport_cache_guard.h): a marker from here until the driver cache is loaded below. A
    // marker left by the previous start means it died in the warm-up or the driver cache load (a cache the driver
    // crashes on, or the app closed while loading): that start's cache folder and pipeline.bin go aside as *.bad
    // and this start begins with an empty cache. The folder name is DataBase::Open's.
    const auto cache_dir = Common::FS::GetUserPath(Common::FS::PathType::CacheDir);
    {
        const auto archive =
            cache_dir / (std::string{Common::ElfInfo::Instance().GameSerial()} +
                         Shader::B4sShaderCacheSuffix(Shader::B4sShaderFlagsFromEnv()));
        std::string aside;
        if (BbCacheGuard::Begin(cache_dir, archive, cache_dir / "pipeline.bin", &aside)) {
            std::printf("Shaders: the previous start died while loading the shader cache (warm-up or driver cache): "
                        "set aside (%s), starting with an empty cache\n",
                        aside.c_str());
            std::fflush(stdout);
        }
    }
    // B4S B4S_NDRAW_NATIVE=mesh (design doc §21.1): the driver's cache first, so the warm-up's pipelines (the
    // slot-layout ones rebuilt from their records among them) come out of it instead of being compiled again.
    // B4S, 2026-12-07: the same order by default (B4S_CACHE_FIRST=0: the old one, warm-up first). The warm-up
    // created its pipelines with no driver cache yet, so every start compiled them all again (Poco X6: 324
    // pipelines in 4.3 s on one thread) although pipeline.bin already held them.
    const char* cache_first_env = std::getenv("B4S_CACHE_FIRST");
    const bool driver_cache_first =
        BbNdraw::Mesh() || !(cache_first_env && cache_first_env[0] == '0');
    if (!driver_cache_first) {
        WarmUp();
    }

    // engine: persist the driver's pipeline cache in the game's user/cache directory. Without
    // initialData every launch recompiled every effect from scratch; the first use of a move
    // (jurus) in a fight then stalled on the compile. A cache from another driver/device is
    // rejected by Vulkan, in which case we start empty instead of failing to boot.
    const auto device = instance.GetDevice();
    pipeline_cache_path = Common::FS::GetUserPath(Common::FS::PathType::CacheDir) / "pipeline.bin";

    std::vector<u8> initial_data;
    {
        std::error_code ec;
        const auto size = std::filesystem::file_size(pipeline_cache_path, ec);
        if (!ec && size >= 8 && size <= 256ull * 1024 * 1024) {
            Common::FS::IOFile file(pipeline_cache_path, Common::FS::FileAccessMode::Read);
            if (file.IsOpen()) {
                initial_data.resize(size);
                if (file.Read(initial_data) != initial_data.size()) {
                    initial_data.clear();
                }
            }
        }
    }

    const auto create = [&](const std::vector<u8>& data) {
        vk::PipelineCacheCreateInfo info{};
        if (!data.empty()) {
            info.initialDataSize = data.size();
            info.pInitialData = data.data();
        }
        return device.createPipelineCacheUnique(info);
    };

    auto [cache_result, cache] = create(initial_data);
    BbCacheGuard::Progress(); // B4S, 2026-12-10: the driver cache loaded (a clean exit during the warm-up keeps it)
    if (cache_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Ignoring incompatible pipeline cache ({}); starting empty",
                    vk::to_string(cache_result));
        initial_data.clear();
        auto retry = create(initial_data);
        cache_result = retry.result;
        cache = std::move(retry.value);
    }
    ASSERT_MSG(cache_result == vk::Result::eSuccess, "Failed to create pipeline cache: {}",
               vk::to_string(cache_result));
    pipeline_cache = std::move(cache);
    LOG_INFO(Render_Vulkan, "Pipeline cache: {} ({} bytes loaded)",
             Common::FS::PathToUTF8String(pipeline_cache_path), initial_data.size());
    fprintf(stderr, "[PERF] Loaded pipeline cache: %zu bytes\n", initial_data.size());
    if (driver_cache_first) {
        WarmUp();
    }
    BbCacheGuard::End(cache_dir); // B4S: the warm-up and the driver cache load are done
    g_shader_cache_ready.store(true, std::memory_order_release);
}

struct PipelineCache::PendingPipeline {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::unique_ptr<GraphicsPipeline> pipeline;
    GraphicsPipeline::SerializationSupport sdata{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    bool slot_layout = false; ///< B4S: not stored in the shader cache (AnySlotStage)
    std::array<std::pair<u64, u64>, MaxShaderStages> slot_stages{}; ///< B4S §21.1: for its record
    // B4S, 2026-12-08: the job's inputs (run by a worker, or by the GPU thread when it takes the job while still
    // queued: a pass that cannot go without its pipeline no longer waits for the jobs queued ahead of it).
    GraphicsPipelineKey key{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::optional<Shader::Gcn::FetchShaderData> fetch{};
    std::atomic<bool> claimed{false}; ///< whoever sets it runs the job
    std::chrono::steady_clock::time_point submitted{};
    u64 ns = 0;                       ///< the creation's time
    bool on_gpu_thread = false;       ///< taken over by the GPU thread

    bool Claim() {
        return !claimed.exchange(true, std::memory_order_acq_rel);
    }
};

/// B4S, 2026-12-08 B4S_ASYNC_TRANSLATE (docs/research/opt-plan-A-stutter.md L2 a): a new program translated on a compile
/// worker. The worker reads the draw's guest memory as the GPU thread would (resource tables through the user data, the
/// fetch shader); a fault returns to it (runtime_fault_recover) and the result is not used. Its specialization is made
/// twice, from the walk the translation did and from a second walk after it: if the two differ, the guest rewrote the
/// tables meanwhile and the result is not used either (the GPU thread translates the program itself).
struct PipelineCache::PendingTranslation {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::atomic<bool> claimed{false};
    Shader::HwStage hw_stage{};
    Shader::SwStage sw_stage{};
    u64 pgm_hash = 0;
    std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
    std::span<const u32> code; ///< the program in guest memory (the shader package's)
    Shader::RuntimeInfo runtime_info{};
    Shader::Backend::Bindings start{};
    std::chrono::steady_clock::time_point submitted{};
    // The result
    std::optional<Shader::Info> info;
    std::optional<Shader::StageSpecialization> spec;
    std::vector<u32> spv;
    std::vector<u8> meta; ///< the shader cache's meta of permutation 0 (BuildShaderMeta, read with the job's user data)
    vk::ShaderModule module{};
    const char* unused = nullptr; ///< why the result is not used (null: it is)
    u64 ns = 0;

    bool Claim() {
        return !claimed.exchange(true, std::memory_order_acq_rel);
    }
};

/// B4S, 2026-12-08: B4S_ASYNC_TRANSLATE=1 (default 0): see PendingTranslation.
static bool AsyncTranslate() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_ASYNC_TRANSLATE");
        const bool value = env && env[0] == '1';
        std::printf("GPU: new shader programs of draws that may go without them for a frame are translated %s "
                    "(B4S_ASYNC_TRANSLATE=%d)\n",
                    value ? "on the compile workers" : "on the GPU thread", value ? 1 : 0);
        return value;
    }();
    return on;
}

/// B4S, 2026-12-08: B4S_ASYNC_TAKEOVER=0 turns off the GPU thread taking a still-queued pipeline job it must wait for.
static bool AsyncTakeover() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_ASYNC_TAKEOVER");
        return !(env && env[0] == '0');
    }();
    return on;
}

bool PipelineCache::PipelineCompilersIdle() {
    return !compiler || compiler->IsIdle();
}

void PipelineCache::SavePipelineCache() {
    if (!pipeline_cache || num_new_pipelines == 0 || pipeline_cache_path.empty()) {
        return;
    }
    try {
        auto cache_data = instance.GetDevice().getPipelineCacheData(*pipeline_cache);
        if (cache_data.result != vk::Result::eSuccess || cache_data.value.empty()) {
            return;
        }
        std::vector<u8>& data = cache_data.value;
        std::error_code ec;
        std::filesystem::create_directories(pipeline_cache_path.parent_path(), ec);
        auto temp_path = pipeline_cache_path;
        temp_path += ".tmp";
        {
            Common::FS::IOFile file(temp_path, Common::FS::FileAccessMode::Create);
            if (!file.IsOpen() || file.Write(data) != data.size()) {
                return;
            }
        }
        // Windows refuses to rename over an existing file; a lost cache is only a rebuild.
        std::filesystem::remove(pipeline_cache_path, ec);
        std::filesystem::rename(temp_path, pipeline_cache_path, ec);
        if (ec) {
            std::filesystem::remove(temp_path, ec);
            LOG_WARNING(Render_Vulkan, "Could not store pipeline cache: {}", ec.message());
        } else {
            LOG_INFO(Render_Vulkan, "Saved pipeline cache: {} ({} bytes, {} new pipelines)",
                     Common::FS::PathToUTF8String(pipeline_cache_path), data.size(),
                     num_new_pipelines);
            fprintf(stderr, "[PERF] Saved pipeline cache: %zu bytes (%u new pipelines)\n", 
                    data.size(), num_new_pipelines);
            saved_new_pipelines += num_new_pipelines;
            num_new_pipelines = 0;
            last_cache_save = std::chrono::steady_clock::now();
        }
    } catch (const std::exception& e) {
        LOG_WARNING(Render_Vulkan, "Could not read pipeline cache data: {}", e.what());
    } catch (...) {
    }
}

void PipelineCache::MaybeSavePipelineCache() {
    if (num_new_pipelines == 0) {
        return;
    }
    // B4S (BB_PM4_FASTPATH): asked on every draw; the clock is read on every 64th call (a save
    // is due 20 s after the previous one at the earliest).
    if (BbPm4::FastPath() && (++save_polls & 63) != 0) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_cache_save).count();
    // At least 10 new pipelines and 20 s since the previous store: getPipelineCacheData() can
    // copy tens of MB, so never do it right after a previous save or every few pipelines.
    // B4S, 2026-12-08 (docs/research/opt-plan-final-2026-12-08.md step 3): a store takes 40-87 ms of the GPU thread
    // (7-12 MB copied and written), a visible hitch in a battle. It waits for a light frame (under 300 draws: loading,
    // menus, results; a battle draws 1,200-1,600), so a battle's new pipelines are stored when it ends.
    // B4S_CACHE_SAVE=flip stores as before, wherever the frame is.
    static const bool any_frame = [] {
        const char* env = std::getenv("B4S_CACHE_SAVE");
        return env && std::strcmp(env, "flip") == 0;
    }();
    if (!any_frame && last_frame_draws >= 300) {
        return;
    }
    if (num_new_pipelines >= 10 && elapsed >= 20 && PipelineCompilersIdle()) {
        SavePipelineCache();
    }
}

PipelineCache::~PipelineCache() {
    SavePipelineCache();
}

// engine: shader/pipeline compile time on the GPU thread, reported by BB_FRAME_STATS.
std::atomic<u64> g_bb_compile_ns;
std::atomic<u32> g_bb_compiles;
// B4S, 2026-12-08: the GPU thread's compile time by kind, never reset (driver.cpp's Stall lines print the
// differences): GCN to SPIR-V translations with their shader modules, pipeline creations, waits for background jobs.
std::atomic<u64> g_b4s_translate_ns, g_b4s_pipeline_ns, g_b4s_wait_ns;
namespace {
u64 NsSince(std::chrono::steady_clock::time_point start) {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
}
struct CompileTimer {
    std::atomic<u64>* kind = nullptr; ///< B4S, 2026-12-08: g_b4s_*_ns
    u64* window = nullptr;            ///< B4S, 2026-12-08: the 5 s statistics (ReportPipelineStats)
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~CompileTimer() {
        const u64 ns = NsSince(start);
        g_bb_compile_ns += ns;
        ++g_bb_compiles;
        if (kind) {
            kind->fetch_add(ns, std::memory_order_relaxed);
        }
        if (window) {
            *window += ns;
        }
    }
};
} // namespace

bool PipelineCache::PrepareGraphicsPipeline(PipelineSelection& worker_sel) {
    // Tessellation stages read constant buffers from memory at selection time: not prepared.
    if (worker_sel.regs->stage_enable.hs_en) {
        return false;
    }
    return RefreshGraphicsKey(worker_sel) && !worker_sel.worker->failed;
}

const GraphicsPipeline* PipelineCache::TryPreparedPipeline(const PreparedDraw& prepared, bool trust_flat) {
    if (prepared.state.load(std::memory_order_acquire) != PreparedDraw::Ready ||
        prepared.reg_checksum != liverpool->gfx_reg_checksum) {
        return nullptr;
    }
    // Same registers; the stage programs and their flattened user data (which also covers
    // everything read from guest memory for the specialization) must match as well. This is
    // the per-stage work GetProgram does on the regular path.
    const auto& regs = liverpool->regs;
    for (u32 i = 0; i < prepared.num_stages; ++i) {
        const auto& stage = prepared.stages[i];
        const auto* pgm = regs.ProgramForStage(static_cast<u32>(stage.hw_stage));
        if (!pgm || !pgm->Address<u32*>()) {
            return nullptr;
        }
        const auto params = AmdGpu::GetParams(*pgm);
        if (params.hash != stage.hash) {
            return nullptr;
        }
        auto& info = const_cast<Program*>(stage.program)->info;
        info.pgm_base = params.Base();
        info.user_data = params.user_data;
        if (trust_flat) {
            // B4S §19.4: the registers matched (the checksum chain), so the user data is the worker's: the same
            // pointers into the run's ring tables, which have not changed since (§19.2). Its walk is taken as it is.
            if (info.pgm_base != stage.pgm_base || info.srt_info.flattened_bufsize_dw != stage.flat_size) {
                return nullptr;
            }
            info.flattened_ud_buf.assign(stage.flat, stage.flat + stage.flat_size);
            continue;
        }
        info.RefreshFlatBuf();
        if (info.pgm_base != stage.pgm_base || info.flattened_ud_buf.size() != stage.flat_size ||
            std::memcmp(info.flattened_ud_buf.data(), stage.flat,
                        stage.flat_size * sizeof(u32)) != 0) {
            return nullptr;
        }
    }
    // B4S §19.4: the key's hash from the worker (the 300-byte key is not hashed again here)
    const auto it = prepared.key_hash_valid ? graphics_pipelines.find(prepared.key, prepared.key_hash)
                                            : graphics_pipelines.find(prepared.key);
    if (it == graphics_pipelines.end()) {
        return nullptr;
    }
    // B4S §19.3: a pipeline asked for in the slot layout whose stages do not fit it has no Handle; the regular path
    // returns null for it (SelectSlotPipeline then refuses the pass), so this does too.
    // B4S, 2026-12-08: so for any pipeline without a Handle (one the driver did not create): returned here it was
    // drawn with, binding VK_NULL_HANDLE. The regular path drops the draw and counts it.
    if (!it->second || !it->second->Handle()) {
        return nullptr;
    }
    return it->second.get();
}

namespace {
/// engine BB_ASYNC_PIPELINES: per render target (its address), how many frames in a row draws
/// went to it. Only the GPU thread (pipeline selection) touches it.
struct TargetStreak {
    u32 last_frame = ~0u;
    u32 frames = 0;
};
std::unordered_map<u64, TargetStreak> target_streaks;

/// The draw's render target: its first color buffer written, else its depth buffer, else 0.
u64 DrawTarget(const AmdGpu::Regs& regs) {
    if (regs.color_control.mode != AmdGpu::ColorControl::OperationMode::Disable) {
        for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            if (regs.color_buffers[cb] && regs.color_target_mask.GetMask(cb)) {
                return regs.color_buffers[cb].Address();
            }
        }
    }
    return regs.depth_buffer.DepthValid() ? regs.depth_buffer.DepthAddress() : 0;
}

/// Counts the frames in a row a target is drawn to (once per frame and target).
void NoteDrawTarget(const AmdGpu::Regs& regs) {
    static u64 last_target = 0;
    static u32 last_frame = ~0u;
    const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    const u64 target = DrawTarget(regs);
    if (target == 0 || (target == last_target && frame == last_frame)) {
        return;
    }
    last_target = target;
    last_frame = frame;
    auto& streak = target_streaks[target];
    if (streak.last_frame != frame) {
        streak.frames = streak.last_frame + 1 == frame ? streak.frames + 1 : 1;
        streak.last_frame = frame;
    }
}
} // namespace

namespace {
/// B4S, 2026-12-08: AsyncSkippable's reasons, as counted in PipelineStats::sync_why.
constexpr const char* SyncReasons[5] = {"async off", "loading", "indirect", "12 indices or fewer",
                                        "target not drawn every frame"};
u32 SyncReasonIndex(const char* why) {
    for (u32 i = 0; i < 5; ++i) {
        if (why == SyncReasons[i]) {
            return i;
        }
    }
    return 0;
}

/// B4S, 2026-12-08: B4S_ASYNC_SPRITES=1 (default 0): an instanced draw of 12 indices or fewer (sprites, particles) may
/// go without its pipeline like other geometry; without it every such draw counts as a full-screen pass.
bool AsyncSprites() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_ASYNC_SPRITES");
        return env && env[0] == '1';
    }();
    return on;
}

/// B4S, 2026-12-10 (docs/research/optimize-plan-2026-12-09.md Q3): B4S_ASYNC_SMALL=depth (default off): a draw of 12
/// indices or fewer may go without its pipeline when it is an effect in the 3D scene (SmallSceneEffect). In 453 tester
/// logs such draws took up to 72 % of the GPU thread's pipeline time for small draws (5-11 indices: particles, trails).
bool AsyncSmallDepth() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_ASYNC_SMALL");
        const bool depth = env && std::strcmp(env, "depth") == 0;
        if (depth) {
            std::printf("GPU: small depth-tested effects go without their pipeline while it compiles, like other "
                        "geometry (B4S_ASYNC_SMALL=depth); full-screen passes still wait for theirs\n");
            std::fflush(stdout);
        }
        return depth;
    }();
    return on;
}

/// A small draw that may show a frame late without leaving a hole: tested against a depth buffer (a compare other
/// than always or never), blending into its target or writing depth (a pass that only overwrites the colour behind it,
/// as a lit scene or a sky does, left grey frames without it), no stencil (a mask a later pass reads), more than 4
/// indices and no rectangle list (the game's full-screen passes are one quad of 4 indices, with or without a depth
/// test). Without it for a frame or two the scene behind shows, as with other geometry.
bool SmallSceneEffect(const AmdGpu::Regs& regs) {
    const auto& depth = regs.depth_control;
    return depth.depth_enable && regs.depth_buffer.DepthValid() && depth.depth_func != AmdGpu::CompareFunc::Never &&
           depth.depth_func != AmdGpu::CompareFunc::Always && !depth.stencil_enable &&
           (regs.blend_control[0].enable || depth.depth_write_enable) && regs.num_indices > 4 &&
           regs.primitive_type != AmdGpu::PrimitiveType::RectList;
}
} // namespace

const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const DrawIndirectParams params,
                                                           const PreparedDraw* prepared,
                                                           bool indirect, bool trust_prepared_flat) {
    // The process exits through std::_Exit() when the window closes, so the destructor never
    // runs; persist the driver cache here, while no compiler worker is using it.
    ++frame_draws;
    MaybeSavePipelineCache();
    // B4S, 2026-12-08: the "GPU: draws dropped" and compile lines, every 5 s (a frame number compared per draw).
    if (const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed); frame != report_frame) [[unlikely]] {
        report_frame = frame;
        ReportPipelineStats();
    }
    used_prepared = nullptr;
    used_trusted_flat = false;
    used_memo = false;
    NoteDrawTarget(liverpool->regs);
    if (prepared) {
        if (const auto* pipeline = TryPreparedPipeline(*prepared, trust_prepared_flat)) {
            used_prepared = prepared;
            used_trusted_flat = trust_prepared_flat;
            if (select_memo) {
                ++select_memo->stats.prepared;
            }
            return pipeline;
        }
    }
    // B4S B4S_SELECT_MEMO: direct draws ask the memo first (indirect ones key their runtime info on the arguments)
    if (select_memo && !indirect) {
        return SelectWithMemo(params);
    }
    return SelectGraphicsPipeline(params, indirect);
}

const GraphicsPipeline* PipelineCache::SelectGraphicsPipeline(const DrawIndirectParams params, bool indirect) {
    sel.draw_indirect_params = params;
    // B4S, 2026-12-08: GetProgram may translate a new program of this draw in the background (B4S_ASYNC_TRANSLATE)
    defer_ctx = {.active = true, .indirect = indirect};
    translation_deferred = false;
    refused_why = nullptr;
    const bool keyed = RefreshGraphicsKey(sel);
    defer_ctx.active = false;
    if (!keyed) {
        if (translation_deferred) {
            ++stats.drop_translating;
        } else {
            ++stats.drop_refused;
            if (!stats.refused_first) {
                stats.refused_first = refused_why ? refused_why : "a stage without its program";
            }
        }
        return nullptr;
    }
    if (const auto found = graphics_pipelines.find(sel.graphics_key); found != graphics_pipelines.end()) {
        if (!found->second || !found->second->Handle()) {
            // B4S, 2026-12-08: a pipeline the driver did not create (NoteFailedPipeline), or one asked for in the
            // slot layout whose stages do not fit it
            if (found->second && found->second->CreateResult() != vk::Result::eSuccess) {
                ++stats.drop_failed;
            } else {
                ++stats.drop_slot;
            }
            return nullptr;
        }
        return found->second.get();
    }
    // engine BB_ASYNC_PIPELINES: being compiled on a worker, or to be.
    const char* sync_why = nullptr; // B4S, 2026-12-08: why not (the compile line)
    const bool skippable = AsyncSkippable(sel, indirect, &sync_why);
    if (const auto pending = pending_graphics.find(sel.graphics_key); pending != pending_graphics.end()) {
        const std::shared_ptr<PendingPipeline> job = pending->second;
        bool done;
        {
            std::scoped_lock lk{job->mutex};
            done = job->done;
        }
        if (!done) {
            if (skippable) {
                ++async_skipped;
                stats.drop_small += small_async; // B4S: B4S_ASYNC_SMALL's, in the "draws dropped" line
                return nullptr; // drawn from the frame its pipeline is ready
            }
            // A pass that is not drawn every frame needs it now: the wait is compile time.
            // B4S, 2026-12-08: a job still queued (behind others) is taken over and run here at once.
            if (AsyncTakeover() && job->Claim()) {
                job->on_gpu_thread = true;
                RunPipelineJob(*job);
                ++stats.taken_over;
            } else {
                const auto start = std::chrono::steady_clock::now();
                std::unique_lock lk{job->mutex};
                job->cv.wait(lk, [&] { return job->done; });
                const u64 ns = NsSince(start);
                g_bb_compile_ns += ns;
                g_b4s_wait_ns.fetch_add(ns, std::memory_order_relaxed);
                stats.wait_ns += ns;
                ++stats.waits;
                ++async_waited;
            }
        }
        pending_graphics.erase(sel.graphics_key);
        return FinishPipeline(sel.graphics_key, *job);
    }
    if (skippable) {
        EnsureCompiler();
        auto job = std::make_shared<PendingPipeline>();
        job->modules = sel.modules;
        job->slot_layout = AnySlotStage(sel);
        if (job->slot_layout) {
            job->slot_stages = SlotStages(sel); // B4S §21.1
        }
        job->key = sel.graphics_key;
        job->infos = sel.infos;
        job->runtime_infos = sel.runtime_infos;
        job->fetch = sel.fetch_shader;
        job->submitted = std::chrono::steady_clock::now();
        pending_graphics.emplace(sel.graphics_key, job);
        ++async_started;
        ++g_bb_compiles;
        compiler->Submit([this, job] {
            if (job->Claim()) {
                RunPipelineJob(*job);
            }
        });
        sel.fetch_shader.reset();
        stats.drop_small += small_async;
        return nullptr;
    }
    const auto [it, is_new] = graphics_pipelines.try_emplace(sel.graphics_key);
    if (is_new) {
        const auto pipeline_hash = std::hash<GraphicsPipelineKey>{}(sel.graphics_key);
        LOG_INFO(Render_Vulkan, "Compiling graphics pipeline {:#x}", pipeline_hash);
        const auto created_at = std::chrono::steady_clock::now();
        {
            CompileTimer timer{&g_b4s_pipeline_ns, &stats.sync_pipeline_ns};
            ++stats.sync_pipelines;
            ++stats.sync_why[SyncReasonIndex(sync_why)];

            GraphicsPipeline::SerializationSupport sdata{};
            it.value() = std::make_unique<GraphicsPipeline>(
                instance, scheduler, desc_heap, profile, sel.graphics_key, *pipeline_cache, sel.infos,
                sel.runtime_infos, sel.fetch_shader, sel.modules, sdata, false);

            const bool created = it.value() && it.value()->Handle();
            if (!created) {
                // B4S, 2026-12-08: not stored (a stored key the driver refuses wiped the whole shader cache at the
                // next start), not counted as new; it stays here without a Handle, so it is not created again.
                if (it.value()) {
                    NoteFailedPipeline(sel.graphics_key, *it.value(), false);
                }
            } else if (!AnySlotStage(sel)) { // B4S: slot-layout pipelines go into records of their own (§21.1)
                RegisterPipelineData(sel.graphics_key, pipeline_hash, sdata);
            } else if (it.value()->SlotLayout()) {
                RegisterSlotPipeline(sel.graphics_key, sdata, SlotStages(sel));
            }
            if (created) {
                ++num_new_pipelines;
            }
        }
        // B4S, 2026-12-08: the first pipelines the GPU thread created in a busy frame (a battle's), with the draw
        // they were for: which kinds of draw make the game wait for the driver (BB_FRAME_STATS).
        if (BbStats::enabled && sync_why != SyncReasons[1] && sync_why != SyncReasons[0]) {
            static u32 told = 0;
            if (told < 60) {
                ++told;
                const auto& regs = *sel.regs;
                const auto* vs = sel.infos[static_cast<u32>(Shader::SwStage::Vertex)];
                const auto* fs = sel.infos[static_cast<u32>(Shader::SwStage::Fragment)];
                std::printf("GPU: pipeline created on the GPU thread in %.1f ms (%s): %u indices x %u instances, "
                            "depth test %u write %u, blend %u, %u color targets, vs %016llx ps %016llx\n",
                            double(NsSince(created_at)) / 1e6, sync_why ? sync_why : "?", regs.num_indices,
                            regs.num_instances.NumInstances(), u32(regs.depth_control.depth_enable),
                            u32(regs.depth_control.depth_write_enable), u32(regs.blend_control[0].enable),
                            u32(std::popcount(sel.graphics_key.mrt_mask)),
                            static_cast<unsigned long long>(vs ? vs->pgm_hash : 0),
                            static_cast<unsigned long long>(fs ? fs->pgm_hash : 0));
            }
        }

        if (EmulatorSettings.IsShaderCollect()) {
            for (auto stage = 0; stage < MaxShaderStages; ++stage) {
                if (sel.infos[stage]) {
                    auto& m = sel.modules[stage];
                    module_related_pipelines[m].emplace_back(sel.graphics_key);
                }
            }
        }
        sel.fetch_shader.reset();
    }
    if (!it->second || !it->second->Handle()) {
        return nullptr;
    }
    return it->second.get();
}

const GraphicsPipeline* PipelineCache::SelectWithMemo(const DrawIndirectParams params) {
    auto& memo = *select_memo;
    auto& s = memo.stats;
    const bool timing = BbStats::enabled;
    // B4S, 2026-12-10 (round 2): an nDraw native draw (B4S_NDRAW_NATIVE: its run's replay, or a slot-layout selection)
    const bool native = BbNdraw::InNativeDraw() || Shader::slot_request != nullptr;
    if (native && !memo.native) {
        ++s.native_left;
        return SelectGraphicsPipeline(params, false);
    }
    const u64 start = timing ? MemoNow() : 0;
    ++s.asked;
    MemoProbe probe{};
    const GraphicsPipeline* hit = nullptr;
    if (MemoKey(probe)) {
        if (timing) {
            s.key_ticks += MemoNow() - start;
        }
        const SelectMemo::Entry* entry = memo.table.Find(probe.key);
        if (!entry) {
            ++s.misses;
        } else {
            // The same programs, and the pipeline still built from their Infos (always, short of a hash collision of
            // the programs; checked because it costs nothing).
            bool same = entry->programs == probe.programs && entry->pipeline && entry->pipeline->Handle();
            if (same) {
                const auto stages = entry->pipeline->GetStages();
                for (u32 stage = 0; same && stage < stages.size(); ++stage) {
                    const Program* program = probe.programs[stage];
                    same = (program ? &program->info : nullptr) == stages[stage];
                }
            }
            if (!same) {
                ++s.stale;
            } else {
                ++s.hits;
                if (memo.mode == BbSelectMemo::Mode::On) {
                    if (timing) {
                        s.hit_ticks += MemoNow() - start;
                    }
                    used_memo = true;
                    return entry->pipeline;
                }
                hit = entry->pipeline; // check: compared with the regular selection below
            }
        }
    } else {
        ++s.unkeyed;
    }
    const u64 regular_start = timing && !hit ? MemoNow() : 0;
    const GraphicsPipeline* pipeline = SelectGraphicsPipeline(params, false);
    if (regular_start) {
        s.regular_ticks += MemoNow() - regular_start;
        ++s.regular;
    }
    if (hit) {
        ++s.compared;
        s.native_compared += native;
        if (pipeline != hit) {
            ++s.differed;
            s.native_differed += native;
            if (memo.differences_told < 8) {
                ++memo.differences_told;
                std::printf("Selection memo: check (%s draw%s): the memo's pipeline %s (key %016llx) differs from "
                            "the regular selection's %s (key %016llx); memo key %016llx%016llx\n",
                            native ? "native" : "PM4", Shader::slot_request ? ", slot layout" : "",
                            hit->DebugName().c_str(),
                            static_cast<unsigned long long>(std::hash<GraphicsPipelineKey>{}(hit->GetGraphicsKey())),
                            pipeline ? pipeline->DebugName().c_str() : "(none)",
                            static_cast<unsigned long long>(
                                pipeline ? std::hash<GraphicsPipelineKey>{}(pipeline->GetGraphicsKey()) : 0),
                            static_cast<unsigned long long>(probe.key.a), static_cast<unsigned long long>(probe.key.b));
                std::fflush(stdout);
            }
        }
    }
    // Stored only when the key still describes what the regular path read: the same programs (it looks them up by
    // the same hashes) whose Infos' slot-layout state the selection did not change.
    if (probe.keyed && pipeline && pipeline->Handle()) {
        bool same = true;
        const auto stages = pipeline->GetStages();
        for (u32 stage = 0; same && stage < stages.size(); ++stage) {
            const Program* program = probe.programs[stage];
            same = (program ? &program->info : nullptr) == stages[stage] &&
                   (!program || probe.slot_state[stage] ==
                                    std::pair<u64, bool>{program->info.slot_iro_hash, program->info.slot_layout_failed});
        }
        if (same) {
            memo.table.Put(probe.key, SelectMemo::Entry{pipeline, probe.programs});
            ++s.stored;
        }
    }
    return pipeline;
}

bool PipelineCache::MemoKey(MemoProbe& probe) {
    auto& memo = *select_memo;
    const auto& regs = liverpool->regs;
    // Keyed: the VS+PS stage configuration (every draw of a battle) without the motion-vector path (it reads buffer
    // sizes); other draws take the regular path.
    if (regs.stage_enable.raw != AmdGpu::ShaderStageEnable::VgtStages::Vs ||
        Shader::MotionVectors::positions_address != 0) {
        return false;
    }
    memo.stats.blocks += memo.state.Update(regs.reg_array.data());
    const BbSelectMemo::Key state = memo.state.Value();
    BbSelectMemo::Hasher hasher{state.a};
    hasher.Add(state.a);
    hasher.Add(state.b);
    // The slot layouts a front end asks for (B4S_NDRAW_NATIVE=m2/mesh; RuntimeInfo::Initialize takes the stage's entry):
    // keyed per stage below, with the program's slot state (HashStageSlot).
    const Shader::SlotRequest* request = Shader::slot_request;
    hasher.Add(request ? 0x5107u : 0x5E9u);
    // In RefreshGraphicsStages' order: the pixel shader, then the vertex shader.
    constexpr std::array<std::pair<HwStage, SwStage>, 2> Stages{
        std::pair{HwStage::Fragment, SwStage::Fragment}, std::pair{HwStage::Vertex, SwStage::Vertex}};
    for (const auto& [hw_stage, sw_stage] : Stages) {
        const auto* pgm = regs.ProgramForStage(static_cast<u32>(hw_stage));
        if (!pgm || !pgm->Address<u32*>()) {
            hasher.Add(0xA0u + static_cast<u32>(hw_stage)); // no program: the stage is left out, as there
            continue;
        }
        const auto params = AmdGpu::GetParams(*pgm);
        const auto found = program_cache.find(params.hash); // this thread is the only writer
        if (found == program_cache.end() || !found->second) {
            return false; // not translated yet: the regular path translates it (or in the background)
        }
        Program* program = found->second.get();
        auto& info = program->info;
        // What GetProgram and TryPreparedPipeline do for the draw: BindResources reads the sharps through these.
        info.pgm_base = params.Base();
        info.user_data = params.user_data;
        info.RefreshFlatBuf();
        hasher.Add(params.hash);
        hasher.Add(static_cast<u32>(hw_stage));
        // B4S, 2026-12-10 (round 2): a stage whose Info holds another IRO's table (GetSlotState Unknown) is not keyed:
        // the regular selection translates a new permutation for it every time.
        if (!BbSelectMemo::HashStageSlot(hasher, info,
                                         request ? request->stage[Shader::SlotStage(hw_stage)] : nullptr)) {
            ++memo.stats.slot_unknown;
            return false;
        }
        BbSelectMemo::HashStageSharps(hasher, info);
        if (sw_stage == SwStage::Vertex && info.has_fetch_shader && !MemoFetch(hasher, info)) {
            return false;
        }
        probe.programs[static_cast<u32>(sw_stage)] = program;
        probe.slot_state[static_cast<u32>(sw_stage)] = {info.slot_iro_hash, info.slot_layout_failed};
    }
    probe.key = hasher.Finish();
    probe.keyed = true;
    return true;
}

bool PipelineCache::MemoFetch(BbSelectMemo::Hasher& hasher, const Shader::Info& info) {
    auto& fetches = select_memo->fetches;
    const u32* code = Shader::Gcn::GetFetchShaderCode(info, info.fetch_shader_sgpr_base);
    if (!code) {
        return false;
    }
    auto it = fetches.find(code);
    if (it == fetches.end() ||
        std::memcmp(code, it->second.code.data(), it->second.code.size() * sizeof(u32)) != 0) {
        auto parsed = Shader::Gcn::ParseFetchShader(info);
        if (!parsed || parsed->size == 0) {
            return false;
        }
        if (fetches.size() >= 4096) {
            fetches.clear();
        }
        auto& slot = fetches[code];
        // The code from its start through s_setpc_b64 (FetchShaderData::size counts bytes up to and with it): code
        // equal word for word decodes to the same parse.
        slot.code.assign(code, code + parsed->size / sizeof(u32));
        slot.data = std::move(*parsed);
        it = fetches.find(code);
    }
    BbSelectMemo::HashFetchAttributes(hasher, it->second.data, info);
    return true;
}

void PipelineCache::ForgetMemo() {
    if (select_memo) {
        select_memo->table.Clear();
        select_memo->fetches.clear();
    }
}

void PipelineCache::ReportMemo() {
    auto& memo = *select_memo;
    const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    const u32 frames = frame - memo.report_frame;
    memo.report_frame = frame;
    if (BbStats::enabled) {
        const std::string line = BbSelectMemo::FormatLine(memo.stats, double(frames), MemoTicksPerUs(),
                                                          memo.table.Size(), memo.table.Clears(), memo.mode);
        std::printf("%s\n", line.c_str());
    }
    memo.stats = BbSelectMemo::Stats{};
}

void PipelineCache::EnsureCompiler() {
    if (compiler) {
        return;
    }
    const char* env = std::getenv("BB_ASYNC_PIPELINE_THREADS");
    const u32 threads = env && *env ? u32(std::strtoul(env, nullptr, 10))
                                    : std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u);
    compiler = std::make_unique<PipelineCompiler>(std::max(threads, 1u));
    std::printf("GPU: new pipelines of passes drawn every frame compile on %u threads "
                "(BB_ASYNC_PIPELINES, on by default; =0: on the GPU thread, the game waits)\n",
                std::max(threads, 1u));
}

void PipelineCache::RunPipelineJob(PendingPipeline& job) {
    const auto start = std::chrono::steady_clock::now();
    GraphicsPipeline::SerializationSupport sdata{};
    auto pipeline = std::make_unique<GraphicsPipeline>(instance, scheduler, desc_heap, profile, job.key,
                                                       *pipeline_cache, job.infos, job.runtime_infos, job.fetch,
                                                       job.modules, sdata, false);
    const u64 ns = NsSince(start);
    if (job.on_gpu_thread) { // B4S, 2026-12-08: a job taken over: compile time of the GPU thread
        g_bb_compile_ns += ns;
        g_b4s_pipeline_ns.fetch_add(ns, std::memory_order_relaxed);
        stats.sync_pipeline_ns += ns;
        ++stats.sync_pipelines;
    }
    {
        std::scoped_lock lk{job.mutex};
        job.pipeline = std::move(pipeline);
        job.sdata = std::move(sdata);
        job.ns = ns;
        job.done = true;
    }
    job.cv.notify_all();
}

const GraphicsPipeline* PipelineCache::FinishPipeline(const GraphicsPipelineKey& key,
                                                      PendingPipeline& job) {
    if (!job.on_gpu_thread) {
        ++stats.bg_pipelines;
        stats.bg_pipeline_ns += job.ns;
        stats.bg_pipeline_max_ns = std::max(stats.bg_pipeline_max_ns, job.ns);
    }
    const auto pipeline_hash = std::hash<GraphicsPipelineKey>{}(key);
    const bool created = job.pipeline && job.pipeline->Handle();
    if (!created) {
        // B4S, 2026-12-08: kept without a Handle (below), not stored and not counted. It was erased here before, so
        // the next frame's draw started the same creation again, failed again, and so on, all session.
        if (job.pipeline) {
            NoteFailedPipeline(key, *job.pipeline, true);
        }
    } else if (!job.slot_layout) { // B4S: slot-layout pipelines go into records of their own (§21.1)
        RegisterPipelineData(key, pipeline_hash, job.sdata);
    } else if (job.pipeline->SlotLayout()) {
        RegisterSlotPipeline(key, job.sdata, job.slot_stages);
    }
    if (created) {
        ++num_new_pipelines;
    }
    if (EmulatorSettings.IsShaderCollect()) {
        for (const vk::ShaderModule module : job.modules) {
            if (module) {
                module_related_pipelines[module].emplace_back(key);
            }
        }
    }
    auto& slot = graphics_pipelines[key];
    slot = std::move(job.pipeline);
    if (!slot || !slot->Handle()) {
        return nullptr;
    }
    return slot.get();
}

void PipelineCache::NoteFailedPipeline(const GraphicsPipelineKey& key, const GraphicsPipeline& pipeline,
                                       bool background) {
    if (pipeline.CreateResult() == vk::Result::eSuccess) {
        return; // B4S M2: asked for in the slot layout, its stages do not fit it (not a failure of the driver)
    }
    ++stats.failed_pipelines;
    std::string perms;
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        if (key.stage_hashes[i]) {
            perms += fmt::format("{}{:016x}", perms.empty() ? "" : " ", key.stage_hashes[i]);
        }
    }
    std::printf("GPU: pipeline %016llx (%s; permutations %s) was not created by the driver (%s, %s); its draws are "
                "skipped from now on, it is not created again this session nor stored in the shader cache\n",
                static_cast<unsigned long long>(std::hash<GraphicsPipelineKey>{}(key)), pipeline.DebugName().c_str(),
                perms.c_str(), vk::to_string(pipeline.CreateResult()).c_str(),
                background ? "on a compile worker" : "on the GPU thread");
    std::fflush(stdout);
}

void PipelineCache::ReportPipelineStats() {
    const u32 second = BbStats::coarse_second.load(std::memory_order_relaxed);
    if (second - report_second < 5) {
        return;
    }
    report_second = second;
    if (select_memo) {
        ReportMemo(); // B4S B4S_SELECT_MEMO: the "Selection memo" line (BB_FRAME_STATS=1)
    }
    auto& s = stats;
    const auto ms = [](u64 ns) { return double(ns) / 1e6; };
    // Background jobs still running or queued, and the oldest of them (a job that never ends drops its draws
    // for good: this shows it).
    u32 pending = 0;
    double oldest_ms = 0.0;
    const auto now = std::chrono::steady_clock::now();
    const auto look = [&](auto& job) {
        std::scoped_lock lk{job->mutex};
        if (!job->done) {
            ++pending;
            oldest_ms = std::max(oldest_ms,
                                 std::chrono::duration<double, std::milli>(now - job->submitted).count());
        }
    };
    for (const auto& [_, job] : pending_graphics) {
        look(job);
    }
    for (const auto& [_, job] : pending_translations) {
        look(job);
    }
    if (async_started != 0 || async_skipped != 0 || async_waited != 0 || s.bg_pipelines != 0 || pending != 0) {
        // The first part as before (log readers look for "went without")
        std::printf("GPU: %llu pipelines compiled in the background, %llu draws went without theirs meanwhile, "
                    "%llu waited for one; %llu done (avg %.1f ms, max %.1f ms), %llu taken over by the GPU "
                    "thread; %u jobs pending (oldest %.0f ms)\n",
                    (unsigned long long)async_started, (unsigned long long)async_skipped,
                    (unsigned long long)async_waited, (unsigned long long)s.bg_pipelines,
                    s.bg_pipelines ? ms(s.bg_pipeline_ns) / double(s.bg_pipelines) : 0.0, ms(s.bg_pipeline_max_ns),
                    (unsigned long long)s.taken_over, pending, oldest_ms);
    }
    if (s.drop_failed || s.drop_slot || s.drop_refused || s.drop_translating || s.failed_pipelines || s.drop_small) {
        std::printf("GPU: draws dropped: %llu with a pipeline the driver did not create (%llu new failures), %llu "
                    "with a slot-layout pipeline that does not fit, %llu without a pipeline key (%s), %llu while "
                    "a shader translates in the background, %llu small depth-tested effects while their pipeline "
                    "compiles (B4S_ASYNC_SMALL)\n",
                    (unsigned long long)s.drop_failed, (unsigned long long)s.failed_pipelines,
                    (unsigned long long)s.drop_slot, (unsigned long long)s.drop_refused,
                    s.refused_first ? s.refused_first : "-", (unsigned long long)s.drop_translating,
                    (unsigned long long)s.drop_small);
    }
    if (s.translate_new || s.translate_perm || s.sync_pipelines || s.waits || s.bg_translations) {
        std::printf("GPU: compiles on the GPU thread: %llu new programs + %llu new permutations translated in %.1f ms, "
                    "%llu pipelines created in %.1f ms (%llu loading, %llu with 12 indices or fewer, %llu indirect, "
                    "%llu for a target not drawn every frame), %llu waits for background jobs %.1f ms; in the "
                    "background: %llu programs translated (avg %.1f ms, max %.1f ms, %llu not used)\n",
                    (unsigned long long)s.translate_new, (unsigned long long)s.translate_perm, ms(s.translate_ns),
                    (unsigned long long)s.sync_pipelines, ms(s.sync_pipeline_ns), (unsigned long long)s.sync_why[1],
                    (unsigned long long)s.sync_why[3], (unsigned long long)s.sync_why[2],
                    (unsigned long long)s.sync_why[4], (unsigned long long)s.waits,
                    ms(s.wait_ns), (unsigned long long)s.bg_translations,
                    s.bg_translations ? ms(s.bg_translation_ns) / double(s.bg_translations) : 0.0,
                    ms(s.bg_translation_max_ns), (unsigned long long)s.bg_translation_unused);
    }
    async_started = async_skipped = async_waited = 0;
    s = PipelineStats{};
}

bool PipelineCache::AsyncSkippable(const PipelineSelection& selection, bool indirect, const char** why) {
    const char* dummy;
    const char*& reason = why ? *why : dummy;
    reason = nullptr;
    small_async = false;
    // Only a pass drawn every frame may go without a draw for a frame or two (its render target
    // drawn to in each of the last frames, below). A one-time render compiles at once, as during
    // loading screens (a frame of fewer than 300 draws before this one). The pipeline must not
    // depend on the draw's vertex buffers (VK_EXT_vertex_input_dynamic_state). A size rule (the
    // scene's, the output's) missed most passes: many set a 16384 scissor.
    // Engine: on by default (bbport_settings.cpp Load; BB_ASYNC_PIPELINES=0 or async_pipelines=0 in
    // basara.ini turns it off). On the Steam Deck, runs with pipelines compiling in the background
    // hit the clobbered-dword bug (STATUS.md: a dword of a submitted command buffer or a shader
    // address register overwritten with 1) within 3-4 minutes in 2 of 3 cold starts; runs without
    // it did not (docs/engine/11-upstream-backports.md). Not seen on Android, where it was always on.
    // Engine: BB_ASYNC_PIPELINES when set, else the in-game menu's switch (applies at once).
    static const char* const env = std::getenv("BB_ASYNC_PIPELINES");
    const bool enabled = env && *env ? env[0] != '0' : BbSettings::Get().async_pipelines.load();
    if (!enabled || !instance.IsVertexInputDynamicState() || !selection.regs) {
        reason = SyncReasons[0];
        return false;
    }
    static u32 frame_seen = ~0u;
    static u64 draws_at_start = 0, last_frame_draws = 0;
    const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    const u64 draws = BbStats::draws.load(std::memory_order_relaxed);
    if (frame != frame_seen) {
        last_frame_draws = draws - draws_at_start;
        draws_at_start = draws;
        frame_seen = frame;
        // B4S, 2026-12-08: the statistics line moved to ReportPipelineStats (printed also when nothing is skippable)
    }
    if (last_frame_draws < 300) {
        reason = SyncReasons[1];
        return false;
    }
    // A full-screen pass (one triangle or quad: lighting, fog, post-processing) waits for its
    // pipeline: going without one for a frame left whole frames grey. So does an indirect draw
    // (its size unknown here). What may go without is geometry, which shows a frame later.
    constexpr u32 FullScreenIndices = 12;
    if (indirect) {
        reason = SyncReasons[2];
        return false;
    }
    // B4S, 2026-12-10: with B4S_ASYNC_SMALL=depth a small effect in the 3D scene counts as geometry (SmallSceneEffect).
    bool small_effect = false;
    if (selection.regs->num_indices <= FullScreenIndices &&
        !(AsyncSprites() && selection.regs->num_instances.NumInstances() > 1)) {
        small_effect = AsyncSmallDepth() && SmallSceneEffect(*selection.regs);
        if (!small_effect) {
            reason = SyncReasons[3];
            return false;
        }
    }
    // A pass drawn every frame: its render target drawn to in each of the last 8 frames (the
    // scene, the output, shadow maps, half-size and depth-only passes alike). A one-time render
    // (a face baked for a character, a texture made once) goes to a target new or used now and
    // then: compiled at once, as before.
    constexpr u32 PerFrameStreak = 8;
    const u64 target = DrawTarget(*selection.regs);
    const auto streak = target_streaks.find(target);
    const bool every_frame = target != 0 && streak != target_streaks.end() && streak->second.frames >= PerFrameStreak;
    if (!every_frame) {
        reason = SyncReasons[4];
    }
    small_async = every_frame && small_effect;
    return every_frame;
}

std::array<std::pair<u64, u64>, MaxShaderStages> PipelineCache::SlotStages(const PipelineSelection& selection) const {
    std::array<std::pair<u64, u64>, MaxShaderStages> stages{};
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        const Shader::Info* info = selection.infos[i];
        if (!info) {
            continue;
        }
        stages[i].first = info->pgm_hash;
        if (const auto program = program_cache.find(info->pgm_hash); program != program_cache.end()) {
            for (const auto& permutation : program->second->modules) {
                if (permutation.module && permutation.module == selection.modules[i]) {
                    stages[i].second = permutation.slot_content;
                    break;
                }
            }
        }
    }
    return stages;
}

const ComputePipeline* PipelineCache::GetComputePipeline() {
    if (!RefreshComputeKey()) {
        return nullptr;
    }
    const auto [it, is_new] = compute_pipelines.try_emplace(compute_key);
    if (is_new) {
        const auto pipeline_hash = std::hash<ComputePipelineKey>{}(compute_key);
        LOG_INFO(Render_Vulkan, "Compiling compute pipeline {:#x}", pipeline_hash);
        CompileTimer timer;

        ComputePipeline::SerializationSupport sdata{};
        it.value() = std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile,
                                                       *pipeline_cache, compute_key, *sel.infos[0],
                                                       sel.modules[0], sdata, false);
        RegisterPipelineData(compute_key, sdata);
        ++num_new_pipelines;

        if (EmulatorSettings.IsShaderCollect()) {
            auto& m = sel.modules[0];
            module_related_pipelines[m].emplace_back(compute_key);
        }
    }
    if (!it->second || !it->second->Handle()) {
        return nullptr;
    }
    return it->second.get();
}

bool PipelineCache::RefreshGraphicsKey(PipelineSelection& sel) {
    std::memset(&sel.graphics_key, 0, sizeof(GraphicsPipelineKey));
    const auto& regs = (*sel.regs);
    auto& key = sel.graphics_key;

    const bool db_enabled = regs.depth_buffer.DepthValid() || regs.depth_buffer.StencilValid();

    key.z_format = regs.depth_buffer.DepthValid() ? regs.depth_buffer.z_info.format
                                                  : AmdGpu::DepthBuffer::ZFormat::Invalid;
    key.stencil_format = regs.depth_buffer.StencilValid()
                             ? regs.depth_buffer.stencil_info.format
                             : AmdGpu::DepthBuffer::StencilFormat::Invalid;
    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    const bool is_depth_only = (key.z_format != AmdGpu::DepthBuffer::ZFormat::Invalid) &&
                               (skip_cb_binding || regs.color_shader_mask.raw == 0);
    const bool zclip_disabled = regs.clipper_control.zclip_near_disable ||
                                regs.clipper_control.zclip_far_disable;

    key.depth_clamp_enable = (!regs.depth_render_override.disable_viewport_clamp) || zclip_disabled || is_depth_only;
    key.depth_clip_enable = (zclip_disabled || is_depth_only) ? false : regs.clipper_control.ZclipEnable();
    key.clip_space = regs.clipper_control.clip_space;
    key.provoking_vtx_last = regs.polygon_control.provoking_vtx_last;
    key.prim_type = regs.primitive_type;
    key.polygon_mode = regs.polygon_control.PolyMode();
    key.patch_control_points =
        regs.stage_enable.hs_en ? regs.ls_hs_config.hs_input_control_points : 0;
    key.logic_op = regs.color_control.rop3;
    key.depth_samples = db_enabled && !AmdGpu::BbNoMsaa() ? regs.depth_buffer.NumSamples() : 1;
    key.num_samples = key.depth_samples;
    key.cb_shader_mask = regs.color_shader_mask;

    // Only potentially animated G-buffer draws may use the extra motion attachment. The
    // ordinary stage variant is needed first to inspect the vertex shader's resources.
    bool motion_possible = false;
    {
        u32 bound = 0;
        for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
            bound += (regs.color_buffers[cb] && regs.color_target_mask.GetMask(cb)) ? 1 : 0;
        }
        motion_possible = Shader::MotionVectors::positions_address != 0 && bound >= 5 &&
                          !regs.color_buffers[Shader::MotionVectors::Output] &&
                          regs.depth_buffer.DepthValid() &&
                          regs.depth_buffer.NumSamples() == 1 && !regs.IsClipDisabled() &&
                          regs.stage_enable.raw == AmdGpu::ShaderStageEnable::VgtStages::Vs;
    }
    sel.motion = false;

    // First pass to fill render target information needed by shader recompiler
    for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
        const auto& col_buf = regs.color_buffers[cb];
        if (!col_buf || !regs.color_target_mask.GetMask(cb)) {
            // No attachment bound or writing to it is disabled.
            continue;
        }

        // Fill color target information
        auto& color_buffer = key.color_buffers[cb];
        color_buffer.data_format = col_buf.GetDataFmt();
        color_buffer.num_format = col_buf.GetNumberFmt();
        color_buffer.num_conversion = col_buf.GetNumberConversion();
        color_buffer.export_format = regs.color_export_format.GetFormat(cb);
        color_buffer.swizzle = col_buf.Swizzle();

        const auto& bc = regs.blend_control[cb];
        color_buffer.blend_self_scale =
            bc.enable && !col_buf.info.blend_bypass &&
            (bc.color_func == AmdGpu::BlendControl::BlendFunc::Min ||
             bc.color_func == AmdGpu::BlendControl::BlendFunc::Max) &&
            bc.color_src_factor == AmdGpu::BlendControl::BlendFactor::SrcColor &&
            bc.color_dst_factor == AmdGpu::BlendControl::BlendFactor::DstColor;
    }

    // Compile and bind shader stages
    if (!RefreshGraphicsStages(sel)) {
        return false;
    }
    if (motion_possible) {
        const auto* vs = sel.infos[static_cast<u32>(Shader::SwStage::Vertex)];
        if (vs) {
            // Shaders with a bone palette (motion_history.h). Small skeletons (weapons,
            // props) also include static world pieces: the rasterizer gives those
            // history only while their constants change.
            for (const auto& resource : vs->buffers) {
                if (resource.IsSpecial()) continue;
                const auto buffer = resource.GetSharp(*vs);
                if (buffer.Valid() && buffer.GetStride() == 16 &&
                    Motion::ClassifyBuffer(buffer.GetSize()) != Motion::BufferRole::Other) {
                    sel.motion = true;
                    break;
                }
            }
        }
        // BB_MOTION_SELECT_LOG=1: each G-buffer vertex shader once, with its buffer sizes
        // and the selection, to find animated models that the size rule leaves out.
        static const bool select_log = [] {
            const char* value = std::getenv("BB_MOTION_SELECT_LOG");
            return value && value[0] == '1';
        }();
        if (select_log && vs) {
            std::string sizes;
            for (const auto& resource : vs->buffers) {
                if (resource.IsSpecial()) continue;
                const auto buffer = resource.GetSharp(*vs);
                sizes += fmt::format(" {}/{}", buffer.GetSize(), buffer.GetStride());
            }
            static std::mutex log_mutex;
            static std::unordered_set<u64> logged;
            std::scoped_lock lock{log_mutex};
            if (logged.insert(vs->pgm_hash ^ std::hash<std::string>{}(sizes)).second) {
                std::printf("Motion select: vs %016llx %s, buffers (size/stride):%s\n",
                            static_cast<unsigned long long>(vs->pgm_hash),
                            sel.motion ? "ON " : "off", sizes.c_str());
            }
        }
        // Keep the old broad path available for visual A/B tests.
        static const bool all_motion = [] {
            const char* value = std::getenv("BB_OBJECT_MOTION_ALL");
            return value && value[0] == '1';
        }();
        if (all_motion) {
            sel.motion = true;
        }
        if (sel.motion && !RefreshGraphicsStages(sel)) {
            return false;
        }
    }

    // Second pass to mask out render targets not written by shader and fill remaining info
    u8 color_samples = 0;
    bool all_color_samples_same = true;
    for (s32 cb = 0; cb < key.num_color_attachments && !skip_cb_binding; ++cb) {
        const auto& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (!col_buf || !target_mask) {
            continue;
        }
        if ((key.mrt_mask & (1u << cb)) == 0) {
            std::memset(&key.color_buffers[cb], 0, sizeof(Shader::PsColorBuffer));
            continue;
        }

        // Fill color blending information
        if (regs.blend_control[cb].enable && !col_buf.info.blend_bypass) {
            key.blend_controls[cb] = regs.blend_control[cb];
        }

        // Apply swizzle to target mask
        key.write_masks[cb] =
            vk::ColorComponentFlags{key.color_buffers[cb].swizzle.ApplyMask(target_mask)};

        // Fill color samples
        const u8 prev_color_samples =
            std::exchange(color_samples, AmdGpu::BbNoMsaa() ? 1u : col_buf.NumSamples());
        all_color_samples_same &= color_samples == prev_color_samples || prev_color_samples == 0;
        key.color_samples[cb] = color_samples;
        key.num_samples = std::max(key.num_samples, color_samples);
    }

    if (sel.motion) {
        constexpr u32 mv = Shader::MotionVectors::Output;
        key.motion_vectors = 1;
        key.mrt_mask |= 1u << mv;
        key.num_color_attachments = mv + 1;
        auto& color_buffer = key.color_buffers[mv];
        color_buffer.data_format = AmdGpu::DataFormat::Format32_32_32_32;
        color_buffer.num_format = AmdGpu::NumberFormat::Float;
        color_buffer.swizzle = AmdGpu::IdentityMapping;
        key.write_masks[mv] = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                              vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
        key.color_samples[mv] = 1;
    }

    // B4S_A2M with the game's MSAA on (b4s_a2m.h): Vulkan's alpha-to-coverage, which reads location 0's
    // alpha, so only when the fragment shader writes MRT0.
    if (!AmdGpu::BbNoMsaa()) {
        const auto* fs = sel.infos[static_cast<u32>(Shader::SwStage::Fragment)];
        key.b4s_alpha_to_coverage = fs && fs->stores.GetAny(Shader::IR::Attribute::RenderTarget0) &&
                                    B4sA2m::State(regs, profile.b4s_shader_flags) != 0;
    }

    // Force all color samples to match depth samples to avoid unsupported MSAA configuration
    if (color_samples != 0) {
        const bool depth_mismatch = db_enabled && color_samples != key.depth_samples;
        if (!all_color_samples_same && !instance.IsMixedAnySamplesSupported() ||
            all_color_samples_same && depth_mismatch && !instance.IsMixedDepthSamplesSupported()) {
            key.color_samples.fill(key.depth_samples);
            key.num_samples = key.depth_samples;
        }
    }

    return true;
}

bool PipelineCache::RefreshGraphicsStages(PipelineSelection& sel) {
    const auto& regs = (*sel.regs);
    auto& key = sel.graphics_key;
    sel.fetch_shader = std::nullopt;

    Shader::Backend::Bindings binding{};
    const auto bind_stage = [&](HwStage stage_in, SwStage stage_out) -> bool {
        const auto stage_in_idx = static_cast<u32>(stage_in);
        const auto stage_out_idx = static_cast<u32>(stage_out);
        if (!regs.stage_enable.IsStageEnabled(stage_in_idx)) {
            key.stage_hashes[stage_out_idx] = 0;
            sel.infos[stage_out_idx] = nullptr;
            return false;
        }

        const auto* pgm = regs.ProgramForStage(stage_in_idx);
        if (!pgm || !pgm->Address<u32*>()) {
            key.stage_hashes[stage_out_idx] = 0;
            sel.infos[stage_out_idx] = nullptr;
            return false;
        }

        const auto params = AmdGpu::GetParams(*pgm);
        std::optional<Shader::Gcn::FetchShaderData> fetch_shader_;
        std::tie(sel.infos[stage_out_idx], sel.modules[stage_out_idx], fetch_shader_,
                 key.stage_hashes[stage_out_idx]) =
            GetProgram(sel, stage_in, stage_out, params, binding);
        if (fetch_shader_) {
            sel.fetch_shader = fetch_shader_;
        }
        return true;
    };

    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);
    // B4S, 2026-12-08: why a draw goes without a pipeline key (the "GPU: draws dropped" line; GPU thread only)
    const auto refuse = [&](const char* why) {
        if (!sel.worker) {
            refused_why = why;
        }
        return false;
    };

    bind_stage(HwStage::Fragment, SwStage::Fragment);

    const auto* fs_info = sel.infos[static_cast<u32>(SwStage::Fragment)];
    key.mrt_mask = fs_info ? fs_info->mrt_mask : 0u;
    key.num_color_attachments = std::bit_width(key.mrt_mask);

    switch (regs.stage_enable.raw) {
    case AmdGpu::ShaderStageEnable::VgtStages::EsGs:
        if (!instance.IsGeometryStageSupported()) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return refuse("no geometry shaders on this GPU");
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return refuse("on-chip geometry or stream-out");
        }
        if (!bind_stage(HwStage::Export, SwStage::Vertex)) {
            return false;
        }
        if (!bind_stage(HwStage::Geometry, SwStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHs:
        if (!instance.IsTessellationSupported()) {
            return refuse("no tessellation on this GPU");
        }
        if (!bind_stage(HwStage::Hull, SwStage::TessellationControl)) {
            return false;
        }
        if (!bind_stage(HwStage::Vertex, SwStage::TessellationEval)) {
            return false;
        }
        if (!bind_stage(HwStage::Local, SwStage::Vertex)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHsEsGs:
        if (!instance.IsTessellationSupported()) {
            return refuse("no tessellation on this GPU");
        }
        if (!instance.IsGeometryStageSupported()) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return refuse("no geometry shaders on this GPU");
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return refuse("on-chip geometry or stream-out");
        }
        if (!bind_stage(HwStage::Hull, SwStage::TessellationControl)) {
            return false;
        }
        if (!bind_stage(HwStage::Export, SwStage::TessellationEval)) {
            return false;
        }
        if (!bind_stage(HwStage::Local, SwStage::Vertex)) {
            return false;
        }
        if (!bind_stage(HwStage::Geometry, SwStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::Vs:
        bind_stage(HwStage::Vertex, SwStage::Vertex);
        break;
    default:
        LOG_WARNING(Render_Vulkan, "unimplemented shader stage {}", (u32)regs.stage_enable.raw);
        return refuse("an unimplemented stage combination");
    }

    // B4S, 2026-12-08 (B4S_ASYNC_TRANSLATE): a stage translating in the background: no key this time
    if (!sel.worker && translation_deferred) {
        return false;
    }

    const auto* vs_info = sel.infos[static_cast<u32>(SwStage::Vertex)];
    if (vs_info && sel.fetch_shader && !instance.IsVertexInputDynamicState()) {
        // Without vertex input dynamic state, the pipeline needs to specialize on format.
        // Stride will still be handled outside the pipeline using dynamic state.
        u32 vertex_binding = 0;
        for (const auto& attrib : sel.fetch_shader->attributes) {
            const auto& buffer = attrib.GetSharp(*vs_info);
            ASSERT_MSG(vertex_binding < MaxVertexBufferCount,
                       "Vertex attribute binding count exceeded limit: {} >= {}", vertex_binding,
                       MaxVertexBufferCount);
            key.vertex_buffer_formats[vertex_binding++] =
                Vulkan::LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
        }
    }

    return true;
}

bool PipelineCache::RefreshComputeKey() {
    Shader::Backend::Bindings binding{};
    const auto& cs_pgm = liverpool->GetCsRegs();
    const auto cs_params = AmdGpu::GetParams(cs_pgm);
    std::tie(sel.infos[0], sel.modules[0], sel.fetch_shader, compute_key.value) =
        GetProgram(sel, HwStage::Compute, SwStage::Compute, cs_params, binding);
    return true;
}

vk::ShaderModule PipelineCache::CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                              const std::span<const u32>& code, size_t perm_idx,
                                              Shader::Backend::Bindings& binding) {
    LOG_INFO(Render_Vulkan, "Compiling {} shader {:#x} {}", info.hw_stage, info.pgm_hash,
             perm_idx != 0 ? "(permutation)" : "");
    DumpShader(code, info.pgm_hash, info.hw_stage, perm_idx, "bin");
    CompileTimer timer{&g_b4s_translate_ns, &stats.translate_ns}; // B4S, 2026-12-08: by kind

    const auto ir_program = Shader::TranslateProgram(code, pools, info, runtime_info, profile);
    auto spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, ir_program, binding);
    DumpShader(spv, info.pgm_hash, info.hw_stage, perm_idx, "spv");

    vk::ShaderModule module;

    auto patch = GetShaderPatch(info.pgm_hash, info.hw_stage, perm_idx, "spv");
    const bool is_patched = patch && EmulatorSettings.IsPatchShaders();
    if (is_patched) {
        LOG_INFO(Loader, "Loaded patch for {} shader {:#x}", info.hw_stage, info.pgm_hash);
        module = CompileSPV(*patch, instance.GetDevice());
    } else {
        module = CompileSPV(spv, instance.GetDevice());
    }

    // B4S: a permutation in the slot layout is not stored under its index (its SPIR-V would take the file of the
    // sequential permutation another session saved there): GetProgram stores it under its content (§21.1).
    if (!runtime_info.slot_layout.Enabled()) {
        RegisterShaderBinary(std::move(spv), info.pgm_hash, perm_idx);
    } else {
        slot_spv = spv;
    }

    const auto name = GetShaderName(info.hw_stage, info.pgm_hash, perm_idx);
    Vulkan::SetObjectName(instance.GetDevice(), module, name);
    if (EmulatorSettings.IsShaderCollect()) {
        DebugState.CollectShader(name, info.sw_stage, module, spv, code,
                                 patch ? *patch : std::span<const u32>{}, is_patched);
    }
    return module;
}

PipelineCache::Result PipelineCache::GetProgram(PipelineSelection& sel, HwStage hw_stage,
                                                SwStage sw_stage,
                                                const Shader::ShaderParams& params,
                                                Shader::Backend::Bindings& binding) {
    // B4S, 2026-12-08 (B4S_ASYNC_TRANSLATE): a stage before this one translates in the background, so this draw is
    // dropped (GetGraphicsPipeline counts it); this stage's bindings would start after that stage's anyway.
    if (!sel.worker && translation_deferred) {
        return {};
    }
    auto runtime_info = BuildRuntimeInfo(sel, hw_stage, sw_stage);
    if (sel.worker) {
        // engine: draw-preparation worker: look up only, with the worker's own Info copy.
        auto& worker = *sel.worker;
        std::shared_lock lk{programs_mutex};
        const auto found_program = program_cache.find(params.hash);
        if (found_program == program_cache.end() || !found_program->second->info_template) {
            worker.failed = true;
            return {};
        }
        const Program* program = found_program->second.get();
        auto [it_info, new_info] = worker.infos.try_emplace(program, *program->info_template);
        auto& info = it_info->second.info;
        // B4S =mesh (design doc §19.3): a draw in the slot layout needs the binding table of its IRO in the Info the
        // specialization is made from (GetSlotState), as the program's has it once the GPU thread translated the
        // permutation (AdoptSlotState into info_template, under programs_mutex): this worker's copy may predate it.
        if (runtime_info.slot_layout.Enabled() && info.slot_iro_hash != runtime_info.slot_layout.iro_hash &&
            program->info_template->slot_iro_hash == runtime_info.slot_layout.iro_hash) {
            Shader::AdoptSlotState(info, *program->info_template);
        }
        info.pgm_base = params.Base();
        info.user_data = params.user_data;
        // The walk of resource tables and the fetch shader parse read guest memory through
        // pointers in the registers; ahead of the GPU thread that memory may already be
        // reused. A fault returns here (runtime_fault_recover) and the draw is left to the GPU
        // thread. A jump out of the specialization leaks its partial allocations (rare).
        sigjmp_buf recover;
        if (sigsetjmp(recover, 0)) {
            worker.failed = true;
            return {};
        }
        runtime_fault_recover = &recover;
        info.RefreshFlatBuf();
        auto spec = Shader::StageSpecialization(info, runtime_info, profile, binding);
        runtime_fault_recover = nullptr;
        // B4S: the permutation this worker found last for the program first, as the GPU thread does
        // (last_used): StageSpecialization::operator== was ~6 % of the workers in the battle profile.
        auto& last = it_info->second.last_module;
        const auto it = last < program->modules.size() && program->modules[last].spec == spec
                            ? program->modules.begin() + last
                            : std::ranges::find(program->modules, spec, &Program::Module::spec);
        if (it == program->modules.end()) {
            worker.failed = true;
            return {};
        }
        last = std::distance(program->modules.begin(), it);
        info.AddBindings(binding);
        const size_t perm_idx = std::distance(program->modules.begin(), it);
        worker.stages.push_back(
            {program, params.hash, hw_stage, info.pgm_base, &info.flattened_ud_buf});
        return std::make_tuple(&info, it->module, it->spec.fetch_shader_data,
                               HashCombine(params.hash, perm_idx));
    }

    auto it_pgm = program_cache.find(params.hash); // this thread is the only writer
    bool background_unused = false; // B4S, 2026-12-08: translated here now, not deferred again
    if (it_pgm == program_cache.end() && !pending_translations.empty()) {
        // B4S, 2026-12-08: this program's translation in the background (DeferTranslation): a draw that may go
        // without it waits no more than one that started it; any other takes the job over if still queued, or waits.
        if (const auto pend = pending_translations.find(params.hash); pend != pending_translations.end()) {
            const std::shared_ptr<PendingTranslation> job = pend->second;
            bool done;
            {
                std::scoped_lock lk{job->mutex};
                done = job->done;
            }
            if (!done && defer_ctx.active && AsyncSkippable(sel, defer_ctx.indirect)) {
                translation_deferred = true;
                return {};
            }
            const bool here = !done && job->Claim();
            if (here) {
                CompileTimer timer{&g_b4s_translate_ns, &stats.translate_ns};
                ++stats.translate_new;
                RunTranslation(*job);
            } else if (!done) {
                const auto start = std::chrono::steady_clock::now();
                std::unique_lock lk{job->mutex};
                job->cv.wait(lk, [&] { return job->done; });
                const u64 ns = NsSince(start);
                g_bb_compile_ns += ns;
                g_b4s_wait_ns.fetch_add(ns, std::memory_order_relaxed);
                stats.wait_ns += ns;
                ++stats.waits;
            }
            pending_translations.erase(params.hash);
            if (!here) {
                ++stats.bg_translations;
                stats.bg_translation_ns += job->ns;
                stats.bg_translation_max_ns = std::max(stats.bg_translation_max_ns, job->ns);
            }
            if (job->unused) {
                // The GPU thread translates it below, as without the switch.
                background_unused = true;
                ++stats.bg_translation_unused;
                if (job->module) {
                    instance.GetDevice().destroyShaderModule(job->module);
                }
                static u32 told = 0;
                if (told++ < 8) {
                    std::printf("GPU: background translation of %s shader %016llx not used: %s\n",
                                job->hw_stage == HwStage::Vertex ? "vertex" : "pixel",
                                static_cast<unsigned long long>(params.hash), job->unused);
                }
            } else {
                // Adopted as the program's permutation 0, as the translation below would have made it.
                auto new_program = std::make_unique<Program>(hw_stage, sw_stage, params);
                new_program->info = std::move(*job->info);
                new_program->info.pgm_base = params.Base();
                new_program->info.user_data = params.user_data;
                auto spec = std::move(*job->spec);
                spec.info = &new_program->info;
                RegisterShaderBinary(std::move(job->spv), params.hash, 0);
                SaveShaderMeta(HashCombine(params.hash, 0), std::move(job->meta));
                new_program->AddPermut(job->module, std::move(spec));
                new_program->info_template = std::make_unique<Shader::Info>(new_program->info);
                {
                    std::unique_lock lk{programs_mutex};
                    program_cache.emplace(params.hash, std::move(new_program));
                }
                it_pgm = program_cache.find(params.hash);
            }
        }
    }
    if (it_pgm == program_cache.end() && defer_ctx.active && !background_unused &&
        DeferTranslation(sel, hw_stage, sw_stage, params, runtime_info, binding)) {
        translation_deferred = true; // B4S, 2026-12-08: B4S_ASYNC_TRANSLATE
        return {};
    }
    if (it_pgm == program_cache.end()) {
        ++stats.translate_new; // B4S, 2026-12-08
        auto new_program = std::make_unique<Program>(hw_stage, sw_stage, params);
        auto start = binding;
        const auto module =
            CompileModule(new_program->info, runtime_info, params.code, 0, binding);
        auto spec = Shader::StageSpecialization(new_program->info, runtime_info, profile, start);
        const auto perm_hash = HashCombine(params.hash, 0);

        RegisterShaderMeta(new_program->info, spec.fetch_shader_data, spec, perm_hash, 0);
        // B4S §21.1: a slot-layout permutation under its content
        const u64 slot_content = runtime_info.slot_layout.Enabled()
                                     ? RegisterSlotPermutation(new_program->info, spec.fetch_shader_data, spec,
                                                               params.hash, std::move(slot_spv))
                                     : 0;
        new_program->AddPermut(module, std::move(spec));
        new_program->modules.back().slot_content = slot_content;
        new_program->info_template = std::make_unique<Shader::Info>(new_program->info);
        Program* program = new_program.get();
        {
            std::unique_lock lk{programs_mutex};
            program_cache.emplace(params.hash, std::move(new_program));
        }
        return std::make_tuple(&program->info, module, program->modules[0].spec.fetch_shader_data,
                               perm_hash);
    }

    auto& program = it_pgm.value();
    if (!program->info_template) {
        // Programs loaded by the pipeline cache warm-up get their template on first use.
        std::unique_lock lk{programs_mutex};
        program->info_template = std::make_unique<Shader::Info>(program->info);
    }
    auto& info = program->info;
    info.pgm_base = params.Base(); // Needs to be actualized for inline cbuffer address fixup
    info.user_data = params.user_data;
    info.RefreshFlatBuf();
    auto spec = Shader::StageSpecialization(info, runtime_info, profile, binding);

    size_t perm_idx = program->modules.size();
    u64 perm_hash = HashCombine(params.hash, perm_idx);

    vk::ShaderModule module{};

    // engine: consecutive draws of a program almost always use the same permutation.
    auto it = program->last_used < program->modules.size() &&
                      program->modules[program->last_used].spec == spec
                  ? program->modules.begin() + program->last_used
                  : std::ranges::find(program->modules, spec, &Program::Module::spec);
    if (it != program->modules.end()) {
        program->last_used = std::distance(program->modules.begin(), it);
    }
    if (it == program->modules.end()) {
        ++stats.translate_perm; // B4S, 2026-12-08
        auto new_info = Shader::Info(hw_stage, sw_stage, params);
        module = CompileModule(new_info, runtime_info, params.code, perm_idx, binding);
        // B4S slot layout: the program's Info carries the binding table of the slot layout last
        // compiled (one IRO per program binary), and the permutation's specialization knows it now
        const bool slot_layout = runtime_info.slot_layout.Enabled();
        if (slot_layout) {
            Shader::AdoptSlotState(info, new_info);
            spec.slot_state = Shader::GetSlotState(info, runtime_info);
        }

        RegisterShaderMeta(info, spec.fetch_shader_data, spec, perm_hash, perm_idx);
        // B4S §21.1: a slot-layout permutation under its content
        const u64 slot_content =
            slot_layout ? RegisterSlotPermutation(info, spec.fetch_shader_data, spec, params.hash, std::move(slot_spv))
                        : 0;
        std::unique_lock lk{programs_mutex};
        if (slot_layout && program->info_template) {
            Shader::AdoptSlotState(*program->info_template, new_info);
        }
        program->AddPermut(module, std::move(spec));
        program->modules.back().slot_content = slot_content;
    } else {
        info.AddBindings(binding);
        module = it->module;
        perm_idx = std::distance(program->modules.begin(), it);
        perm_hash = HashCombine(params.hash, perm_idx);
    }
    return std::make_tuple(&program->info, module,
                           program->modules[perm_idx].spec.fetch_shader_data, perm_hash);
}

bool PipelineCache::DeferTranslation(const PipelineSelection& selection, HwStage hw_stage, SwStage sw_stage,
                                     const Shader::ShaderParams& params, const Shader::RuntimeInfo& runtime_info,
                                     const Shader::Backend::Bindings& start) {
    // Vertex and pixel shaders of geometry that may go without its pipeline for a frame (AsyncSkippable: a pass drawn
    // every frame, not a full-screen pass, not indirect, not while loading); not the slot layout (its permutations
    // are registered by content), not with shader dumps, patches or collection (CompileModule's debug paths).
    if (!AsyncTranslate() || selection.worker || (hw_stage != HwStage::Vertex && hw_stage != HwStage::Fragment) ||
        !selection.regs || selection.regs->stage_enable.raw != AmdGpu::ShaderStageEnable::VgtStages::Vs ||
        runtime_info.slot_layout.Enabled() || EmulatorSettings.IsDumpShaders() || EmulatorSettings.IsPatchShaders() ||
        EmulatorSettings.IsShaderCollect() || !AsyncSkippable(selection, defer_ctx.indirect)) {
        return false;
    }
    EnsureCompiler();
    auto job = std::make_shared<PendingTranslation>();
    job->hw_stage = hw_stage;
    job->sw_stage = sw_stage;
    job->pgm_hash = params.hash;
    std::copy_n(params.user_data.begin(), job->user_data.size(), job->user_data.begin());
    job->code = params.code;
    job->runtime_info = runtime_info;
    job->start = start;
    job->submitted = std::chrono::steady_clock::now();
    pending_translations.emplace(params.hash, job);
    // Ahead of queued pipeline jobs: the draw's pipeline can only be asked for once its programs exist.
    compiler->Submit(
        [this, job] {
            if (job->Claim()) {
                RunTranslation(*job);
            }
        },
        true);
    return true;
}

void PipelineCache::RunTranslation(PendingTranslation& job) {
    static thread_local Shader::Pools worker_pools;
    const auto started = std::chrono::steady_clock::now();
    const Shader::ShaderParams params{
        .user_data = std::span<const u32, Shader::ShaderParams::NumShaderUserData>{job.user_data},
        .code = job.code,
        .hash = job.pgm_hash};
    job.info.emplace(job.hw_stage, job.sw_stage, params);
    sigjmp_buf recover;
    if (sigsetjmp(recover, 0) == 0) {
        runtime_fault_recover = &recover;
        try {
            auto binding = job.start;
            const auto ir_program =
                Shader::TranslateProgram(job.code, worker_pools, *job.info, job.runtime_info, profile);
            job.spv = Shader::Backend::SPIRV::EmitSPIRV(profile, job.runtime_info, ir_program, binding);
            if (job.info->translation_failed || job.spv.empty()) {
                job.unused = "the translation failed";
            } else {
                // The specialization from the translation's own walk of the resource tables, and from a second walk
                // now: equal unless the guest rewrote them meanwhile (then the GPU thread translates it itself).
                auto spec = Shader::StageSpecialization(*job.info, job.runtime_info, profile, job.start);
                Shader::Info again = *job.info;
                again.RefreshFlatBuf();
                const Shader::StageSpecialization check(again, job.runtime_info, profile, job.start);
                if (!(spec == check)) {
                    job.unused = "the draw's resource tables changed while it translated";
                } else {
                    job.meta = BuildShaderMeta(*job.info, spec.fetch_shader_data, spec, HashCombine(job.pgm_hash, 0), 0);
                    job.spec.emplace(std::move(spec));
                }
            }
        } catch (const std::exception&) {
            job.unused = "the translation threw";
        }
        runtime_fault_recover = nullptr;
    } else {
        runtime_fault_recover = nullptr;
        job.unused = "a fault reading the draw's guest memory";
    }
    worker_pools.ReleaseContents();
    if (!job.unused) {
        job.module = CompileSPV(job.spv, instance.GetDevice());
    }
    const u64 ns = NsSince(started);
    {
        std::scoped_lock lk{job.mutex};
        job.ns = ns;
        job.done = true;
    }
    job.cv.notify_all();
}

std::optional<vk::ShaderModule> PipelineCache::ReplaceShader(vk::ShaderModule module,
                                                             std::span<const u32> spv_code) {
    std::optional<vk::ShaderModule> new_module{};
    for (const auto& [_, program] : program_cache) {
        for (auto& m : program->modules) {
            if (m.module == module) {
                const auto& d = instance.GetDevice();
                d.destroyShaderModule(m.module);
                m.module = CompileSPV(spv_code, d);
                new_module = m.module;
            }
        }
    }
    if (module_related_pipelines.contains(module)) {
        ForgetMemo(); // B4S B4S_SELECT_MEMO: its entries may point to the pipelines erased here
        auto& pipeline_keys = module_related_pipelines[module];
        for (auto& key : pipeline_keys) {
            if (std::holds_alternative<GraphicsPipelineKey>(key)) {
                auto& graphics_key = std::get<GraphicsPipelineKey>(key);
                graphics_pipelines.erase(graphics_key);
            } else if (std::holds_alternative<ComputePipelineKey>(key)) {
                auto& compute_key = std::get<ComputePipelineKey>(key);
                compute_pipelines.erase(compute_key);
            }
        }
    }
    return new_module;
}

std::string PipelineCache::GetShaderName(Shader::HwStage stage, u64 hash,
                                         std::optional<size_t> perm) {
    if (perm) {
        return fmt::format("{}_{:#018x}_{}", stage, hash, *perm);
    }
    return fmt::format("{}_{:#018x}", stage, hash);
}

void PipelineCache::DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage,
                               size_t perm_idx, std::string_view ext) {
    if (!EmulatorSettings.IsDumpShaders()) {
        return;
    }

    using namespace Common::FS;
    const auto dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!std::filesystem::exists(dump_dir)) {
        std::filesystem::create_directories(dump_dir);
    }
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    const auto file = IOFile{dump_dir / filename, FileAccessMode::Create};
    file.WriteSpan(code);
}

std::optional<std::vector<u32>> PipelineCache::GetShaderPatch(u64 hash, Shader::HwStage stage,
                                                              size_t perm_idx,
                                                              std::string_view ext) {

    using namespace Common::FS;
    const auto patch_dir = GetUserPath(PathType::ShaderDir) / "patch";
    if (!std::filesystem::exists(patch_dir)) {
        std::filesystem::create_directories(patch_dir);
    }
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    const auto filepath = patch_dir / filename;
    if (!std::filesystem::exists(filepath)) {
        return {};
    }
    const auto file = IOFile{patch_dir / filename, FileAccessMode::Read};
    std::vector<u32> code(file.GetSize() / sizeof(u32));
    file.Read(code);
    return code;
}
} // namespace Vulkan
