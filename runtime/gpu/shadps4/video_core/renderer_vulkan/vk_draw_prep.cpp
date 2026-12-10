// SPDX-License-Identifier: GPL-2.0-or-later
// engine: speculative draw preparation on worker threads (see vk_draw_prep.h).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "bbport_ndraw.h"
#include "bbport_pm4_fast.h"
#include "bbport_threads.h"
#include "bbport_ndraw_gate.h"
#include "bbport_toggles.h"
#include "common/thread.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderer_vulkan/vk_draw_prep.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include <xxhash.h>

namespace Vulkan {

namespace {

bool IsDirectDraw(AmdGpu::PM4ItOpcode opcode) {
    using AmdGpu::PM4ItOpcode;
    return opcode == PM4ItOpcode::DrawIndex2 || opcode == PM4ItOpcode::DrawIndexOffset2 ||
           opcode == PM4ItOpcode::DrawIndexAuto;
}

/// Walks the type-3 packets of a command buffer (type-2 padding skipped).
template <typename Func>
void ForEachPacket(std::span<const u32> commands, Func&& func) {
    for (size_t at = 0; at < commands.size();) {
        const auto* header = reinterpret_cast<const AmdGpu::PM4Header*>(commands.data() + at);
        if (header->type == 2) {
            ++at;
            continue;
        }
        if (header->type != 3) {
            return;
        }
        const size_t words = header->type3.NumWords() + 1;
        if (at + words > commands.size()) {
            return;
        }
        func(header);
        at += words;
    }
}

/// ForEachPacket, with the PM4 of each B4S_NDRAW_NATIVE=mesh run (a version-4 marker NOP: packets the game's
/// render thread built in place of the executor's, kept outside the command buffer) at its marker's place, as the
/// GPU thread applies them (liverpool.cpp): the scanner's checksums, the workers' register state and the draw
/// ordinals stay those of the GPU thread.
template <typename Func>
void ForEachPacketNative(std::span<const u32> commands, Func&& func) {
    ForEachPacket(commands, [&](const AmdGpu::PM4Header* header) {
        if (header->type3.opcode == AmdGpu::PM4ItOpcode::Nop) {
            const auto* data = reinterpret_cast<const u32*>(header) + 1;
            if (const auto stream = BbNdraw::NativeStream(data, header->type3.NumWords()); !stream.empty()) {
                ForEachPacket(stream, func);
                return;
            }
        }
        func(header);
    });
}

u32 DefaultWorkerCount() {
    // Workers are SCHED_IDLE and claim whole buffers, so more of them only use more idle
    // cores: half the hardware threads (Steam Deck 4, 16-thread desktop 8); BB_PREP_WORKERS (0-16) when set.
    // B4S, 2026-12-10: one function with the nDraw gate (bbport_ndraw_gate.h), which keeps B4S_NDRAW_NATIVE off without
    // workers; the same rule as before.
    return BbNdrawGate::PrepWorkers(std::getenv("BB_PREP_WORKERS"), BbThreads::Available());
}

/// Flattened user data of one submission: chunks never move, so the GPU thread can read a
/// prepared draw's data while the worker keeps appending.
struct FlatArena {
    static constexpr size_t ChunkWords = 16 * 1024;
    std::vector<std::unique_ptr<u32[]>> chunks;
    size_t used = ChunkWords;

    const u32* Append(const std::vector<u32>& data) {
        return AppendArray(data.data(), data.size());
    }

