// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <thread>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <cstring>
#include <string>
#include <utility>
#ifndef _WIN32
#include <dlfcn.h>
#if !defined(__ANDROID__) || __ANDROID_API__ >= 33 // B4S: execinfo is API 33+ on bionic
#include <execinfo.h>
#endif
#include <unistd.h>
#endif
#include <functional>

#include <boost/container/small_vector.hpp>

#include "bbport_copy.h"
#include "bbport_sections.h"
#include "bbport_frame_memory.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "bbport_timeline.h"
#include "bbport_toggles.h"
#include "bbport_wait_trace.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/thread.h"
#include "imgui/renderer/texture_manager.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "bbport_threads.h"

namespace Vulkan {

std::mutex Scheduler::submit_mutex;

/// B4S (BB_TBR_STATS): render pass counters of the game's scheduler, on its recording side.
struct Scheduler::TbrStats {
    using Reasons = std::array<u64, u32(Tbr::PassEnd::Count)>;
    u64 begins = 0;
    u64 merged = 0;  ///< BB_TBR_MERGE: draws after a clear that continued its pass
    u64 resumed = 0; ///< passes begun again after a cut, with LOAD
    u64 clears = 0;  ///< attachments begun with LOAD_OP_CLEAR
    u64 stores_skipped = 0; ///< BB_TBR_STORE: depth/stencil aspects not stored
    Reasons begun_after{}; ///< begins by the reason the pass before ended (TargetChange: new)
    std::unordered_map<u32, Reasons> by_size; ///< the same for passes begun again, by size
    std::unordered_map<void*, u64> other_callers; ///< who ended passes begun again ("other")
    u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    std::array<u64, 6> outside{}; ///< the Tbr:: counters at the last report
};

/// B4S, 2026-12-08 (BB_TBR_PREPASS): a pass's front. The closure recorded just before the pass's
/// beginRendering runs Record() on the recording thread: it closes the front and records the copies
/// added so far, then one barrier (copy writes before any later read, as FlushBarriers' memory
/// barrier after an upload). The GPU command thread adds copies while the pass is open and the front
/// is not closed; whoever closes it first wins, so neither thread waits for the other. A copy the
/// front no longer takes goes the old way (the pass ends, the copy, a barrier, the pass begins again).
struct Scheduler::PrePass {
    struct Copy {
        vk::Buffer src;
        vk::Buffer dst;
        boost::container::small_vector<vk::BufferCopy, 4> regions;
    };
    std::mutex mutex;
    bool sealed = false;
    boost::container::small_vector<Copy, 4> copies;

    bool Add(vk::Buffer src, vk::Buffer dst, std::span<const vk::BufferCopy> regions) {
        std::scoped_lock lk{mutex};
        if (sealed) {
            return false;
        }
        copies.push_back(Copy{.src = src, .dst = dst});
        copies.back().regions.assign(regions.begin(), regions.end());
        return true;
    }
    void Seal() {
        std::scoped_lock lk{mutex};
        sealed = true;
    }
    void Run(vk::CommandBuffer cmdbuf) {
        boost::container::small_vector<Copy, 4> taken;
        {
            std::scoped_lock lk{mutex};
            sealed = true;
            taken.swap(copies);
        }
        if (taken.empty()) {
            return;
        }
        for (const auto& copy : taken) {
            cmdbuf.copyBuffer(copy.src, copy.dst, u32(copy.regions.size()), copy.regions.data());
        }
        const vk::MemoryBarrier2 barrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        };
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
    }
};

void Scheduler::SealPrePass() {
    if (pre_pass) {
        pre_pass->Seal();
        pre_pass.reset();
    }
}

bool Scheduler::PrePassCopy(u64 window, u64 epoch, vk::Buffer src, vk::Buffer dst,
                            std::span<const vk::BufferCopy> regions) {
    if (!pre_pass || !is_rendering || window != pre_pass_window || epoch != pre_pass_epoch ||
        !pre_pass->Add(src, dst, regions)) {
        return false;
    }
    return true;
}

namespace {
// engine: ProducerScope state of this thread: the producer function it is in (any scheduler).
thread_local const char* producer_scope_where = nullptr;
std::atomic<u32> producer_reports{0};

/// Names a thread of this process (its comm).
std::string ThreadName(u32 tid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/comm", tid);
    std::string name = "?";
    if (FILE* file = std::fopen(path, "r")) {
        char buffer[32]{};
        if (std::fgets(buffer, sizeof(buffer), file)) {
            name = buffer;
            if (!name.empty() && name.back() == '\n') {
                name.pop_back();
            }
        }
        std::fclose(file);
    }
    return name;
}

void ReportProducer(const char* what, u32 other, const char* other_where, const char* where) {
    if (producer_reports.fetch_add(1, std::memory_order_relaxed) >= 8) {
        return;
    }
    const u32 self = u32(gettid());
    std::fprintf(stderr,
                 "Scheduler: %s: thread %u (%s) entering %s while thread %u (%s) is in %s\n",
                 what, self, ThreadName(self).c_str(), where, other, ThreadName(other).c_str(),
                 other_where ? other_where : "?");
#if !defined(_WIN32) && (!defined(__ANDROID__) || __ANDROID_API__ >= 33)
    void* frames[24];
    const int depth = backtrace(frames, 24);
    backtrace_symbols_fd(frames, depth, 2);
#endif
}
} // namespace

void Scheduler::ProducerScope::Enter(const char* where) noexcept {
    previous_where = producer_scope_where;
    static thread_local const u32 tid = u32(gettid());
    producer_scope_where = where;
    u32 expected = 0;
    if (scheduler.producer_tid.compare_exchange_strong(expected, tid,
                                                       std::memory_order_acq_rel)) {
        outer = true;
        scheduler.producer_where.store(where, std::memory_order_relaxed);
        return;
    }
    if (expected != tid) {
        ReportProducer("CONCURRENT recording", expected,
                       scheduler.producer_where.load(std::memory_order_relaxed), where);
    }
}

void Scheduler::ProducerScope::Leave() noexcept {
    producer_scope_where = previous_where;
    if (outer) {
        scheduler.producer_tid.store(0, std::memory_order_release);
    }
}

namespace {

/// engine: Vulkan recording threads: BB_VK_RECORD_THREADS, else 2 from 8 hardware threads and 3
/// from 12. One thread records ~75% of a core at 200 FPS (4 cores / 8 threads); the segments
/// let the stream use more than one.
u32 RecordingThreadCount() {
    if (const char* env = std::getenv("BB_VK_RECORD_THREADS")) {
        return std::clamp(std::atoi(env), 1, 8);
    }
    // engine: one recording worker by default. Multiple segments are independent command
    // buffers, but inline guest data and the dynamic state handoff only became stable in
    // testing with a single recorder; BB_VK_RECORD_THREADS=N opts into more.
    return 1;
}

vk::CommandBuffer BeginCommandBuffer(CommandPool& pool) {
    const vk::CommandBuffer cmdbuf = pool.Commit();
    Check(cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}));
    return cmdbuf;
}

} // namespace

Scheduler::Scheduler(const Instance& instance, bool threaded_recording)
    : instance{instance}, work_semaphore{instance}, command_pool{instance, &work_semaphore} {
    crumb_stream = Breadcrumbs::NewStream(
        instance, threaded_recording ? "draws: game and presenter" : "presentation");
    // engine: BB_VK_RECORD_THREAD=0 records on the calling thread.
    const char* env = std::getenv("BB_VK_RECORD_THREAD");
    if (threaded_recording && !(env && env[0] == '0')) {
        record_chunk = AcquireChunk();
        ordered_chunk = AcquireChunk();
        // A segment of ~64 KiB of closures is ~60 draws: a frame of ~700 draws gives each
        // thread several segments, and the render passes a cut reopens stay few.
        const char* segment_kb = std::getenv("BB_VK_SEGMENT_KB");
        split_bytes = size_t(segment_kb ? std::max(1, std::atoi(segment_kb)) : 64) * 1024;
        const u32 count = RecordingThreadCount();
        for (u32 i = 0; i < count; ++i) {
            auto worker = std::make_unique<Worker>();
            if (i == 0) {
                worker->pool = &command_pool;
            } else {
                worker->own_pool = std::make_unique<CommandPool>(instance, &work_semaphore);
                worker->pool = worker->own_pool.get();
            }
            workers.push_back(std::move(worker));
        }
        for (u32 i = 0; i < count; ++i) {
            workers[i]->thread =
                std::jthread(std::bind_front(&Scheduler::RecorderThread, this), i);
        }
        std::printf("GPU: %u Vulkan recording thread%s, segments of %zu KiB\n", count,
                    count == 1 ? "" : "s", split_bytes / 1024);
    }
#if TRACY_GPU_ENABLED
    profiler_scope = reinterpret_cast<tracy::VkCtxScope*>(std::malloc(sizeof(tracy::VkCtxScope)));
#endif
    // engine BB_ASYNC_SUBMIT (default on; 0: off): submissions go out from the recording threads
    // once their segments are recorded, instead of this thread waiting for them (~65 us each).
    if (!workers.empty()) {
        const char* async = std::getenv("BB_ASYNC_SUBMIT");
        async_submit = !async || async[0] != '0';
        if (async_submit) {
            std::printf("GPU: submissions go out from the recording threads (BB_ASYNC_SUBMIT)\n");
        }
    }
    AllocateWorkerCommandBuffers();
    priority_pending_ops_thread =
        std::jthread(std::bind_front(&Scheduler::PriorityPendingOpsThread, this));
    // B4S (BB_TBR_STATS): the game's passes only (the presenter has a scheduler of its own).
    if (threaded_recording && Tbr::Stats()) {
        tbr_stats = std::make_unique<TbrStats>();
        Tbr::stats_on = true;
    }
    // The variables are read now: each prints a line when it is on.
    Tbr::MergeClears();
    Tbr::StoreNone();
    Tbr::ElideBarriers();
    // B4S (BB_TBR_DISCARD): the game's passes only, like the statistics.
    if (threaded_recording && Tbr::Discard()) {
        tbr_discard = std::make_unique<Tbr::DiscardPredictor>();
    }
    // B4S BB_REC_COPYFENCE: only with BB_REC_NOTIFY (the per-copy store it replaces).
    if (threaded_recording && Rec::BatchNotify()) {
        Rec::copy_fence = Rec::CopyFence();
    }
}

