// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <shared_mutex>
#include <variant>
#include <boost/container/static_vector.hpp>
#include <tsl/robin_map.h>
#include "bbport_select_memo.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"

template <>
struct std::hash<vk::ShaderModule> {
    std::size_t operator()(const vk::ShaderModule& module) const noexcept {
        return std::hash<size_t>{}(reinterpret_cast<size_t>((VkShaderModule)module));
    }
};

namespace AmdGpu {
class Liverpool;
}

namespace Serialization {
struct Archive;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;
class Scheduler;
class ShaderCache;

struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
        /// B4S §21.1: a slot-layout permutation's content (its meta and SPIR-V names in the shader cache), 0 when
        /// sequential or not stored.
        u64 slot_content = 0;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = boost::container::small_vector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};
    size_t last_used = 0; ///< bbport: permutation of the previous lookup, compared first
    /// engine: `info` as translated, for draw-preparation workers (they must not read `info`,
    /// whose user data the GPU thread rewrites every draw). Guarded by programs_mutex.
    std::unique_ptr<Shader::Info> info_template;

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, std::move(spec));
    }

    void InsertPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec,
                      size_t perm_idx) {
        modules.resize(std::max(modules.size(), perm_idx + 1)); // <-- beware of realloc
        modules[perm_idx] = {module, std::move(spec)};
    }
};

struct DrawIndirectParams {
    u16 vertex_sgpr_offset;
    u32 instance_sgpr_offset;
};

} // namespace Vulkan

namespace AmdGpu {
union Regs;
}

namespace Vulkan {

/// engine: state of one graphics/compute pipeline selection. The GPU thread owns one
/// (PipelineCache::sel); draw-preparation workers use their own with their register copies.
struct PipelineSelection {
    const AmdGpu::Regs* regs{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    std::optional<Shader::Gcn::FetchShaderData> fetch_shader{};
    GraphicsPipelineKey graphics_key{};
    bool motion = false;
    DrawIndirectParams draw_indirect_params{};
    struct PrepWorker* worker{}; ///< set: read-only selection for a draw-preparation worker
};

/// engine: a draw-preparation worker's own program state (see vk_draw_prep.h).
struct PrepWorker {
    struct Stage {
        const Program* program;
        u64 hash;
        Shader::HwStage hw_stage;
        VAddr pgm_base;
        const std::vector<u32>* flat;
    };
    struct ProgramState {
        explicit ProgramState(const Shader::Info& info_) : info{info_} {}
        Shader::Info info;
        size_t last_module = 0; ///< B4S: this worker's previous permutation of the program, compared first
    };
    // Node-based: stages keep pointers to these Infos while later stages are inserted.
    std::unordered_map<const Program*, ProgramState> infos;
    boost::container::static_vector<Stage, MaxShaderStages> stages;
    bool failed = false;
};

struct PreparedDraw;

class PipelineCompiler;

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, Scheduler& scheduler,
                           AmdGpu::Liverpool* liverpool, u32 sparse_page_shift);
    ~PipelineCache();

    void WarmUp();
    void Sync();

    bool LoadComputePipeline(Serialization::Archive& ar);
    bool LoadGraphicsPipeline(Serialization::Archive& ar);
    bool LoadPipelineStage(Serialization::Archive& ar, size_t stage);

    /// `indirect`: the draw's arguments are in memory (bbport: never skipped while compiling).
    /// B4S `trust_prepared_flat` (B4S_NDRAW_NATIVE=mesh, design doc §19.4): a native draw whose SRT walk reads only
    /// its run's ring tables: with the registers matched, a prepared draw's flattened user data is taken as it is.
    const GraphicsPipeline* GetGraphicsPipeline(const DrawIndirectParams params = {},
                                                const PreparedDraw* prepared = nullptr,
                                                bool indirect = false, bool trust_prepared_flat = false);

    /// engine: worker side of draw preparation: selects the pipeline key for `sel.regs` without
    /// creating anything. False when a program or permutation does not exist yet.
    bool PrepareGraphicsPipeline(PipelineSelection& sel);