    /// Trivially copyable elements, 8-byte aligned (sharps hold u64 bit fields).
    template <typename T>
    const T* AppendArray(const T* data, size_t count) {
        static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= 8);
        const size_t words = (count * sizeof(T) + sizeof(u32) - 1) / sizeof(u32);
        used = (used + 1) & ~size_t(1);
        if (chunks.empty() || words > ChunkWords - std::min(used, ChunkWords)) {
            chunks.push_back(std::make_unique<u32[]>(std::max(ChunkWords, words)));
            used = 0;
        }
        u32* dst = chunks.back().get() + used;
        if (count) {
            std::memcpy(dst, data, count * sizeof(T));
        }
        used += words;
        return reinterpret_cast<const T*>(dst);
    }
};

/// Reads the stage's resource sharps from the worker's flattened user data, so the GPU thread
/// only binds them (the sharp fetches and texture-description hashing were ~7% of it).
void PrepareResources(const Shader::Info& info, PreparedStage& stage, FlatArena& arena) {
    thread_local std::vector<AmdGpu::Image> images;
    thread_local std::vector<u64> hashes;
    thread_local std::vector<AmdGpu::Sampler> samplers;
    thread_local std::vector<AmdGpu::Buffer> buffers;
    images.clear();
    hashes.clear();
    samplers.clear();
    buffers.clear();
    for (const auto& res : info.images) {
        images.push_back(res.GetSharp(info));
        hashes.push_back(ImageDescHash(images.back(), res));
    }
    for (const auto& res : info.samplers) {
        samplers.push_back(res.GetSharp(info));
    }
    for (const auto& res : info.buffers) {
        buffers.push_back(res.IsSpecial() ? AmdGpu::Buffer::Null() : res.GetSharp(info));
    }
    stage.image_sharps = arena.AppendArray(images.data(), images.size());
    stage.image_hashes = arena.AppendArray(hashes.data(), hashes.size());
    stage.sampler_sharps = arena.AppendArray(samplers.data(), samplers.size());
    stage.buffer_sharps = arena.AppendArray(buffers.data(), buffers.size());
    stage.num_images = static_cast<u32>(images.size());
    stage.num_samplers = static_cast<u32>(samplers.size());
    stage.num_buffers = static_cast<u32>(buffers.size());
}

/// Rasterizer::BindVertexBuffers' pure part (GraphicsPipeline::GetVertexInputs for the dynamic
/// vertex input path, and the merge of the stream memory into ranges).
void PrepareVertexInputs(const Shader::Info& vs, const Shader::Gcn::FetchShaderData& fetch,
                         const AmdGpu::Regs& regs, PreparedVertexInputs& out, FlatArena& arena) {
    using InstanceIdType = Shader::Gcn::VertexAttribute::InstanceIdType;
    thread_local std::vector<vk::VertexInputAttributeDescription2EXT> attributes;
    thread_local std::vector<vk::VertexInputBindingDescription2EXT> bindings;
    thread_local std::vector<AmdGpu::Buffer> buffers;
    thread_local std::vector<PreparedVertexInputs::Range> ranges, merged;
    thread_local std::vector<u8> range_index;
    attributes.clear();
    bindings.clear();
    buffers.clear();
    ranges.clear();
    merged.clear();
    range_index.clear();
    for (const auto& attrib : fetch.attributes) {
        const auto step_rate = attrib.GetStepRate();
        const auto buffer = attrib.GetSharp(vs);
        // The V# may come from user data the guest is still writing: an unknown format leaves
        // the inputs to the GPU thread, which reads them once the draw is submitted (the
        // assertion in SurfaceFormat stopped the process here).
        const vk::Format format =
            LiverpoolToVK::TrySurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
        if (format == vk::Format::eUndefined &&
            buffer.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid) {
            out.valid = false;
            return;
        }
        attributes.push_back({
            .location = attrib.semantic,
            .binding = attrib.semantic,
            .format = format,
            .offset = 0,
        });
        bindings.push_back({
            .binding = attrib.semantic,
            .stride = buffer.GetStride(),
            .inputRate = step_rate == InstanceIdType::None ? vk::VertexInputRate::eVertex
                                                           : vk::VertexInputRate::eInstance,
            .divisor = step_rate == InstanceIdType::OverStepRate0 ? regs.vgt_instance_step_rate_0
                       : step_rate == InstanceIdType::OverStepRate1
                           ? regs.vgt_instance_step_rate_1
                           : 1u,
        });
        buffers.push_back(buffer);
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            ranges.push_back({buffer.base_address, buffer.base_address + buffer.GetSize()});
        }
    }
    std::ranges::sort(ranges, {}, &PreparedVertexInputs::Range::base);
    for (const auto& range : ranges) {
        if (merged.empty() || merged.back().end < range.base) {
            merged.push_back(range);
        } else {
            merged.back().end = std::max(merged.back().end, range.end);
        }
    }
    for (const auto& buffer : buffers) {
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            const auto it = std::ranges::find_if(merged, [&](const auto& range) {
                return buffer.base_address >= range.base && buffer.base_address < range.end;
            });
            range_index.push_back(static_cast<u8>(it - merged.begin()));
        }
    }
    out.attributes = arena.AppendArray(attributes.data(), attributes.size());
    out.bindings = arena.AppendArray(bindings.data(), bindings.size());
    out.buffers = arena.AppendArray(buffers.data(), buffers.size());
    out.range_index = arena.AppendArray(range_index.data(), range_index.size());
    out.ranges = arena.AppendArray(merged.data(), merged.size());
    out.count = static_cast<u32>(attributes.size());
    out.num_ranges = static_cast<u32>(merged.size());
    out.buffers_hash =
        buffers.empty() ? 0 : XXH3_64bits(buffers.data(), buffers.size() * sizeof(AmdGpu::Buffer));
    out.valid = true;
}

} // namespace