Scheduler::~Scheduler() {
    if (!workers.empty()) {
        SyncRecording();
        for (auto& worker : workers) {
            worker->thread.request_stop(); // wakes its wait on worker->cv
        }
        for (auto& worker : workers) {
            worker->thread.join();
        }
    }
#if TRACY_GPU_ENABLED
    std::free(profiler_scope);
#endif
}

void Scheduler::BeginRendering(const RenderState& new_state) {
    // B4S BB_TBR_PREPASS: ArmPrePass asks for this call only; one that begins no pass drops it.
    const bool armed = std::exchange(pre_pass_armed, false);
    if (is_rendering && render_state == new_state) {
        return;
    }
    // B4S (BB_TBR_MERGE): the draws after the clear that began this pass continue it. The clear
    // state differs from theirs only in its load ops: ending the pass here stored every attachment
    // and the next begin loaded it again (a cleared shadow map: twice its size in memory traffic).
    if (ContinuesPass(new_state)) {
        render_state = new_state;
        if (tbr_stats) {
            ++tbr_stats->merged;
        }
        return;
    }
    // B4S (BB_TBR_CLEARATT): a clear of the open pass's attachments (same views, layouts and size)
    // goes inside the pass; render_state takes the clear state, as after a pass begun with it.
    if (is_rendering && Tbr::ClearAttachments() && HasClears(new_state) &&
        WithoutClears(render_state) == WithoutClears(new_state) && ClearInsidePass(new_state)) {
        render_state = new_state;
        cleared_inside = true;
        Tbr::Count(Tbr::clears_in_pass);
        return;
    }
    cleared_inside = false;
    // engine: a cut of the command stream (MaybeSplit) closed this render pass; it continues
    // in the next command buffer without clearing its attachments again.
    const bool resume = resume_rendering && !is_rendering && render_state == new_state;
    if (!is_rendering && render_state == new_state && pass_end_caller) {
        TracePassBreak(pass_end_caller);
    }
    // BB_TBR_STATS: a pass with the attachments of the last one is that one begun again; why the
    // last one ended says what split them.
    Tbr::PassEnd begun_after = Tbr::PassEnd::TargetChange;
    if (tbr_stats && WithoutClears(render_state) == WithoutClears(new_state)) {
        begun_after = is_rendering ? Tbr::PassEnd::ClearInPass : last_end_reason;
    }
    resume_rendering = false;
    EndRendering(Tbr::PassEnd::TargetChange);
    CarrySuspend(false);
    is_rendering = true;
    render_state = new_state;

    u32 clears = 0;
    std::array<vk::RenderingAttachmentInfo, 8> color_attachments;
    for (u32 i = 0; i < render_state.num_color_attachments; ++i) {
        const auto& cb = render_state.color_attachments[i];
        color_attachments[i] = vk::RenderingAttachmentInfo{
            .imageView = cb.image_view,
            .imageLayout = cb.image_layout,
            .loadOp = cb.is_clear && !resume ? vk::AttachmentLoadOp::eClear
                                             : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        };
        clears += cb.is_clear && !resume && cb.image_view ? 1 : 0;
    }

    const auto& db = render_state.depth_stencil_attachment;
    // B4S (BB_TBR_STORE): an aspect in a read-only layout is not written by the pass (a draw that
    // writes it needs a writable layout: another render state, another pass), so STORE_OP_NONE
    // keeps its contents without the store (Vulkan 1.3 core; a tiler skips writing GMEM back).
    // Not with a clear: that writes it.
    auto depth_store = vk::AttachmentStoreOp::eStore;
    auto stencil_store = vk::AttachmentStoreOp::eStore;
    if (Tbr::StoreNone()) {
        const auto layout = db.image_layout;
        const bool depth_read_only = layout == vk::ImageLayout::eDepthReadOnlyOptimal ||
                                     layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
                                     layout == vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal;
        const bool stencil_read_only =
            layout == vk::ImageLayout::eStencilReadOnlyOptimal ||
            layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
            layout == vk::ImageLayout::eDepthAttachmentStencilReadOnlyOptimal;
        if (depth_read_only && !db.depth_clear) {
            depth_store = vk::AttachmentStoreOp::eNone;
        }
        if (stencil_read_only && !db.stencil_clear) {
            stencil_store = vk::AttachmentStoreOp::eNone;
        }
    }
    // B4S (BB_TBR_DISCARD): an aspect whose stored contents this pass's key has seen cleared before
    // anything read them, 60 frames in a row, is not stored (vk_tbr_discard.h). The decision also
    // resolves what the image's last pass stored (cleared here: dead; loaded: read).
    if (tbr_discard && (db.has_depth || db.has_stencil) && db.image_view) {
        const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
        const auto discard =
            tbr_discard->OnBegin(db.image_view, db.has_depth, db.has_stencil,
                                 db.depth_clear && !resume, db.stencil_clear && !resume, frame);
        if (discard.depth) {
            depth_store = vk::AttachmentStoreOp::eDontCare;
        }
        if (discard.stencil) {
            stencil_store = vk::AttachmentStoreOp::eDontCare;
        }
        tbr_discard->Report(frame);
    }
    const vk::RenderingAttachmentInfo depth_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.depth_clear && !resume ? vk::AttachmentLoadOp::eClear
                                            : vk::AttachmentLoadOp::eLoad,
        .storeOp = depth_store,
        .clearValue =
            vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{.depth = std::bit_cast<float>(
                                                                          db.clear_value[0])}},
    };
    const vk::RenderingAttachmentInfo stencil_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.stencil_clear && !resume ? vk::AttachmentLoadOp::eClear
                                              : vk::AttachmentLoadOp::eLoad,
        .storeOp = stencil_store,
        .clearValue = vk::ClearValue{.depthStencil =
                                         vk::ClearDepthStencilValue{.stencil = db.clear_value[1]}},
    };
    if (tbr_stats) {
        clears += db.has_depth && db.depth_clear && !resume ? 1 : 0;
        clears += db.has_stencil && db.stencil_clear && !resume ? 1 : 0;
        const u32 skipped = (db.has_depth && depth_store == vk::AttachmentStoreOp::eNone ? 1 : 0) +
                            (db.has_stencil && stencil_store == vk::AttachmentStoreOp::eNone ? 1 : 0);
        TbrNoteBegin(begun_after, resume, clears, skipped);
    }

    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .offset = {0, 0},
                .extent = {render_state.width, render_state.height},
            },
        .layerCount = render_state.num_layers,
        .colorAttachmentCount = render_state.num_color_attachments,
        .pColorAttachments = color_attachments.data(),
        .pDepthAttachment = db.has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = db.has_stencil ? &stencil_attachment : nullptr,
    };

    // B4S, 2026-12-08 (BB_TBR_PREPASS): the pass's front, just before its begin. Only for a new pass
    // the rasterizer asked for (ArmPrePass) and while Record() defers to the recording thread (else it
    // would run now, before any copy could be added to it).
    if (armed && !resume && IsRecordingDeferred()) {
        pre_pass = std::make_shared<PrePass>();
        pre_pass_window = arm_window;
        pre_pass_epoch = arm_epoch;
        Record([front = pre_pass](vk::CommandBuffer cmdbuf) { front->Run(cmdbuf); });
    }

    if (workers.empty()) {
        current_cmdbuf.beginRendering(rendering_info);
        CarryResume(true);
        return;
    }
    // The attachment infos live on this stack frame: the recorded closure keeps copies.
    Record([info = rendering_info, color_attachments, depth_attachment,
            stencil_attachment](vk::CommandBuffer cmdbuf) mutable {
        info.pColorAttachments = color_attachments.data();
        if (info.pDepthAttachment) {
            info.pDepthAttachment = &depth_attachment;
        }
        if (info.pStencilAttachment) {
            info.pStencilAttachment = &stencil_attachment;
        }
        cmdbuf.beginRendering(info);
    });
    CarryResume(true);
}

void Scheduler::EndRendering() {
    if (!is_rendering) {
        return;
    }
    static const bool trace = [] {
        const char* env = std::getenv("BB_PASS_BREAK_TRACE");
        return env && env[0] == '1';
    }();
    if (trace) {
        pass_end_caller = __builtin_return_address(0);
    }
    if (tbr_stats) {
        TbrNoteEnd(pass_end_reason, __builtin_return_address(0));
    }
    pass_end_reason = Tbr::PassEnd::Other;
    cleared_inside = false;
    SealPrePass(); // B4S BB_TBR_PREPASS: a copy after the pass's end cannot go before its begin
    CarrySuspend(true);
    is_rendering = false;
    Record([](vk::CommandBuffer cmdbuf) { cmdbuf.endRendering(); });
    CarryResume(false);
}

bool Scheduler::BuildInPassClears(const RenderState& new_state, InPassClears& clears) {
    using L = vk::ImageLayout;
    const auto color_writable = [](L layout) {
        return layout == L::eColorAttachmentOptimal || layout == L::eGeneral ||
               layout == L::eAttachmentFeedbackLoopOptimalEXT;
    };
    const auto depth_writable = [](L layout) {
        return layout == L::eDepthStencilAttachmentOptimal || layout == L::eDepthAttachmentOptimal ||
               layout == L::eDepthAttachmentStencilReadOnlyOptimal || layout == L::eGeneral;
    };
    const auto stencil_writable = [](L layout) {
        return layout == L::eDepthStencilAttachmentOptimal ||
               layout == L::eDepthReadOnlyStencilAttachmentOptimal ||
               layout == L::eStencilAttachmentOptimal || layout == L::eGeneral;
    };
    clears.clear();
    for (u32 i = 0; i < new_state.num_color_attachments && i < new_state.color_attachments.size();
         ++i) {
        const auto& cb = new_state.color_attachments[i];
        if (!cb.is_clear || !cb.image_view) {
            continue;
        }
        if (!color_writable(cb.image_layout)) {
            return false;
        }
        clears.push_back({
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .colorAttachment = i,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        });
    }
    const auto& db = new_state.depth_stencil_attachment;
    vk::ImageAspectFlags depth_aspects{};
    if (db.has_depth && db.depth_clear) {
        if (!depth_writable(db.image_layout)) {
            return false;
        }
        depth_aspects |= vk::ImageAspectFlagBits::eDepth;
    }
    if (db.has_stencil && db.stencil_clear) {
        if (!stencil_writable(db.image_layout)) {
            return false;
        }
        depth_aspects |= vk::ImageAspectFlagBits::eStencil;
    }
    if (depth_aspects) {
        clears.push_back({
            .aspectMask = depth_aspects,
            .clearValue = vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{
                                             .depth = std::bit_cast<float>(db.clear_value[0]),
                                             .stencil = db.clear_value[1]}},
        });
    }
    return !clears.empty();
}