    /// engine: GPU-thread side: the pipeline for a prepared draw after checking that registers
    /// and flattened user data match; null to take the regular path. B4S `trust_flat`: see GetGraphicsPipeline.
    const GraphicsPipeline* TryPreparedPipeline(const PreparedDraw& prepared, bool trust_flat = false);

    /// engine: the prepared draw the last GetGraphicsPipeline used, or null (regular path).
    [[nodiscard]] const PreparedDraw* UsedPrepared() const noexcept {
        return used_prepared;
    }
    /// B4S §19.4: whether the last GetGraphicsPipeline took the prepared draw's flattened user data as it was.
    [[nodiscard]] bool UsedTrustedFlat() const noexcept {
        return used_trusted_flat;
    }
    /// B4S B4S_SELECT_MEMO (docs/research/native-engine-2026-12-10.md §6): whether the last GetGraphicsPipeline's
    /// pipeline came from the selection memo (no prepared draw, no regular selection).
    [[nodiscard]] bool UsedMemo() const noexcept {
        return used_memo;
    }

    /// B4S M2: the GPU thread's selection state as the last GetGraphicsPipeline left it (its stages' Infos
    /// and runtime infos: why a pipeline asked for in the slot layout was not built).
    [[nodiscard]] const PipelineSelection& Selection() const noexcept {
        return sel;
    }

    const ComputePipeline* GetComputePipeline();

    using Result = std::tuple<const Shader::Info*, vk::ShaderModule,
                              std::optional<Shader::Gcn::FetchShaderData>, u64>;
    Result GetProgram(PipelineSelection& sel, Shader::HwStage stage, Shader::SwStage l_stage,
                      const Shader::ShaderParams& params, Shader::Backend::Bindings& binding);

    std::optional<vk::ShaderModule> ReplaceShader(vk::ShaderModule module,
                                                  std::span<const u32> spv_code);

    static std::string GetShaderName(Shader::HwStage stage, u64 hash,
                                     std::optional<size_t> perm = {});

    auto& GetProfile() const {
        return profile;
    }

private:
    /// GetGraphicsPipeline's selection after the prepared draw: the key from the registers, the programs and their
    /// permutations, the pipeline found, compiled in the background or created (the path before B4S_SELECT_MEMO).
    const GraphicsPipeline* SelectGraphicsPipeline(const DrawIndirectParams params, bool indirect);
    /// B4S B4S_SELECT_MEMO (shim/bbport_select_memo.h, docs/research/native-engine-2026-12-10.md §6): the pipeline
    /// by the identity of what the selection reads; null when off (unset or 0).
    struct SelectMemo;
    struct MemoProbe;
    std::unique_ptr<SelectMemo> select_memo;
    const GraphicsPipeline* SelectWithMemo(const DrawIndirectParams params);
    bool MemoKey(MemoProbe& probe);
    bool MemoFetch(BbSelectMemo::Hasher& hasher, const Shader::Info& info);
    /// Empties the memo: called wherever pipelines or programs are destroyed (the recipe prebuild, a damaged cache,
    /// a replaced shader), so no entry outlives what it points to.
    void ForgetMemo();
    void ReportMemo();
    bool RefreshGraphicsKey(PipelineSelection& sel);
    bool RefreshGraphicsStages(PipelineSelection& sel);
    bool RefreshComputeKey();