DrawPreparation::DrawPreparation(PipelineCache& pipeline_cache_)
    : pipeline_cache{pipeline_cache_} {
    worker_count = DefaultWorkerCount();
    // B4S B4S_NDRAW_NATIVE=mesh (design doc §20.1): the workers reach the native draws before the GPU thread.
    // B4S_PM4_PREP_EARLY=1 (docs/research/gpu-thread-cost.md): the same for the PM4 path's draws.
    early = worker_count != 0 && ((BbNdraw::Mesh() && BbNdraw::FastPaths()) || BbPm4::PrepEarly());
    if (early) {
        // §21.2: the lanes adapt by default (one worker per buffer while the workers keep ahead), and the helpers
        // keep to the slowest cores: speculative work never takes the big cores the game's threads queue for.
        const char* env = std::getenv("B4S_NDRAW_PREP_LANES");
        adaptive = !(env && *env) || std::strcmp(env, "auto") == 0;
        lanes = std::clamp<u32>(adaptive ? 2u : u32(std::strtoul(env, nullptr, 10)), 1u,
                                std::max<u32>(worker_count, 1u));
        lanes_now.store(adaptive ? 1u : lanes, std::memory_order_relaxed);
        const char* cores = std::getenv("B4S_NDRAW_PREP_CORES");
        little = !(cores && *cores) || std::strcmp(cores, "any") != 0;
        std::printf("GPU: %s: draw preparation takes a buffer once its scan starts, %s %u lanes per "
                    "buffer of %u draws or more (B4S_NDRAW_PREP_LANES), workers skip draws the GPU thread passed, "
                    "helpers on %s (B4S_NDRAW_PREP_CORES; design doc §20.1, §21.2)\n",
                    BbNdraw::Mesh() ? "B4S_NDRAW_NATIVE=mesh" : "B4S_PM4_PREP_EARLY", adaptive ? "1 to" : "",
                    lanes, kLaneMinDraws, little ? "the slowest cores" : "any core");
    }
    if (worker_count) {
        scanner = std::jthread([this](std::stop_token stop) { ScannerLoop(stop); });
    }
    for (u32 i = 0; i < worker_count; ++i) {
        workers.emplace_back([this, i](std::stop_token stop) { WorkerLoop(stop, i); });
    }
    std::printf("GPU: draw preparation workers: %u (+1 scanner, %u hardware threads)\n",
                worker_count, BbThreads::Available());
}

DrawPreparation::~DrawPreparation() {
    for (auto& worker : workers) {
        worker.request_stop();
    }
    if (scanner.joinable()) {
        scanner.request_stop();
    }
    cv.notify_all();
    workers.clear();
    scanner = {};
}

std::shared_ptr<DrawPreparation::Submission> DrawPreparation::Build(
    std::span<const u32> commands) {
    if (!Enabled()) {
        return {};
    }
    auto submission = std::make_shared<Submission>();
    submission->commands.assign(commands.begin(), commands.end());
    ForEachPacketNative(submission->commands, [&](const AmdGpu::PM4Header* header) {
        submission->num_draws += IsDirectDraw(header->type3.opcode);
    });
    submission->draws = std::make_unique<PreparedDraw[]>(submission->num_draws);
    submission->lanes = early && submission->num_draws >= kLaneMinDraws ? lanes_now.load(std::memory_order_relaxed) : 1;
    return submission;
}