bool Scheduler::ClearInsidePass(const RenderState& new_state) {
    InPassClears clears;
    if (!BuildInPassClears(new_state, clears)) {
        return false;
    }
    // The whole render area and every layer, as the load op would clear it.
    const vk::ClearRect rect = {
        .rect = {.offset = {0, 0}, .extent = {new_state.width, new_state.height}},
        .baseArrayLayer = 0,
        .layerCount = new_state.num_layers,
    };
    Record([clears, rect](vk::CommandBuffer cmdbuf) {
        cmdbuf.clearAttachments(u32(clears.size()), clears.data(), 1, &rect);
    });
    return true;
}

void Scheduler::TbrNoteBegin(Tbr::PassEnd after, bool resume, u32 clears, u32 stores_skipped) {
    auto& s = *tbr_stats;
    ++s.begins;
    s.resumed += resume ? 1 : 0;
    s.clears += clears;
    s.stores_skipped += stores_skipped;
    ++s.begun_after[u32(after)];
    if (after != Tbr::PassEnd::TargetChange) {
        ++s.by_size[u32(render_state.width) << 16 | render_state.height][u32(after)];
        if (after == Tbr::PassEnd::Other && last_end_caller) {
            ++s.other_callers[last_end_caller];
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - s.since < std::chrono::seconds(5)) {
        return;
    }
    const u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    const double frames = std::max<u32>(frame - s.frame, 1);
    const std::array<u64, 6> outside = {
        Tbr::barriers.load(std::memory_order_relaxed),
        Tbr::image_barriers.load(std::memory_order_relaxed),
        Tbr::elided_barriers.load(std::memory_order_relaxed),
        Tbr::widened_barriers.load(std::memory_order_relaxed),
        Tbr::feedback_draws.load(std::memory_order_relaxed),
        Tbr::image_clears.load(std::memory_order_relaxed),
    };
    const auto per_frame = [&](u64 n) { return double(n) / frames; };
    const auto reasons = [&](const TbrStats::Reasons& counts) {
        std::string text;
        for (u32 i = 0; i < counts.size(); ++i) {
            if (counts[i] && i != u32(Tbr::PassEnd::TargetChange)) {
                char part[64];
                std::snprintf(part, sizeof(part), "%s%s %.1f", text.empty() ? "" : ", ",
                              Tbr::PassEndNames[i], per_frame(counts[i]));
                text += part;
            }
        }
        return text.empty() ? std::string{"none"} : text;
    };
    u64 again = 0;
    for (u32 i = 0; i < s.begun_after.size(); ++i) {
        again += i != u32(Tbr::PassEnd::TargetChange) ? s.begun_after[i] : 0;
    }
    std::printf("TBR: %.1f render passes/frame over %.0f frames: %.1f new attachments, %.1f begun "
                "again (%s); merged %.1f draws after a clear (BB_TBR_MERGE); load ops: %.1f clears, "
                "%.1f resumed; stores skipped %.1f (BB_TBR_STORE); barriers %.1f (image %.1f), "
                "elided %.1f, widened %.1f (BB_TBR_BARRIER); feedback draws %.1f; image clears "
                "%.1f\n",
                per_frame(s.begins), frames,
                per_frame(s.begun_after[u32(Tbr::PassEnd::TargetChange)]), per_frame(again),
                reasons(s.begun_after).c_str(), per_frame(s.merged), per_frame(s.clears),
                per_frame(s.resumed), per_frame(s.stores_skipped),
                per_frame(outside[0] - s.outside[0]), per_frame(outside[1] - s.outside[1]),
                per_frame(outside[2] - s.outside[2]), per_frame(outside[3] - s.outside[3]),
                per_frame(outside[4] - s.outside[4]), per_frame(outside[5] - s.outside[5]));
    // Which bindings' uploads ended passes, and BB_TBR_HOIST's vertex parts.
    {
        std::string uploads;
        for (u32 i = 0; i < Tbr::pass_uploads.size(); ++i) {
            char part[64];
            std::snprintf(part, sizeof(part), "%s%s %.1f", i ? ", " : "", Tbr::UploadNames[i],
                          per_frame(Tbr::pass_uploads[i].exchange(0, std::memory_order_relaxed)));
            uploads += part;
        }
        std::printf("TBR: buffer uploads inside a pass per frame: %s; vertex streams bound from "
                    "their part (BB_TBR_HOIST): %.1f copied into the ring, %.1f synced in the "
                    "arena, %.2f MB/frame left unsynced; new passes on the open pass's images "
                    "without a clear %.1f (BB_TBR_DEPTHRW); clears inside passes %.1f "
                    "(BB_TBR_CLEARATT)\n",
                    uploads.c_str(), per_frame(Tbr::streams_ring.exchange(0)),
                    per_frame(Tbr::streams_arena.exchange(0)),
                    per_frame(Tbr::streams_skipped_bytes.exchange(0)) / 1e6,
                    per_frame(Tbr::image_flips.exchange(0)),
                    per_frame(Tbr::clears_in_pass.exchange(0)));
    }
    // B4S, 2026-12-08: what BB_TBR_UPLOAD_ONCE left out and where BB_TBR_PREPASS put the uploads.
    if (Tbr::UploadOnce() || Tbr::PrePass()) {
        std::printf("TBR: uploads: %.1f bindings/frame found every page uploaded in the window, %.2f "
                    "MB/frame not uploaded again (BB_TBR_UPLOAD_ONCE); %.1f uploads/frame moved before "
                    "their pass (%.2f MB), %.1f not (front recorded, pass cut or another window), %.1f "
                    "left in place (an earlier access or GPU-written data) (BB_TBR_PREPASS)\n",
                    per_frame(Tbr::once_skipped.exchange(0)),
                    per_frame(Tbr::once_skipped_bytes.exchange(0)) / 1e6,
                    per_frame(Tbr::prepass_moved.exchange(0)),
                    per_frame(Tbr::prepass_moved_bytes.exchange(0)) / 1e6,
                    per_frame(Tbr::prepass_sealed.exchange(0)),
                    per_frame(Tbr::prepass_hazard.exchange(0)));
    }
    // The guest memory copies (the recording thread's host copies): where they go, and for which
    // binding. Their count and size set the recording thread's "ordered tasks" time.
    {
        double count = 0, bytes = 0;
        std::string by_binding;
        for (u32 i = 0; i < Tbr::guest_copies.size(); ++i) {
            const double n = per_frame(Tbr::guest_copies[i].exchange(0, std::memory_order_relaxed));
            const double b =
                per_frame(Tbr::guest_copy_bytes[i].exchange(0, std::memory_order_relaxed)) / 1e6;
            count += n;
            bytes += b;
            char part[96];
            std::snprintf(part, sizeof(part), "%s%s %.0f (%.2f MB)", i ? ", " : "",
                          Tbr::UploadNames[i], n, b);
            by_binding += part;
        }
        const double ring = per_frame(Tbr::ring_copies.exchange(0));
        const double ring_mb = per_frame(Tbr::ring_copy_bytes.exchange(0)) / 1e6;
        const double parts = per_frame(Tbr::part_copies.exchange(0));
        const double parts_mb = per_frame(Tbr::part_copy_bytes.exchange(0)) / 1e6;
        const double inlined = per_frame(Tbr::inline_copies.exchange(0));
        const double inlined_mb = per_frame(Tbr::inline_copy_bytes.exchange(0)) / 1e6;
        std::printf("TBR: guest copies per frame: %.0f (%.2f MB); into the stream ring %.0f "
                    "(%.2f MB; BB_TBR_HOIST vertex parts %.0f, %.2f MB), into staging %.0f "
                    "(%.2f MB); taken when decoded (BB_COPY_INLINE) %.0f (%.2f MB); by binding: %s\n",
                    count, bytes, ring, ring_mb, parts, parts_mb, count - ring, bytes - ring_mb,
                    inlined, inlined_mb, by_binding.c_str());
    }
    // The image barriers that ended a pass (Runtime::FlushBarriers), by kind, and the most frequent
    // kinds with their layouts: what BB_TBR_BARRIER could leave out, what needs moving before a pass.
    {
        std::string kinds;
        for (u32 i = 0; i < Tbr::pass_barriers.size(); ++i) {
            char part[64];
            std::snprintf(part, sizeof(part), "%s%s %.1f", i ? ", " : "", Tbr::BarrierKindNames[i],
                          per_frame(Tbr::pass_barriers[i].exchange(0, std::memory_order_relaxed)));
            kinds += part;
        }
        std::vector<std::pair<u64, u64>> pairs;
        for (u32 i = 0; i < Tbr::barrier_pair_keys.size(); ++i) {
            const u64 n = Tbr::barrier_pair_counts[i].exchange(0, std::memory_order_relaxed);
            const u64 key = Tbr::barrier_pair_keys[i].exchange(0, std::memory_order_relaxed);
            if (n && key) {
                pairs.emplace_back(n, key);
            }
        }
        std::ranges::sort(pairs, std::greater{});
        std::string top;
        for (size_t i = 0; i < std::min<size_t>(pairs.size(), 3); ++i) {
            const u64 key = pairs[i].second;
            const u32 kind = u32(key >> 60) - 1;
            const auto from = static_cast<vk::ImageLayout>(u32((key >> 30) & 0x3fffffff));
            const auto to = static_cast<vk::ImageLayout>(u32(key & 0x3fffffff));
            char part[192];
            std::snprintf(part, sizeof(part), "%s%s %s -> %s %.1f", top.empty() ? "" : "; ",
                          kind < u32(Tbr::BarrierKind::Count) ? Tbr::BarrierKindNames[kind] : "?",
                          vk::to_string(from).c_str(), vk::to_string(to).c_str(),
                          per_frame(pairs[i].first));
            top += part;
        }
        std::printf("TBR: image barriers ending a pass per frame: %s; most: %s\n", kinds.c_str(),
                    top.empty() ? "none" : top.c_str());
    }
    // The sizes with the most passes begun again (the shadow maps, the 960x540 passes).
    std::vector<std::pair<u64, u32>> sizes;
    for (const auto& [size, counts] : s.by_size) {
        u64 total = 0;
        for (const u64 n : counts) {
            total += n;
        }
        sizes.emplace_back(total, size);
    }
    std::ranges::sort(sizes, std::greater{});
    for (size_t i = 0; i < std::min<size_t>(sizes.size(), 4); ++i) {
        const u32 size = sizes[i].second;
        std::printf("TBR: begun again at %ux%u: %.1f/frame (%s)\n", size >> 16, size & 0xffff,
                    per_frame(sizes[i].first), reasons(s.by_size[size]).c_str());
    }
    if (!s.other_callers.empty()) {
        std::vector<std::pair<u64, void*>> top;
        for (const auto& [address, count] : s.other_callers) {
            top.emplace_back(count, address);
        }
        std::ranges::sort(top, std::greater{});
        std::string text;
        for (size_t i = 0; i < std::min<size_t>(top.size(), 6); ++i) {
#ifdef _WIN32
            struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
            Dl_info info{};
            dladdr(top[i].second, &info);
#endif
            char part[160];
            std::snprintf(part, sizeof(part), "%s%s+0x%lx %.1f", text.empty() ? "" : ", ",
                          info.dli_fname ? info.dli_fname : "?",
                          static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                                     reinterpret_cast<uintptr_t>(info.dli_fbase)),
                          per_frame(top[i].first));
            text += part;
        }
        std::printf("TBR: begun again after an EndRendering() without a reason, from: %s\n",
                    text.c_str());
    }
    std::fflush(stdout);
    s = TbrStats{};
    s.frame = frame;
    s.since = now;
    s.outside = outside;
}