    void DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    std::string_view ext);
    std::optional<std::vector<u32>> GetShaderPatch(u64 hash, Shader::HwStage stage, size_t perm_idx,
                                                   std::string_view ext);
    vk::ShaderModule CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                   const std::span<const u32>& code, size_t perm_idx,
                                   Shader::Backend::Bindings& binding);
    const Shader::RuntimeInfo& BuildRuntimeInfo(PipelineSelection& sel, Shader::HwStage stage,
                                                Shader::SwStage l_stage);

    /// B4S B4S_NDRAW_NATIVE=mesh (docs/research/ndraw-native-design.md §21.1): slot-layout pipelines stored by
    /// content and rebuilt in the slot layout by the warm-up (vk_pipeline_serialization.cpp).
    bool LoadSlotStage(u64 pgm_hash, u64 content, u32 stage, GraphicsPipelineKey& key,
                       std::array<const Shader::Info*, MaxShaderStages>& infos,
                       std::array<Shader::RuntimeInfo, MaxShaderStages>& runtime_infos,
                       std::array<vk::ShaderModule, MaxShaderStages>& modules,
                       std::optional<Shader::Gcn::FetchShaderData>& fetch);
    u32 PreloadSlotPipelines(std::vector<std::vector<u8>>& records);
    /// Per stage of the selection, its program and the stored content of its permutation (0 when it has none).
    std::array<std::pair<u64, u64>, MaxShaderStages> SlotStages(const PipelineSelection& selection) const;
    std::vector<u32> slot_spv; ///< CompileModule's SPIR-V of a slot-layout permutation, for GetProgram to store
    void PrebuildFromRecipe();

    /// B4S BB_WARMUP_THREADS (vk_pipeline_serialization.cpp): cached pipelines are prepared (key,
    /// stage metas, shader modules) on the calling thread, then created by the driver on worker
    /// threads on the big cores, pipelines of BB_WARMUP_FIRST's programs first.
    struct PreloadJob;
    bool PreparePreload(Serialization::Archive& ar, bool compute, PreloadJob& job);
    u32 PreloadParallel(std::vector<std::vector<u8>>& blobs, u32 threads, u32& damaged,
                        const char* what, std::vector<u8>* created = nullptr);

public:
    [[nodiscard]] bool IsPipelineCacheDirty() const {
        return num_new_pipelines > 0;
    }

    /// engine: stores the driver pipeline cache while workers are idle (game-local user/cache).
    void MaybeSavePipelineCache();
    void SavePipelineCache();
    /// B4S, 2026-12-08: the GPU thread's flip; ends the frame whose draws MaybeSavePipelineCache counts.
    void NoteFlip() {
        last_frame_draws = frame_draws;
        frame_draws = 0;
    }
    [[nodiscard]] bool PipelineCompilersIdle();