void DrawPreparation::Enqueue(u64 seq, std::shared_ptr<Submission> submission) {
    if (!submission) {
        return;
    }
    submission->seq = seq;
    {
        std::scoped_lock lk{mutex};
        submissions.push_back(std::move(submission));
    }
    cv.notify_all();
}

void DrawPreparation::BeginSubmission(u64 seq, const AmdGpu::Regs& regs, u64 reg_checksum) {
    current_draw = 0;
    current.reset();
    if (!Enabled()) {
        return;
    }
    gpu_seq.store(seq, std::memory_order_release);
    std::scoped_lock lk{mutex};
    if (!baseline_ready) {
        initial_regs = std::make_unique<AmdGpu::Regs>(regs);
        tail_regs = std::make_unique<AmdGpu::Regs>(regs);
        initial_checksum = tail_checksum = reg_checksum;
        baseline_seq = tail_seq = seq;
        baseline_ready = true;
        cv.notify_all();
    }
    // Idle helpers can starve on a busy CPU. Rather than queueing without bound, restart
    // them from the GPU thread's own state (one register copy) once the scanner lags.
    constexpr u64 MaxScanLag = 64;
    if (!submissions.empty() && seq > tail_seq + MaxScanLag &&
        submissions.front()->seq < seq && !submissions.front()->scanned.load()) {
        *tail_regs = regs;
        tail_seq = seq;
        tail_checksum = reg_checksum;
        while (!submissions.empty() && submissions.front()->seq < seq) {
            submissions.pop_front();
        }
        ++rebases;
        cv.notify_all();
    }
    if (!submissions.empty() && seq >= submissions.front()->seq &&
        seq - submissions.front()->seq < submissions.size()) {
        current = submissions[seq - submissions.front()->seq];
    }
}

void DrawPreparation::EndSubmission() {
    if (current) {
        current->gpu_done.store(true, std::memory_order_release);
        current.reset();
    }
    if (Enabled()) {
        Collect();
    }
}

const PreparedDraw* DrawPreparation::NextDraw() {
    if (!current || current_draw >= current->num_draws) {
        return nullptr;
    }
    const PreparedDraw* draw = &current->draws[current_draw++];
    if (early) { // B4S §20.1: workers behind this skip ahead
        current->gpu_draw.store(current_draw, std::memory_order_relaxed);
        // §21.2: a draw whose worker is not there yet (or still at it) counts toward more lanes
        const u32 state = draw->state.load(std::memory_order_relaxed);
        const bool late = state == PreparedDraw::Pending || state == PreparedDraw::Claimed;
        window_late += late;
        late_draws += late;
        ++seen_draws;
        if (++window_draws == 1024) {
            const u32 now = lanes_now.load(std::memory_order_relaxed);
            if (adaptive && window_late * 100 > window_draws * 6 && now < lanes) {
                lanes_now.store(now + 1, std::memory_order_relaxed);
            } else if (adaptive && window_late * 1000 < window_draws * 15 && now > 1) {
                lanes_now.store(now - 1, std::memory_order_relaxed);
            }
            lane_sum += lanes_now.load(std::memory_order_relaxed);
            ++lane_draws;
            window_draws = window_late = 0;
        }
    }
    if (BbToggle::Disabled(BbToggle::DrawPreparation)) {
        return nullptr;
    }
    return draw;
}

void DrawPreparation::Collect() {
    std::scoped_lock lk{mutex};
    while (!submissions.empty()) {
        const auto& front = submissions.front();
        if (!baseline_ready || !front->gpu_done.load(std::memory_order_acquire)) {
            break;
        }
        if (front->seq >= baseline_seq) {
            // Its delta moves the restart state to the start of the next buffer.
            if (!front->scanned.load(std::memory_order_acquire)) {
                break;
            }
            front->delta.Apply(*tail_regs);
            tail_seq = front->seq + 1;
            tail_checksum = front->end_checksum;
        }
        submissions.pop_front();
    }
}