void Scheduler::TracePassBreak(void* caller) {
    static std::mutex mutex;
    static std::unordered_map<void*, u64> callers;
    static u64 breaks = 0;
    static auto last = std::chrono::steady_clock::now();
    std::scoped_lock lk{mutex};
    ++callers[caller];
    ++breaks;
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5)) {
        return;
    }
    std::vector<std::pair<u64, void*>> top;
    for (const auto& [address, count] : callers) {
        top.emplace_back(count, address);
    }
    std::ranges::sort(top, std::greater{});
    std::printf("Render pass breaks (the same pass begun again): %llu in %.0f s\n",
                static_cast<unsigned long long>(breaks),
                std::chrono::duration<double>(now - last).count());
    for (size_t i = 0; i < std::min<size_t>(top.size(), 10); ++i) {
#ifdef _WIN32
        struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
        Dl_info info{};
        dladdr(top[i].second, &info);
#endif
        std::printf("Render pass break caller: %llu x %s+0x%lx\n",
                    static_cast<unsigned long long>(top[i].first),
                    info.dli_fname ? info.dli_fname : "?",
                    static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                               reinterpret_cast<uintptr_t>(info.dli_fbase)));
    }
    callers.clear();
    breaks = 0;
    last = now;
}

void Scheduler::TraceDirectRecording(void* caller) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_RECORDER_TRACE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::unordered_map<void*, u64> callers;
    static u64 calls;
    std::scoped_lock lk{mutex};
    ++callers[caller];
    if (++calls % 2000) {
        return;
    }
    std::vector<std::pair<u64, void*>> top;
    for (const auto& [address, count] : callers) {
        top.emplace_back(count, address);
    }
    std::ranges::sort(top, std::greater{});
    for (size_t i = 0; i < std::min<size_t>(top.size(), 8); ++i) {
#ifdef _WIN32
        struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
        Dl_info info{};
        dladdr(top[i].second, &info);
#endif
        std::printf("Recorder sync caller: %llu x %s+0x%lx\n",
                    static_cast<unsigned long long>(top[i].first),
                    info.dli_fname ? info.dli_fname : "?",
                    static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                               reinterpret_cast<uintptr_t>(info.dli_fbase)));
    }
    callers.clear();
}

std::unique_ptr<RecordChunk> Scheduler::AcquireChunk() {
    std::scoped_lock lk{recorder_mutex};
    if (free_chunks.empty()) {
        return std::make_unique<RecordChunk>();
    }
    auto chunk = std::move(free_chunks.back());
    free_chunks.pop_back();
    return chunk;
}

void Scheduler::SignalAfterHostCopies(std::function<void()> signal) {
    // A direct segment queues it too: signals queued before it must not be overtaken.
    if (!IsRecordingDeferred() && !direct_segment) {
        WaitHostCopies();
        signal();
        return;
    }
    BbCopy::FlushBatch();
    deferred_signals_issued.fetch_add(1, std::memory_order_relaxed);
    RecordOrdered([signal = std::move(signal), done = deferred_signals_done]() mutable {
        BbCopy::AfterCopies([signal = std::move(signal), done = std::move(done)] {
            signal();
            done->fetch_add(1, std::memory_order_release);
            done->notify_all();
        });
    });
    KickRecording(true);
}

void Scheduler::WaitDeferredSignals() {
    const u64 issued = deferred_signals_issued.load(std::memory_order_relaxed);
    if (deferred_signals_done->load(std::memory_order_acquire) >= issued ||
        BbToggle::Disabled(BbToggle::OrderedGuestWrites)) {
        return;
    }
    BbStats::WaitTimer timer{BbStats::host_copies_wait_ns};
    KickRecording(true);
    // B4S: waits on the counter instead of a yield loop (a big core's worth of sched_yield calls on
    // the X6, 2026-12-02 profile; libc++ spins a few us, yields up to 64 us, then sleeps on a futex).
    for (u64 done; (done = deferred_signals_done->load(std::memory_order_acquire)) < issued;) {
        // Helps the copy threads the signals wait for.
        BbCopy::WaitAsync();
        deferred_signals_done->wait(done, std::memory_order_acquire);
    }
}

namespace {
constexpr u32 HostCopyGranuleShift = 16;
constexpr u64 HostCopyMaxGranules = 64; // larger notes and checks are treated as everywhere
u32 HostCopySlotOf(u64 granule, u32 slots) {
    return u32((granule * 0x9e3779b97f4a7c15ull) >> 40) % slots;
}
} // namespace

void Scheduler::NoteHostCopySource(u64 address, u64 size, bool copy_threads) {
    if (size == 0) {
        return;
    }
    // B4S BB_EARLY_LABEL: whether the game may rewrite the source right after the frame's label.
    const bool fixed = BbFrameMemory::Classifying() && [&] {
        const auto cls = BbFrameMemory::Classify(address, size);
        BbFrameMemory::NoteSource(cls, address, size);
        return cls == BbFrameMemory::Fixed;
    }();
    const u64 first = address >> HostCopyGranuleShift;
    const u64 last = (address + size - 1) >> HostCopyGranuleShift;
    std::scoped_lock lk{host_copy_sources_mutex};
    const u64 seq = ++host_copy_source_seq;
    if (fixed && !copy_threads) { // the copy threads' copies: a label always waits for them (WaitAsync)
        label_fixed_copy = host_copies_issued;
    }
    if (last - first >= HostCopyMaxGranules) {
        host_copy_big_seq = seq;
        return;
    }
    for (u64 g = first; g <= last; ++g) {
        auto& slot = host_copy_slots[HostCopySlotOf(g, HostCopySlots)];
        if (slot.seq > host_copy_sources_done && slot.granule != g) {
            slot.granule = HostCopyWildcard; // two pending granules share it
        } else if (slot.granule != HostCopyWildcard || slot.seq <= host_copy_sources_done) {
            slot.granule = g;
        }
        slot.seq = seq;
    }
}