private:
    const Instance& instance;
    Scheduler& scheduler;
    AmdGpu::Liverpool* liverpool;
    DescriptorHeap desc_heap;
    vk::UniquePipelineCache pipeline_cache;
    std::filesystem::path pipeline_cache_path; ///< on-disk driver cache (game's user/cache dir)
    std::chrono::steady_clock::time_point last_cache_save{};
    u32 saved_new_pipelines = 0;
    u32 save_polls = 0; ///< B4S: MaybeSavePipelineCache calls (the clock read every 64th)
    u32 frame_draws = 0;      ///< B4S, 2026-12-08: draws since the last flip (GetGraphicsPipeline)
    u32 last_frame_draws = ~0u; ///< the draws of the frame before (none counted yet: not light)
    vk::UniquePipelineLayout pipeline_layout;
    Shader::Profile profile{};
    Shader::Pools pools;
    tsl::robin_map<size_t, std::unique_ptr<Program>> program_cache;
    /// engine: exclusive for program/permutation insertions, shared for worker lookups.
    std::shared_mutex programs_mutex;
    u64 prepared_hits = 0, prepared_misses = 0;
    const PreparedDraw* used_prepared = nullptr;
    bool used_trusted_flat = false; ///< B4S §19.4
    bool used_memo = false;         ///< B4S B4S_SELECT_MEMO
    tsl::robin_map<ComputePipelineKey, std::unique_ptr<ComputePipeline>> compute_pipelines;
    tsl::robin_map<GraphicsPipelineKey, std::unique_ptr<GraphicsPipeline>> graphics_pipelines;
    PipelineSelection sel{}; ///< GPU thread selection state
    ComputePipelineKey compute_key{};
    u32 num_new_pipelines{}; // new pipelines added to the cache since the game start

    // Only if Config::collectShadersForDebug()
    tsl::robin_map<vk::ShaderModule,
                   std::vector<std::variant<GraphicsPipelineKey, ComputePipelineKey>>>
        module_related_pipelines;

    /// engine BB_ASYNC_PIPELINES: a new graphics pipeline of a pass drawn every frame is compiled
    /// on worker threads (PipelineCompiler) while its draws go without it for a frame or two,
    /// instead of the game standing still for the driver (18 ms a pipeline on a GTX 1060, 1-4 s
    /// hitches on a first session). Other passes (one-time renders) compile at once, as before.
    struct PendingPipeline;
    /// B4S, 2026-12-08: `why`: the reason a draw may not go without its pipeline (null when it may).
    bool AsyncSkippable(const PipelineSelection& sel, bool indirect, const char** why = nullptr);
    /// B4S, 2026-12-10: the last AsyncSkippable let a draw of 12 indices or fewer go without (B4S_ASYNC_SMALL=depth).
    bool small_async = false;
    const GraphicsPipeline* FinishPipeline(const GraphicsPipelineKey& key, PendingPipeline& job);
    tsl::robin_map<GraphicsPipelineKey, std::shared_ptr<PendingPipeline>> pending_graphics;
    u64 async_started = 0, async_skipped = 0, async_waited = 0; ///< statistics

    /// B4S, 2026-12-08 (docs/research/opt-plan-A-stutter.md L2): the GPU thread's side of the compile workers.
    void EnsureCompiler();
    /// Runs a background pipeline creation (on a worker, or on the GPU thread when it takes a job still queued).
    void RunPipelineJob(PendingPipeline& job);
    /// A pipeline the driver did not create: one log line; it stays in graphics_pipelines without a Handle, so it
    /// is not created again, and it is not stored in the shader cache (a stored one wiped the whole cache at the
    /// next start: WarmUp counts it as a damaged entry).
    void NoteFailedPipeline(const GraphicsPipelineKey& key, const GraphicsPipeline& pipeline, bool background);
    /// Every 5 s: draws dropped and compile work, one or two lines when there was any (GetGraphicsPipeline).
    void ReportPipelineStats();
    /// B4S_ASYNC_TRANSLATE: a new program of a draw that may go without it for a frame or two (AsyncSkippable) is
    /// translated (GCN to SPIR-V, shader module) on a compile worker; the draw is dropped until it is adopted.
    struct PendingTranslation;
    bool DeferTranslation(const PipelineSelection& sel, Shader::HwStage hw_stage, Shader::SwStage sw_stage,
                          const Shader::ShaderParams& params, const Shader::RuntimeInfo& runtime_info,
                          const Shader::Backend::Bindings& start);
    void RunTranslation(PendingTranslation& job);
    tsl::robin_map<u64, std::shared_ptr<PendingTranslation>> pending_translations;
    struct DeferContext {
        bool active = false;   ///< GetGraphicsPipeline's own selection (not compute, warm-up or workers)
        bool indirect = false; ///< its draw is indirect (never skipped)
    } defer_ctx;
    bool translation_deferred = false; ///< a stage of this draw is being translated in the background
    const char* refused_why = nullptr; ///< why RefreshGraphicsKey refused the draw (for the drop count)
    u32 report_frame = ~0u, report_second = 0;
    struct PipelineStats {
        u64 drop_failed = 0, drop_slot = 0, drop_refused = 0, drop_translating = 0, drop_pending_wait = 0;
        u64 drop_small = 0; ///< B4S_ASYNC_SMALL: small draws gone without their pipeline while it compiles
        u64 failed_pipelines = 0;
        u64 translate_new = 0, translate_perm = 0, translate_ns = 0; ///< on the GPU thread
        u64 sync_pipelines = 0, sync_pipeline_ns = 0;               ///< on the GPU thread
        u64 waits = 0, wait_ns = 0, taken_over = 0;                 ///< for background jobs
        u64 bg_pipelines = 0, bg_pipeline_ns = 0, bg_pipeline_max_ns = 0;
        u64 bg_translations = 0, bg_translation_ns = 0, bg_translation_max_ns = 0, bg_translation_unused = 0;
        const char* refused_first = nullptr;
        u64 sync_why[5] = {}; ///< pipelines created on the GPU thread by AsyncSkippable's reason (SyncReason)
    } stats;
    u64 recipe_id = 0; ///< SacredFire: the shader recipe of this session (0: none)
    std::unique_ptr<PipelineCompiler> compiler; ///< last: its threads are joined first
};

} // namespace Vulkan