// B4S §21.2: the calling helper (scanner, worker) onto the CPUs with the lowest cpuinfo_max_freq among those it may
// run on (Poco X6: the four Cortex-A55), so its speculative work never queues on the cores the game's threads
// need. Nothing changes on a CPU whose cores are all alike, or when the frequencies cannot be read.
void DrawPreparation::PlaceHelper() {
#if defined(__linux__)
    if (!early || !little) {
        return;
    }
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        return;
    }
    long lowest = 0;
    cpu_set_t slow;
    CPU_ZERO(&slow);
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed)) {
            continue;
        }
        char path[96];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
        FILE* file = std::fopen(path, "r");
        long freq = 0;
        if (file) {
            if (std::fscanf(file, "%ld", &freq) != 1) {
                freq = 0;
            }
            std::fclose(file);
        }
        if (freq <= 0) {
            return; // unknown: leave the placement to the scheduler
        }
        if (!lowest || freq < lowest) {
            lowest = freq;
            CPU_ZERO(&slow);
        }
        if (freq == lowest) {
            CPU_SET(cpu, &slow);
        }
    }
    if (lowest && CPU_COUNT(&slow) < CPU_COUNT(&allowed)) {
        sched_setaffinity(0, sizeof(slow), &slow);
    }
#endif
}

void DrawPreparation::ScannerLoop(std::stop_token stop) {
    Common::SetCurrentThreadName("bb:DrawScan");
    BbThreads::MakeBackground();
    PlaceHelper(); // B4S §21.2
    std::unique_ptr<AmdGpu::Regs> regs;
    u64 checksum = 0;
    u64 next_seq = 0;
    {
        std::unique_lock lk{mutex};
        cv.wait(lk, stop, [&] { return baseline_ready; });
        if (stop.stop_requested()) {
            return;
        }
        regs = std::make_unique<AmdGpu::Regs>(*initial_regs);
        checksum = initial_checksum;
        next_seq = baseline_seq;
    }
    AmdGpu::RegDirty dirty;
    while (!stop.stop_requested()) {
        std::shared_ptr<Submission> submission;
        {
            std::unique_lock lk{mutex};
            cv.wait(lk, stop, [&] {
                return next_seq < tail_seq ||
                       (!submissions.empty() && submissions.back()->seq >= next_seq);
            });
            if (stop.stop_requested()) {
                return;
            }
            if (next_seq < tail_seq) {
                // Rebased by the GPU thread: continue from its state.
                *regs = *tail_regs;
                checksum = tail_checksum;
                next_seq = tail_seq;
                continue;
            }
            // Unscanned buffers are only collected by a rebase, so `next_seq` is still queued.
            submission = submissions[next_seq - submissions.front()->seq];
        }
        submission->start_checksum = checksum;
        if (early) {
            // B4S §20.1: workers may take it now (they apply its packets themselves; the earlier buffers' deltas
            // are complete).
            {
                std::scoped_lock lk{mutex};
                submission->started.store(true, std::memory_order_release);
            }
            cv.notify_all();
        }
        dirty.Clear();
        ForEachPacketNative(submission->commands, [&](const AmdGpu::PM4Header* header) {
            AmdGpu::Liverpool::ApplyGraphicsRegisterPacket(*regs, header, checksum, &dirty);
        });
        submission->delta.Capture(*regs, dirty);
        submission->end_checksum = checksum;
        {
            std::scoped_lock lk{mutex};
            submission->scanned.store(true, std::memory_order_release);
        }
        ++next_seq;
        cv.notify_all();
    }
}