void Scheduler::WaitHostCopiesFor(u64 address, u64 size) {
    {
        std::scoped_lock lk{host_copy_sources_mutex};
        bool overlap = host_copy_big_seq > host_copy_sources_done;
        const u64 first = address >> HostCopyGranuleShift;
        const u64 last = (address + std::max<u64>(size, 1) - 1) >> HostCopyGranuleShift;
        if (last - first >= HostCopyMaxGranules) {
            overlap = true;
        }
        for (u64 g = first; !overlap && g <= last; ++g) {
            const auto& slot = host_copy_slots[HostCopySlotOf(g, HostCopySlots)];
            overlap = slot.seq > host_copy_sources_done &&
                      (slot.granule == g || slot.granule == HostCopyWildcard);
        }
        if (!overlap) {
            BbStats::host_copy_waits_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    WaitHostCopies();
}

void Scheduler::WaitHostCopies() {
    BB_SECTION(CopyWait);
    u64 sources_seen;
    {
        std::scoped_lock lk{host_copy_sources_mutex};
        sources_seen = host_copy_source_seq;
    }
    // Copies noted after this point may still run when the waits below return.
    struct Forget {
        Scheduler& s;
        u64 seen;
        ~Forget() {
            std::scoped_lock lk{s.host_copy_sources_mutex};
            s.host_copy_sources_done = std::max(s.host_copy_sources_done, seen);
        }
    } forget{*this, sources_seen};
    WaitRecorderCopies(host_copies_issued);
    BbStats::WaitTimer timer{BbStats::copy_threads_wait_ns};
    BbCopy::WaitAsync();
}

void Scheduler::NoteFrameBoundary() {
    std::scoped_lock lk{host_copy_sources_mutex};
    label_boundary_prev_copy = std::exchange(label_boundary_copy, host_copies_issued);
    label_boundary_prev_source = std::exchange(label_boundary_source, host_copy_source_seq);
}

int Scheduler::WaitHostCopiesForLabel(bool frame_label, u64& skipped) {
    using BbFrameMemory::Label;
    skipped = 0;
    const u64 issued = host_copies_issued;
    if (host_copies_done.load(std::memory_order_acquire) >= issued) {
        WaitHostCopies(); // the copy threads only
        return static_cast<int>(Label::Clean);
    }
    u64 target, boundary_source;
    {
        std::scoped_lock lk{host_copy_sources_mutex};
        target = std::max(label_fixed_copy, frame_label ? label_boundary_copy : label_boundary_prev_copy);
        boundary_source = frame_label ? label_boundary_source : label_boundary_prev_source;
    }
    if (target >= issued) {
        WaitHostCopies(); // a copy from fixed memory is among the last ones
        return static_cast<int>(Label::Waited);
    }
    skipped = issued - target;
    if (BbFrameMemory::GetMode() == BbFrameMemory::Mode::Stats) {
        WaitHostCopies(); // BB_EARLY_LABEL=stats: would have been early
        return static_cast<int>(Label::Early);
    }
    // The copies of earlier frames, and of this frame up to its last one from fixed memory.
    WaitRecorderCopies(target);
    {
        BbStats::WaitTimer timer{BbStats::copy_threads_wait_ns};
        BbCopy::WaitAsync();
    }
    // Sources noted before the boundary are copied now (WaitHostCopiesFor need not wait for them).
    std::scoped_lock lk{host_copy_sources_mutex};
    host_copy_sources_done = std::max(host_copy_sources_done, boundary_source);
    return static_cast<int>(Label::Early);
}

void Scheduler::WaitRecorderCopies(u64 target) {
    if (host_copies_done.load(std::memory_order_acquire) < target) {
        BbStats::WaitTimer timer{BbStats::host_copies_wait_ns};
        BbStats::host_copy_waits.fetch_add(1, std::memory_order_relaxed);
        KickRecording(true);
        // B4S: sleeps on the counter (RecordHostCopy notifies) instead of a sched_yield loop: on the
        // X6 this thread spent ~60 % of a big core in the kernel here (2026-12-02 battle profile).
        {
            std::scoped_lock lk{host_copy_wait_mutex};
            ++host_copy_waiters;
            if (target < host_copies_wake_at.load(std::memory_order_relaxed)) {
                host_copies_wake_at.store(target, std::memory_order_seq_cst);
            }
        }
        for (u64 done; (done = host_copies_done.load(std::memory_order_seq_cst)) < target;) {
            host_copies_done.wait(done, std::memory_order_acquire);
        }
        {
            std::scoped_lock lk{host_copy_wait_mutex};
            if (--host_copy_waiters == 0) {
                host_copies_wake_at.store(~0ull, std::memory_order_seq_cst);
            }
        }
    }
}

void Scheduler::KickRecording(bool force) {
    ProducerScope producer{*this, "KickRecording"};
    if (workers.empty()) {
        return;
    }
    // Callers kick where nobody holds the raw command buffer: deferral resumes.
    if (direct_segment) {
        LeaveDirectSegment();
    }
    direct_mode = false;
    if (!force) {
        MaybeSplit();
    }
    // Batches of tens of KiB keep the queue handoff cheap relative to the work it carries.
    if (!force && full_chunks.empty() && CurrentChunk().Size() < 32 * 1024) {
        return;
    }
    HandOver();
}

void Scheduler::MaybeSplit() {
    if (workers.size() < 2 || current_segment + 1 >= MaxSegments || !IsRecordingDeferred() ||
        BbToggle::Disabled(BbToggle::ParallelRecording)) {
        return;
    }
    // Cutting inside a render pass closes and reopens it: only after a longer stretch
    // Keep 2-player co-op splitscreen viewports batched in the same render pass segment
    const size_t bytes = segment_bytes + CurrentChunk().Size();
    // B4S (BB_TBR_MERGE): on a tiler a cut stores and loads every attachment (37.7 MB for a
    // 2048x2048 R32F + D32S8 shadow map): passes of 1 Mpx or more are cut after 8x the length.
    const bool big_pass = is_rendering && Tbr::MergeClears() &&
                          u32(render_state.width) * render_state.height >= (1u << 20);
    if (bytes < (is_rendering ? (big_pass ? 32 : 4) * split_bytes : split_bytes)) {
        return;
    }
    if (is_rendering) {
        if (tbr_stats) {
            TbrNoteEnd(Tbr::PassEnd::Cut, nullptr);
        }
        SealPrePass(); // B4S BB_TBR_PREPASS: the pass is cut (resumed later without a front)
        CarrySuspend(true);
        Record([](vk::CommandBuffer cmdbuf) { cmdbuf.endRendering(); });
        is_rendering = false;
        resume_rendering = true;
    } else {
        CarrySuspend(false);
    }
    if (async_submit) {
        // Its recording thread ends the segment's command buffer (the pool is that thread's).
        Record([](vk::CommandBuffer cmdbuf) { Check(cmdbuf.end()); });
    }
    HandOver();
    ++current_segment;
    batch->segments[current_segment] = vk::CommandBuffer{};
    segment_bytes = 0;
    active_worker.store(current_segment % workers.size(), std::memory_order_relaxed);
    // The next command buffer starts without dynamic state: the next draw sets all of it.
    // Everything else (pipeline, vertex and index buffers, descriptors, push constants) every
    // draw and dispatch records itself.
    dynamic_state.Invalidate();
    CarryResume(false);
}

void Scheduler::HandOver() {
    // Entered from inside Record*() on this thread: a fault handler recording mid-command.
    if (const char* inside = producer_scope_where;
        inside && (std::strcmp(inside, "Record") == 0 || std::strcmp(inside, "RecordData") == 0 ||
                   std::strcmp(inside, "RecordOrdered") == 0 ||
                   std::strcmp(inside, "RetireChunk") == 0)) {
        ReportProducer("REENTERED recording", u32(gettid()), inside, "HandOver");
    }
    ProducerScope producer{*this, "HandOver"};
    if (!record_chunk || !ordered_chunk) {
        // Left behind by another HandOver interrupted between handing a chunk over and
        // taking a new one (see ProducerScope). Recover instead of dereferencing null.
        ReportProducer("HandOver without a current chunk", producer_tid.load(), "?", "HandOver");
        if (!record_chunk) {
            record_chunk = AcquireChunk();
        }
        if (!ordered_chunk) {
            ordered_chunk = AcquireChunk();
        }
    }
    const bool commands = !full_chunks.empty() || !record_chunk->Empty();
    const bool ordered = !ordered_full.empty() || !ordered_chunk->Empty();
    if (!commands && !ordered) {
        return;
    }
    // The chunks that take the current ones' places, taken first (AcquireChunk locks
    // recorder_mutex) and swapped in below: record_chunk and ordered_chunk are never null, not
    // even for a fault handler recording on this thread meanwhile (issue #100).
    std::unique_ptr<RecordChunk> next_record = record_chunk->Empty() ? nullptr : AcquireChunk();
    std::unique_ptr<RecordChunk> next_ordered = ordered_chunk->Empty() ? nullptr : AcquireChunk();
    Worker& worker = *workers[current_segment % workers.size()];
    bool wake = false;
    {
        std::scoped_lock lk{recorder_mutex};
        if (commands) {
            for (auto& chunk : full_chunks) {
                chunk->segment = current_segment;
                chunk->batch = batch;
                worker.queue.push_back(std::move(chunk));
                ++batch->handed[current_segment];
            }
            if (next_record) {
                record_chunk.swap(next_record); // next_record: the chunk handed over
                segment_bytes += next_record->Size();
                next_record->segment = current_segment;
                next_record->batch = batch;
                worker.queue.push_back(std::move(next_record));
                ++batch->handed[current_segment];
            }
            worker.queued.store(worker.queue.size(), std::memory_order_release);
            wake = worker.sleeping;
        }
        if (ordered) {
            // They run after the commands handed over with them (recorded before or among them).
            const auto queue = [&](std::unique_ptr<RecordChunk> chunk) {
                chunk->segment = current_segment;
                chunk->batch = batch;
                chunk->after = batch->handed[current_segment];
                ordered_queue.push_back(std::move(chunk));
            };
            for (auto& chunk : ordered_full) {
                queue(std::move(chunk));
            }
            if (next_ordered) {
                ordered_chunk.swap(next_ordered); // next_ordered: the chunk handed over
                queue(std::move(next_ordered));
            }
            ordered_queued.store(ordered_queue.size(), std::memory_order_release);
            // Any thread may run them; the current segment's thread is woken for them (when it
            // sleeps): it spins for work anyway, and waking another thread per small copy cost
            // a few percent of the frame rate on 4 cores / 8 threads. A thread that is awake
            // picks them up by itself.
            if (!ordered_running) {
                wake |= worker.sleeping;
            }
        }
    }
    full_chunks.clear();
    ordered_full.clear();
    // A busy thread picks the new chunks up by itself: waking it is a syscall per draw.
    if (wake) {
        worker.cv.notify_one();
    }
}

bool Scheduler::RecordingIdle() const {
    if (!ordered_queue.empty() || ordered_running) {
        return false;
    }
    for (const auto& worker : workers) {
        if (!worker->queue.empty() || worker->busy) {
            return false;
        }
    }
    return true;
}

bool Scheduler::OrderedReady() const {
    if (ordered_queue.empty() || ordered_running) {
        return false;
    }
    const RecordChunk& next = *ordered_queue.front();
    for (u32 i = 0; i < next.segment; ++i) {
        if (next.batch->recorded[i] != next.batch->handed[i]) {
            return false;
        }
    }
    return next.batch->recorded[next.segment] >= next.after;
}

void Scheduler::SyncRecording() {
    if (workers.empty()) {
        return;
    }
    KickRecording(true);
    BbStats::WaitTimer timer{BbStats::sync_recording_ns};
    std::unique_lock lk{recorder_mutex};
    recorder_idle_cv.wait(lk, [this] { return RecordingIdle(); });
}

void Scheduler::EnterDirectMode() {
    // engine: with submissions going out from the recording threads, the commands recorded
    // here get a segment of their own, from this thread's pool, after the segments handed over:
    // the recording threads go on with those instead of this thread waiting for them (~90 us,
    // the upscaler's passes every frame). BB_DIRECT_SEGMENT=0: the wait.
    static const bool own_segment = [] {
        const char* env = std::getenv("BB_DIRECT_SEGMENT");
        return !(env && env[0] == '0');
    }();
    if (own_segment && async_submit && current_segment + 2 < MaxSegments &&
        !BbToggle::Disabled(BbToggle::ThreadedRecording)) {
        if (is_rendering) {
            if (tbr_stats) {
                TbrNoteEnd(Tbr::PassEnd::Cut, __builtin_return_address(0));
            }
            SealPrePass(); // B4S BB_TBR_PREPASS: as in MaybeSplit
            CarrySuspend(true);
            Record([](vk::CommandBuffer cmdbuf) { cmdbuf.endRendering(); });
            is_rendering = false;
            resume_rendering = true;
        } else {
            CarrySuspend(false);
        }
        // A segment nothing was handed to yet is not begun: it becomes the direct one.
        const bool untouched =
            batch->handed[current_segment] == 0 && full_chunks.empty() && CurrentChunk().Empty();
        if (!untouched) {
            // Its recording thread ends the segment's command buffer (the pool is that thread's).
            Record([](vk::CommandBuffer cmdbuf) { Check(cmdbuf.end()); });
            HandOver();
            ++current_segment;
        }
        if (!direct_pool) {
            direct_pool = std::make_unique<CommandPool>(instance, &work_semaphore);
        }
        current_cmdbuf = BeginCommandBuffer(*direct_pool);
        batch->segments[current_segment] = current_cmdbuf;
        segment_bytes = 0;
        direct_mode = true;
        direct_segment = true;
        dynamic_state.Invalidate();
        CarryResume(false);
        return;
    }
    SyncRecording();
    direct_mode = true;
    // The recording threads are idle: this thread may use the segment's command pool.
    auto& cmdbuf = batch->segments[current_segment];
    if (!cmdbuf) {
        cmdbuf = BeginCommandBuffer(*workers[current_segment % workers.size()]->pool);
    }
    current_cmdbuf = cmdbuf;
}

void Scheduler::LeaveDirectSegment() {
    if (is_rendering) {
        if (tbr_stats) {
            TbrNoteEnd(Tbr::PassEnd::Cut, nullptr);
        }
        SealPrePass(); // B4S BB_TBR_PREPASS: as in MaybeSplit
        CarrySuspend(true);
        current_cmdbuf.endRendering();
        is_rendering = false;
        resume_rendering = true;
    } else {
        CarrySuspend(false);
    }
    Check(current_cmdbuf.end());
    current_cmdbuf = vk::CommandBuffer{};
    direct_mode = false;
    direct_segment = false;
    ++current_segment;
    batch->segments[current_segment] = vk::CommandBuffer{};
    segment_bytes = 0;
    active_worker.store(current_segment % workers.size(), std::memory_order_relaxed);
    dynamic_state.Invalidate();
    CarryResume(false);
}

void Scheduler::RecorderThread(std::stop_token stoken, u32 index) {
    if (index == 0) {
        Common::SetCurrentThreadName("bb:VkRecorder");
    } else {
        char name[16];
        std::snprintf(name, sizeof(name), "bb:VkRecorder%u", index);
        Common::SetCurrentThreadName(name);
    }
    Common::SetCurrentThreadPriority(Common::ThreadPriority::High);
    Worker& worker = *workers[index];
    std::vector<std::unique_ptr<RecordChunk>> ordered;
    const auto has_work = [&] {
        return !worker.queue.empty() || OrderedReady();
    };
    // B4S (BB_FRAME_STATS): this thread's time recording commands, running ordered tasks (host
    // copies, signals, submissions) and waiting for work (the "Submit:" line).
    const bool stats = BbStats::enabled;
    using Clock = std::chrono::steady_clock;
    const auto ns_since = [](Clock::time_point since) {
        return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - since).count());
    };
    while (true) {
        const auto idle_since = stats ? Clock::now() : Clock::time_point{};
        // The thread of the segment being recorded spins briefly before sleeping: its next
        // chunk usually follows within microseconds, and a sleeping thread costs the producer
        // a wake-up syscall per kick. With few hardware threads (Steam Deck: 8) the spin would
        // take time from guest threads. The others sleep until a new segment reaches them.
        if (active_worker.load(std::memory_order_relaxed) == index) {
            // B4S_RECORDER_SPIN_US (A/B): the 2026-11-25 battle profile had ~20 % of this
            // thread's samples in the spin; 0 sleeps at once (less heat, one wake-up a kick).
            // B4S, 2026-12-08: 0 by default below 12 hardware threads (phones). Poco X6, Super Ringan at a
            // 60 cap: recorder 10.2 -> 9.2 us/draw, about 1 ms of CPU a frame (20261208-cpu-*).
            static const auto spin_time = [] {
                const char* env = std::getenv("B4S_RECORDER_SPIN_US");
                return std::chrono::microseconds(env ? std::max(0, std::atoi(env))
                                                     : BbThreads::Available() >= 12 ? 200 : 0);
            }();
            const auto spin_until = std::chrono::steady_clock::now() + spin_time;
            for (u32 spins = 1; worker.queued.load(std::memory_order_acquire) == 0 &&
                                ordered_queued.load(std::memory_order_acquire) == 0;
                 ++spins) {
                __builtin_ia32_pause();
                // The clock is read every 256 pauses, not per iteration.
                if (!(spins & 255) &&
                    (stoken.stop_requested() || std::chrono::steady_clock::now() >= spin_until)) {
                    break;
                }
            }
        }
        std::unique_ptr<RecordChunk> chunk;
        {
            std::unique_lock lk{recorder_mutex};
            if (!has_work()) {
                worker.sleeping = true;
                BbTimeline::Note(BbTimeline::RecorderIdleBegin, index);
                worker.cv.wait(lk, stoken, has_work);
                BbTimeline::Note(BbTimeline::RecorderIdleEnd, index);
                worker.sleeping = false;
                if (!has_work()) {
                    return; // stop requested
                }
            }
            if (OrderedReady()) {
                // Every chunk whose commands are recorded, in order.
                do {
                    ordered.push_back(std::move(ordered_queue.front()));
                    ordered_queue.pop_front();
                } while (OrderedReady());
                ordered_running = true;
                ordered_queued.store(ordered_queue.size(), std::memory_order_release);
            } else {
                chunk = std::move(worker.queue.front());
                worker.queue.pop_front();
                worker.queued.store(worker.queue.size(), std::memory_order_release);
                worker.busy = true;
            }
        }
        const auto busy_since = stats ? Clock::now() : Clock::time_point{};
        if (stats) {
            submit_stats.recorder_idle_ns.fetch_add(u64((busy_since - idle_since).count()),
                                                    std::memory_order_relaxed);
        }
        if (!ordered.empty()) {
            // B4S BB_REC_NOTIFY: copies in these chunks publish with a release store; the wake
            // check runs after each chunk (and before any other ordered task: RecordOrdered).
            const bool batch_notify = Rec::BatchNotify();
            if (batch_notify) {
                copies_in_batch.store(true, std::memory_order_relaxed);
            }
            for (auto& task : ordered) {
                task->Execute({});
                if (batch_notify) {
                    AnnounceCopies();
                }
            }
            if (batch_notify) {
                copies_in_batch.store(false, std::memory_order_relaxed);
            }
            if (stats) {
                submit_stats.recorder_ordered_ns.fetch_add(ns_since(busy_since),
                                                           std::memory_order_relaxed);
            }
            std::scoped_lock lk{recorder_mutex};
            for (auto& task : ordered) {
                free_chunks.push_back(std::move(task));
            }
            ordered.clear();
            ordered_running = false;
            recorder_idle_cv.notify_all();
            continue;
        }
        // The segment's command buffer is begun by the first chunk; it is ended at the
        // submission, after SyncRecording(). Only this thread uses the pool meanwhile.
        auto& cmdbuf = chunk->batch->segments[chunk->segment];
        if (!cmdbuf) {
            cmdbuf = BeginCommandBuffer(*worker.pool);
        }
        chunk->Execute(cmdbuf);
        if (stats) {
            submit_stats.recorder_commands_ns.fetch_add(ns_since(busy_since),
                                                        std::memory_order_relaxed);
        }
        {
            std::scoped_lock lk{recorder_mutex};
            ++chunk->batch->recorded[chunk->segment];
            free_chunks.push_back(std::move(chunk));
            worker.busy = false;
            if (worker.queue.empty()) {
                recorder_idle_cv.notify_all();
            }
        }
    }
}

void Scheduler::Flush(SubmitInfo& info) {
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish() {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    SubmitInfo info{};
    SubmitExecution(info);
    Wait(presubmit_tick);
}

void Scheduler::Wait(u64 tick) {
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    BbWaitTrace::Scope trace;
    BbStats::WaitTimer timer{BbStats::tick_wait_ns};
    work_semaphore.Wait(tick);
}

void Scheduler::PopPendingOperations() {
    if (num_pending_ops.load(std::memory_order_acquire) == 0) {
        return; // every draw comes here
    }
    std::unique_lock lk(pending_ops_mutex);
    // engine: this runs on every draw and dispatch. Querying the timeline semaphore is an
    // ioctl, so it is skipped when nothing waits and done once per 32 calls (~0.3 ms; reading
    // the clock per draw instead was itself a hot spot).
    if (pending_ops.empty()) {
        return;
    }
    if (!work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        if ((++pending_polls & 31) != 0 && !BbToggle::Disabled(BbToggle::PendingPollLimit)) {
            return;
        }
        work_semaphore.Refresh();
    }
    while (!pending_ops.empty() && work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        pending_ops.front().callback();
        pending_ops.pop();
        num_pending_ops.fetch_sub(1, std::memory_order_release);
    }
}

SubmissionBatch* Scheduler::AcquireBatch() {
    std::scoped_lock lk{recorder_mutex};
    SubmissionBatch* next;
    if (free_batches.empty()) {
        next = all_batches.emplace_back(std::make_unique<SubmissionBatch>()).get();
    } else {
        next = free_batches.back();
        free_batches.pop_back();
    }
    next->Reset();
    return next;
}

void Scheduler::AllocateWorkerCommandBuffers() {
    if (async_submit) {
        // BB_ASYNC_SUBMIT: the earlier submissions may still be recorded (and their pools
        // used) on the recording threads: segment 0 is begun there too, on its first chunk,
        // or by EnterDirectMode once they are idle.
        batch = AcquireBatch();
        current_cmdbuf = vk::CommandBuffer{};
        direct_mode = false;
    } else {
        const vk::CommandBufferBeginInfo begin_info = {
            .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
        };
        current_cmdbuf = command_pool.Commit();
        Check(current_cmdbuf.begin(begin_info));
        // engine: the first segment (worker 0, whose pool this is) of the next submission.
        if (!batch) {
            batch = AcquireBatch();
        }
        batch->Reset();
        batch->segments[0] = current_cmdbuf;
    }
    current_segment = 0;
    segment_bytes = 0;
    active_worker.store(0, std::memory_order_relaxed);

    // Invalidate dynamic state so it gets applied to the new command buffer.
    dynamic_state.Invalidate();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        static const auto scope_loc =
            GPU_SCOPE_LOCATION("Guest Frame", MarkersPalette::GpuMarkerColor);
        new (profiler_scope) tracy::VkCtxScope{profiler_ctx, &scope_loc, current_cmdbuf, true};
    }
#endif
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
    ProducerScope producer{*this, "SubmitExecution"};
    if (async_submit) {
        SubmitAsync(info);
        return;
    }
    const auto lock_start = std::chrono::steady_clock::now();
    std::scoped_lock lk{submit_mutex};
    const auto lock_end = std::chrono::steady_clock::now();
    const u64 signal_value = work_semaphore.NextTick();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        profiler_scope->~VkCtxScope();
        TracyVkCollect(profiler_ctx, batch->segments[0]);
    }