void DrawPreparation::WorkerLoop(std::stop_token stop, u32 index) {
    Common::SetCurrentThreadName(("bb:DrawPrep" + std::to_string(index)).c_str());
    BbThreads::MakeBackground();
    PlaceHelper(); // B4S §21.2
    auto regs = std::make_unique<AmdGpu::Regs>();
    constexpr u64 NoPosition = ~0ull;
    u64 position = NoPosition; ///< `regs` holds the state at the start of this buffer
    PipelineSelection sel{};
    sel.regs = regs.get();
    PrepWorker prep_worker{};
    sel.worker = &prep_worker;
    FlatArena arena;
    std::vector<std::shared_ptr<Submission>> path;
    // B4S B4S_NDRAW_NATIVE=mesh (design doc §19.3): the 'NDSL' NOP ahead of the next native draw, read as the GPU
    // command thread reads it (BbNdraw::NativeSlot); its slot request goes to the pipeline selection when the draw
    // binds in the API-slot layout, so slot-layout draws are prepared too.
    // B4S_NDRAW_FAST=0 turns this off with the other fast paths (the 2026-12-06 behaviour, for an A/B).
    const bool mesh = BbNdraw::Mesh() && BbNdraw::FastPaths();
    // B4S_PM4_PREP_EARLY: the key's hash from the worker on the PM4 path too (std::hash of the same key).
    const bool hash_keys = BbNdraw::FastPaths() || BbPm4::PrepEarly();
    BbNdraw::SlotDraw slot{};
    bool slot_set = false;

    // The nearest scanned buffer the GPU thread has not reached and no worker has claimed.
    // B4S §20.1 (early): or one whose scan has started; and up to `lanes` workers take it.
    const auto claimable = [&]() -> std::shared_ptr<Submission> {
        const u64 gpu = gpu_seq.load(std::memory_order_acquire);
        for (const auto& submission : submissions) {
            if (submission->seq >= gpu && submission->seq >= tail_seq &&
                (submission->scanned.load(std::memory_order_acquire) ||
                 (early && submission->started.load(std::memory_order_acquire))) &&
                submission->claims.load(std::memory_order_relaxed) < submission->lanes) {
                return submission;
            }
        }
        return {};
    };

    while (!stop.stop_requested()) {
        std::shared_ptr<Submission> target;
        {
            std::unique_lock lk{mutex};
            // gpu_seq moves without the lock: keep the candidate the predicate found.
            cv.wait(lk, stop, [&] {
                target = baseline_ready ? claimable() : nullptr;
                return target != nullptr;
            });
            if (stop.stop_requested() || !target) {
                return;
            }
            target->claims.fetch_add(1, std::memory_order_relaxed); // under the mutex
            // Buffers between this worker's state and the target: their deltas. A position
            // already collected (or past the target) restarts from the queue's tail state.
            if (position == NoPosition || position < tail_seq || position > target->seq) {
                *regs = *tail_regs;
                position = tail_seq;
            }
            const u64 front = submissions.front()->seq;
            path.clear();
            for (u64 seq = position; seq < target->seq; ++seq) {
                path.push_back(submissions[seq - front]);
            }
        }
        for (const auto& step : path) {
            step->delta.Apply(*regs);
        }
        path.clear();
        u64 checksum = target->start_checksum;
        u32 ordinal = 0;
        const u32 num_lanes = target->lanes;
        u64 skipped = 0;
        arena = FlatArena{};
        slot_set = false;
        ForEachPacketNative(target->commands, [&](const AmdGpu::PM4Header* header) {
            AmdGpu::Liverpool::ApplyGraphicsRegisterPacket(*regs, header, checksum);
            if (mesh && header->type3.opcode == AmdGpu::PM4ItOpcode::Nop) {
                const auto* data = reinterpret_cast<const u32*>(header) + 1;
                const u32 words = header->type3.NumWords();
                if (words >= 1 && data[0] == BbNdraw::kSlotNopMagic) { // other NOPs (size hints) leave it
                    slot_set = BbNdraw::ReadSlotNop(data, words, slot);
                }
                return;
            }
            if (!IsDirectDraw(header->type3.opcode)) {
                return;
            }
            // A native draw's 'NDSL' is for this draw only (the GPU command thread's EndNativeDraw).
            const bool slot_layout = slot_set && BbNdraw::SlotWanted(slot);
            slot_set = false;
            // B4S §20.1: a draw the GPU thread has passed in this buffer is skipped (its registers are applied
            // above), so a worker behind catches up instead of preparing for nobody; with several workers on the
            // buffer, each prepares the draws no other one has claimed (they leapfrog, and one alone covers all).
            if (early && target->seq == gpu_seq.load(std::memory_order_acquire) &&
                ordinal < target->gpu_draw.load(std::memory_order_relaxed)) {
                ++skipped;
                ++ordinal;
                return;
            }
            if (num_lanes > 1 && ordinal < target->num_draws) {
                u32 expected = PreparedDraw::Pending;
                if (!target->draws[ordinal].state.compare_exchange_strong(expected, PreparedDraw::Claimed,
                                                                          std::memory_order_acq_rel)) {
                    ++ordinal;
                    return;
                }
            }
            // Past the GPU thread the draws are no longer worth preparing.
            if (ordinal < target->num_draws &&
                target->seq >= gpu_seq.load(std::memory_order_acquire)) {
                auto& draw = target->draws[ordinal];
                prep_worker.stages.clear();
                prep_worker.failed = false;
                sel.draw_indirect_params = {};
                const Shader::SlotRequest request{{&slot.layouts[0], &slot.layouts[1], nullptr, nullptr}};
                Shader::slot_request = slot_layout ? &request : nullptr;
                const bool prepared = pipeline_cache.PrepareGraphicsPipeline(sel);
                Shader::slot_request = nullptr;
                if (prepared) {
                    draw.reg_checksum = checksum;
                    draw.key = sel.graphics_key;
                    draw.slot_tag = slot_layout ? slot.tag : 0;
                    draw.key_hash_valid = hash_keys;
                    draw.key_hash = hash_keys ? std::hash<GraphicsPipelineKey>{}(sel.graphics_key) : 0;
                    draw.num_stages = static_cast<u32>(prep_worker.stages.size());
                    for (u32 i = 0; i < draw.num_stages; ++i) {
                        const auto& stage = prep_worker.stages[i];
                        draw.stages[i] = {
                            .program = stage.program,
                            .hash = stage.hash,
                            .hw_stage = stage.hw_stage,
                            .pgm_base = stage.pgm_base,
                            .flat = arena.Append(*stage.flat),
                            .flat_size = static_cast<u32>(stage.flat->size()),
                        };
                        PrepareResources(prep_worker.infos.at(stage.program).info, draw.stages[i],
                                         arena);
                    }
                    draw.vertex.valid = false;
                    const auto* vs = sel.infos[static_cast<u32>(Shader::SwStage::Vertex)];
                    if (vs && sel.fetch_shader) {
                        PrepareVertexInputs(*vs, *sel.fetch_shader, *regs, draw.vertex, arena);
                    }
                    draw.state.store(PreparedDraw::Ready, std::memory_order_release);
                } else {
                    draw.state.store(PreparedDraw::Unavailable, std::memory_order_release);
                }
            }
            ++ordinal;
        });
        // The arena's chunks live as long as the submission (B4S §20.1: each lane hands its own over).
        {
            std::scoped_lock lk{target->flat_mutex};
            for (auto& chunk : arena.chunks) {
                target->flat_chunks.push_back(std::move(chunk));
            }
        }
        arena.chunks.clear();
        if (skipped) {
            skipped_draws.fetch_add(skipped, std::memory_order_relaxed);
        }
        position = target->seq + 1;
    }
}