#endif

    if (on_submit) {
        on_submit(info);
    }

    EndRendering(Tbr::PassEnd::Submit);
    CarrySuspend(false);
    if (auto* profiler = GpuProfiler::Get(); profiler && profiler->Records(this)) {
        // Until the next submission's first timestamp: mostly the GPU waiting for it.
        profiler->Mark(0x5B317ull, [] { return std::string{"(between submissions: GPU idle)"}; });
    }
    SyncRecording();
    // Guest memory copies into staging read by this submission (copy threads).
    WaitHostCopies();
    resume_rendering = false;
    // engine: the segments' command buffers in stream order (the recording threads are idle).
    std::array<vk::CommandBuffer, MaxSegments> cmdbufs;
    u32 num_cmdbufs = 0;
    if (workers.empty()) {
        cmdbufs[num_cmdbufs++] = current_cmdbuf;
    } else {
        for (u32 i = 0; i <= current_segment; ++i) {
            if (batch->segments[i]) {
                cmdbufs[num_cmdbufs++] = batch->segments[i];
            }
        }
        recorded_segments.fetch_add(num_cmdbufs, std::memory_order_relaxed);
        recorded_submissions.fetch_add(1, std::memory_order_relaxed);
    }
    for (u32 i = 0; i < num_cmdbufs; ++i) {
        Check(cmdbufs[i].end());
    }

    const vk::Semaphore timeline = work_semaphore.Handle();
    info.AddSignal(timeline, signal_value);

    static constexpr std::array<vk::PipelineStageFlags, 2> wait_stage_masks = {
        vk::PipelineStageFlagBits::eAllCommands,
        vk::PipelineStageFlagBits::eColorAttachmentOutput,
    };

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };

    const vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = num_cmdbufs,
        .pCommandBuffers = cmdbufs.data(),
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };

    for (auto& operation : info.before_submit) {
        operation();
    }
    ImGui::Core::TextureManager::Submit();
    const auto submit_start = std::chrono::steady_clock::now();
    auto submit_result = instance.GetGraphicsQueue().submit(submit_info, info.fence);
    if (submit_result == vk::Result::eErrorDeviceLost) {
        Breadcrumbs::ReportDeviceLost("submit");
    }
    ASSERT_MSG(submit_result != vk::Result::eErrorDeviceLost, "Device lost during submit");
    // B4S (BB_FRAME_STATS): the other schedulers' submissions (the presenter's), on the same
    // queue and lock as the game's.
    if (BbStats::enabled) {
        auto& s = submit_stats;
        s.other_submits.fetch_add(1, std::memory_order_relaxed);
        s.other_lock_ns.fetch_add(u64((lock_end - lock_start).count()), std::memory_order_relaxed);
        s.other_submit_ns.fetch_add(
            u64((std::chrono::steady_clock::now() - submit_start).count()),
            std::memory_order_relaxed);
    }
    submitted_tick.store(signal_value, std::memory_order_release);
    submitted_tick.notify_all();

    // engine: no semaphore query here (an ioctl per submission, ~3% of the recording thread):
    // PopPendingOperations asks when an operation waits, the GPU signal thread on every fence.
    AllocateWorkerCommandBuffers();
    CarryResume(false);

    // Apply pending operations
    PopPendingOperations();
}

void Scheduler::SubmitAsync(SubmitInfo& info) {
    const u64 signal_value = work_semaphore.NextTick();
    if (on_submit) {
        on_submit(info);
    }
    EndRendering(Tbr::PassEnd::Submit);
    CarrySuspend(false);
    if (auto* profiler = GpuProfiler::Get(); profiler && profiler->Records(this)) {
        profiler->Mark(0x5B317ull, [] { return std::string{"(between submissions: GPU idle)"}; });
    }
    resume_rendering = false;
    // Every segment's command buffer is ended by its recording thread (the pool is its own);
    // MaybeSplit ended the earlier ones. A direct segment is this thread's.
    if (direct_segment) {
        Check(current_cmdbuf.end());
        current_cmdbuf = vk::CommandBuffer{};
        direct_mode = false;
        direct_segment = false;
    } else {
        Record([](vk::CommandBuffer cmdbuf) { Check(cmdbuf.end()); });
    }
    // Guest memory copies into staging this submission reads: on the copy threads by then.
    BbCopy::FlushBatch();
    info.AddSignal(work_semaphore.Handle(), signal_value);
    // Goes out once the commands handed over before it are recorded (an ordered task: in order
    // with the other submissions and after the copies and signals queued before it).
    RecordOrdered([this, submitted = batch, info = std::move(info), signal_value]() mutable {
        using Clock = std::chrono::steady_clock;
        const auto task_start = Clock::now();
        BbCopy::WaitAsync();
        std::array<vk::CommandBuffer, MaxSegments> cmdbufs;
        u32 num_cmdbufs = 0;
        for (u32 i = 0; i < MaxSegments; ++i) {
            if (submitted->segments[i]) {
                cmdbufs[num_cmdbufs++] = submitted->segments[i];
            }
        }
        recorded_segments.fetch_add(num_cmdbufs, std::memory_order_relaxed);
        recorded_submissions.fetch_add(1, std::memory_order_relaxed);
        static constexpr std::array<vk::PipelineStageFlags, 4> wait_stage_masks = {
            vk::PipelineStageFlagBits::eAllCommands,
            vk::PipelineStageFlagBits::eColorAttachmentOutput,
            vk::PipelineStageFlagBits::eAllCommands,
            vk::PipelineStageFlagBits::eAllCommands,
        };
        const vk::TimelineSemaphoreSubmitInfo timeline_si = {
            .waitSemaphoreValueCount = info.num_wait_semas,
            .pWaitSemaphoreValues = info.wait_ticks.data(),
            .signalSemaphoreValueCount = info.num_signal_semas,
            .pSignalSemaphoreValues = info.signal_ticks.data(),
        };
        const vk::SubmitInfo submit_info = {
            .pNext = &timeline_si,
            .waitSemaphoreCount = info.num_wait_semas,
            .pWaitSemaphores = info.wait_semas.data(),
            .pWaitDstStageMask = wait_stage_masks.data(),
            .commandBufferCount = num_cmdbufs,
            .pCommandBuffers = cmdbufs.data(),
            .signalSemaphoreCount = info.num_signal_semas,
            .pSignalSemaphores = info.signal_semas.data(),
        };
        {
            // B4S (BB_FRAME_STATS, BB_TIMELINE): the copies waited for, the queue lock (the
            // presenter presents under it) and vkQueueSubmit itself.
            const auto lock_start = Clock::now();
            std::scoped_lock lk{submit_mutex};
            const auto submit_start = Clock::now();
            BbTimeline::Note(BbTimeline::QueueSubmitBegin, signal_value,
                             u64((submit_start - lock_start).count()));
            for (auto& operation : info.before_submit) {
                operation();
            }
            const auto result = instance.GetGraphicsQueue().submit(submit_info, info.fence);
            if (result == vk::Result::eErrorDeviceLost) {
                Breadcrumbs::ReportDeviceLost("submit");
            }
            ASSERT_MSG(result != vk::Result::eErrorDeviceLost, "Device lost during submit");
            const auto submit_end = Clock::now();
            BbTimeline::Note(BbTimeline::QueueSubmitEnd, signal_value,
                             u64((submit_end - submit_start).count()));
            if (BbStats::enabled) {
                auto& s = submit_stats;
                const u64 submit_ns = u64((submit_end - submit_start).count());
                s.submits.fetch_add(1, std::memory_order_relaxed);
                s.copy_wait_ns.fetch_add(u64((lock_start - task_start).count()),
                                         std::memory_order_relaxed);
                s.lock_ns.fetch_add(u64((submit_start - lock_start).count()),
                                    std::memory_order_relaxed);
                s.submit_ns.fetch_add(submit_ns, std::memory_order_relaxed);
                u64 max = s.max_submit_ns.load(std::memory_order_relaxed);
                while (submit_ns > max &&
                       !s.max_submit_ns.compare_exchange_weak(max, submit_ns,
                                                              std::memory_order_relaxed)) {
                }
            }
        }
        submitted_tick.store(signal_value, std::memory_order_release);
        submitted_tick.notify_all();
        std::scoped_lock lk{recorder_mutex};
        free_batches.push_back(submitted);
    });
    if (BbStats::enabled) {
        ReportSubmitStats();
    }
    KickRecording(true);
    AllocateWorkerCommandBuffers();
    CarryResume(false);
    PopPendingOperations();
}

void Scheduler::ReportSubmitStats() {
    static auto since = std::chrono::steady_clock::now();
    static u32 frame = BbStats::frame_number.load(std::memory_order_relaxed);
    static u64 copies_seen = host_copies_issued;
    const auto now = std::chrono::steady_clock::now();
    if (now - since < std::chrono::seconds(5)) {
        return;
    }
    const u32 current = BbStats::frame_number.load(std::memory_order_relaxed);
    const double frames = std::max<u32>(current - frame, 1);
    frame = current;
    since = now;
    auto& s = submit_stats;
    const auto ms = [&](std::atomic<u64>& ns) { return double(ns.exchange(0)) / 1e6 / frames; };
    const auto per_frame = [&](std::atomic<u64>& n) { return double(n.exchange(0)) / frames; };
    const double submits = per_frame(s.submits);
    const double early = per_frame(s.early);
    const double early_draws = per_frame(s.early_draws);
    const double copy_wait = ms(s.copy_wait_ns), lock = ms(s.lock_ns), submit = ms(s.submit_ns);
    const double max_submit = double(s.max_submit_ns.exchange(0)) / 1e6;
    const double other = per_frame(s.other_submits);
    const double other_lock = ms(s.other_lock_ns), other_submit = ms(s.other_submit_ns);
    const double present = ms(s.present_ns);
    const double present_wait = ms(s.present_wait_ns);
    const double max_present = double(s.max_present_ns.exchange(0)) / 1e6;
    const double commands = ms(s.recorder_commands_ns), ordered = ms(s.recorder_ordered_ns),
                 idle = ms(s.recorder_idle_ns);
    const double copies = double(host_copies_issued - copies_seen) / frames;
    copies_seen = host_copies_issued;
    const double inputs = per_frame(Rec::vertex_inputs);
    const double inputs_skipped = per_frame(Rec::vertex_inputs_skipped);
    std::printf("Submit: %.1f/frame (BB_EARLY_SUBMIT %.1f, after %.0f draws each); per frame: "
                "copies waited %.2f ms, queue lock %.2f ms, vkQueueSubmit %.2f ms (max %.2f); "
                "presenter: %.1f submissions, lock %.2f ms, vkQueueSubmit %.2f ms, waited for the "
                "frame %.2f ms (BB_PRESENT_UNLOCKED), present %.2f ms (max %.2f); recording "
                "thread: commands %.1f ms, ordered tasks %.1f ms (submissions %.1f ms, the rest "
                "%.0f guest copies and the signals), waiting for work %.1f ms; vertex inputs "
                "recorded %.0f, skipped %.0f (BB_REC_DEDUP)\n",
                submits, early, early > 0 ? early_draws / early : 0.0, copy_wait, lock, submit,
                max_submit, other, other_lock, other_submit, present_wait, present, max_present,
                commands, ordered, copy_wait + lock + submit, copies, idle, inputs,
                inputs_skipped);
    // Why the present takes long: acquire, the GPU around the present, VK_GOOGLE_display_timing.
    {
        const double acquire = ms(s.acquire_ns);
        const double max_acquire = double(s.max_acquire_ns.exchange(0)) / 1e6;
        const double presents = double(s.presents.exchange(0));
        const double busy = double(s.presents_gpu_busy.exchange(0));
        const double drained = double(s.presents_gpu_drained.exchange(0));
        const double busy_ms = double(s.present_busy_ns.exchange(0)) / 1e6 / std::max(busy, 1.0);
        const double idle_ms =
            double(s.present_idle_ns.exchange(0)) / 1e6 / std::max(presents - busy, 1.0);
        const double shown = double(s.shown.exchange(0));
        const double shown_n = std::max(shown, 1.0);
        const double late = double(s.shown_late_ns.exchange(0)) / 1e6 / shown_n;
        const double held = double(s.shown_held_ns.exchange(0)) / 1e6 / shown_n;
        const double margin = double(s.shown_margin_ns.exchange(0)) / 1e6 / shown_n;
        const double intervals = double(std::max<u64>(s.shown_intervals.exchange(0), 1));
        const double interval = double(s.shown_interval_ns.exchange(0)) / 1e6 / intervals;
        const double before = double(s.shown_before_return.exchange(0));
        const double before_ms =
            double(s.shown_before_return_ns.exchange(0)) / 1e6 / std::max(before, 1.0);
        const double after = double(s.shown_after_return.exchange(0));
        const double after_ms =
            double(s.shown_after_return_ns.exchange(0)) / 1e6 / std::max(after, 1.0);
        // B4S PRESENT: the call alone, VK_SUBOPTIMAL_KHR, recreations and their parts, and
        // BB_PRESENT_UNLOCKED=2's wait (a present's time above includes its recreation).
        const double queue_presents = double(s.queue_presents.exchange(0));
        const double queue_present = ms(s.queue_present_ns);
        const double max_queue_present = double(s.max_queue_present_ns.exchange(0)) / 1e6;
        const double suboptimal = double(s.suboptimal.exchange(0));
        const double recreates = per_frame(s.recreates);
        const double recreate = ms(s.recreate_ns), recreate_idle = ms(s.recreate_idle_ns),
                     recreate_create = ms(s.recreate_create_ns),
                     recreate_destroy = ms(s.recreate_destroy_ns);
        const double prev_wait = ms(s.prev_wait_ns);
        static const bool keep_suboptimal = [] {
            const char* env = std::getenv("BB_PRESENT_SUBOPTIMAL");
            return !(env && std::string{env} == "recreate");
        }();
        std::printf("Present: acquire %.2f ms/frame (max %.2f); vkQueuePresentKHR %.2f ms/frame "
                    "(max %.2f), VK_SUBOPTIMAL_KHR %.0f%% of them (%s, BB_PRESENT_SUBOPTIMAL=recreate); "
                    "swapchain recreated %.2f/frame, %.2f ms/frame (device idle %.2f, "
                    "vkCreateSwapchainKHR %.2f, old one destroyed %.2f); waited outside the lock "
                    "for the previous present's work %.2f ms/frame (BB_PRESENT_UNLOCKED=2, the default); "
                    "%.0f%% of presents began with the "
                    "game's submitted GPU work unfinished, %.0f%% of those returned after it "
                    "finished (a present took %.2f ms with work queued, %.2f ms without); frames shown (VK_GOOGLE_display_timing, paced) %.1f/frame: %.2f ms "
                    "after the desired time, %.2f ms after the earliest possible, latched %.2f ms "
                    "after the GPU finished them, %.2f ms apart; shown before their present "
                    "returned %.0f (by %.2f ms), after %.0f (by %.2f ms)\n",
                    acquire, max_acquire, queue_present, max_queue_present,
                    queue_presents > 0 ? 100.0 * suboptimal / queue_presents : 0.0,
                    keep_suboptimal ? "kept" : "recreated", recreates, recreate, recreate_idle,
                    recreate_create, recreate_destroy, prev_wait,
                    presents > 0 ? 100.0 * busy / presents : 0.0,
                    busy > 0 ? 100.0 * drained / busy : 0.0, busy_ms, idle_ms, shown / frames,
                    late, held, margin,
                    interval, before, before_ms, after, after_ms);
    }
    // B4S BB_SECTIONS=1 without the draw pipe: the GPU command thread's time by part of a draw
    // (inclusive: "draw" holds the others), and what WaitAsync ran on the waiting thread itself.
    if (BbSections::Enabled()) {
        static std::array<u64, BbSections::Count> last_cycles{};
        static u64 last_draws = BbStats::draws.load(std::memory_order_relaxed);
        static u64 last_tsc = BbSections::Now(); // B4S: the sections' own clock (raw ticks on arm64)
        static auto last_time = now;
        const u64 tsc = BbSections::Now();
        const double seconds = std::chrono::duration<double>(now - last_time).count();
        const u64 all_draws = BbStats::draws.load(std::memory_order_relaxed);
        const double draws = double(std::max<u64>(all_draws - last_draws, 1));
        const double tsc_hz = BbSections::TicksPerSecond(seconds > 0 ? double(tsc - last_tsc) / seconds : 1.0);
        std::string parts;
        for (u32 i = 0; i < BbSections::Count; ++i) {
            const u64 c = BbSections::cycles[i].load(std::memory_order_relaxed);
            const double us = 1e6 * double(c - last_cycles[i]) / tsc_hz / draws;
            last_cycles[i] = c;
            if (us >= 0.005) {
                char part[64];
                std::snprintf(part, sizeof(part), "%s%s %.2f", parts.empty() ? "" : ", ",
                              BbSections::Names[i], us);
                parts += part;
            }
        }
        last_draws = all_draws;
        last_tsc = tsc;
        last_time = now;
        const auto waiter = BbCopy::TakeWaiterWork();
        std::printf("Sections (GPU command thread, us per draw, inclusive): %s; the waiting thread "
                    "ran %.0f of its own copies (%.2f MB) and %.0f queued batches per frame\n",
                    parts.empty() ? "none" : parts.c_str(), double(waiter.own_items) / frames,
                    double(waiter.own_bytes) / 1e6 / frames, double(waiter.tasks) / frames);
    }
    std::fflush(stdout);
}

void Scheduler::PriorityPendingOpsThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stoken.stop_requested()) {
        PendingOp op;
        {
            std::unique_lock lk(priority_pending_ops_mutex);
            priority_pending_ops_cv.wait(lk, stoken,
                                         [this] { return !priority_pending_ops.empty(); });
            if (stoken.stop_requested()) {
                break;
            }

            op = std::move(priority_pending_ops.front());
            priority_pending_ops.pop();
        }

        work_semaphore.Wait(op.gpu_tick);
        if (stoken.stop_requested()) {
            break;
        }

        op.callback();
    }
}

void DynamicState::Commit(const Instance& instance, const vk::CommandBuffer& cmdbuf) {
    // A null command buffer only updates the dirty flags, exactly as recording would.
    CommitWith(instance.IsDepthBoundsSupported(), instance.IsDynamicColorWriteMaskSupported(),
               instance.IsAttachmentFeedbackLoopLayoutSupported(), [&](auto&& command) {
                   if (cmdbuf) {
                       command(cmdbuf);
                   }
               });
}

} // namespace Vulkan