void DrawPreparation::Count(bool was_used) {
    ++(was_used ? used : unused);
    static const bool stats = std::getenv("BB_FRAME_STATS") != nullptr;
    // The clock is read every 1024 draws: per draw it was 8% of the GPU thread.
    if (!stats || ((used + unused) & 1023) != 0) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    std::printf("Draw preparation: %llu prepared pipelines used, %llu not (%u workers, "
                "%llu scanner rebases)\n",
                static_cast<unsigned long long>(used), static_cast<unsigned long long>(unused),
                worker_count, static_cast<unsigned long long>(rebases));
    if (early) { // B4S §20.1, §21.2
        std::printf("Draw preparation (%s): buffers taken once their scan starts, lanes %.2f on "
                    "average (%s, at most %u); %.1f %% of the draws found their prepared state not ready; %llu draws "
                    "skipped by workers the GPU thread had passed; helpers on %s\n",
                    BbNdraw::Mesh() ? "B4S_NDRAW_NATIVE=mesh" : "B4S_PM4_PREP_EARLY",
                    lane_draws ? double(lane_sum) / double(lane_draws) : double(lanes_now.load()),
                    adaptive ? "adaptive" : "fixed", lanes,
                    seen_draws ? 100.0 * double(late_draws) / double(seen_draws) : 0.0,
                    static_cast<unsigned long long>(skipped_draws.exchange(0)),
                    little ? "the slowest cores" : "any core");
        lane_sum = lane_draws = late_draws = seen_draws = 0;
    }
    used = unused = 0;
}

} // namespace Vulkan
