// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "bbport_copy.h"
#include "bbport_pm4_fast.h" // B4S: B4S_STREAM_REUSE_SLOTS (docs/research/cpu-per-draw-plan.md)

#include <algorithm>
#include <deque>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <array>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>
#include <boost/container/small_vector.hpp>

#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/fault_manager.h"
#include "video_core/buffer_cache/range_set.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {
class GraphicsPipeline;
struct SubmitInfo;
class Runtime;
class StagingBufferPool;
} // namespace Vulkan

namespace VideoCore {

class TextureCache;
class MemoryTracker;
class PageManager;

/// engine: an IntervalList whose every change advances `generation`: lookups of the buffer
/// cache's residency remember their answers for as long as nothing changed (ResidencyMemo).
template <class IV = Interval>
class TrackedIntervalList : public IntervalList<IV> {
public:
    void Add(IV value) {
        ++generation;
        IntervalList<IV>::Add(value);
    }
    void Subtract(u64 start, u64 end) {
        ++generation;
        IntervalList<IV>::Subtract(start, end);
    }
    void Clear() {
        ++generation;
        IntervalList<IV>::Clear();
    }
    static inline u64 generation = 1;
};

class BufferCache {
    static constexpr u64 ADDRESS_SPACE_BITS = 40;
    // engine: arena pages are 4 GiB unless the driver's buffer size limit is lower (AMD's
    // Windows driver: 2 GiB); an arena spans up to two pages, so they shrink to half the limit.
    static constexpr u64 MAX_ARENA_PAGE_BITS = 32;
    static constexpr u64 MIN_ARENA_PAGE_BITS = 30;
    static constexpr u64 MAX_ARENA_PAGES = u64{1} << (ADDRESS_SPACE_BITS - MIN_ARENA_PAGE_BITS);
    static constexpr u64 MIN_BLOCK_SIZE = 16_KB;

public:
    /// Read-only bindings up to this size are copied into a stream buffer (bbport: public for
    /// the draw pipeline's constant ring).
    static constexpr u64 STREAM_THRESHOLD = 128_KB;
    /// B4S (BB_TBR_HOIST): how far ObtainReadPart may skip the stream ring ahead after a wrap.
    static constexpr u64 STREAM_PAD_MAX = 16_MB;

    explicit BufferCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool,
                         TextureCache& texture_cache, PageManager& tracker);
    ~BufferCache();

    /// Returns a pointer to GDS device local buffer.
    [[nodiscard]] const Buffer* GetGdsBuffer() const noexcept {
        return &gds_buffer;
    }

    /// Retrieves the device local DBA page table buffer.
    [[nodiscard]] Buffer* GetBdaPageTableBuffer() noexcept {
        return bda_pagetable_buffer.get();
    }

    /// Retrieves the fault buffer.
    [[nodiscard]] Buffer* GetFaultBuffer() noexcept {
        return fault_manager->GetFaultBuffer();
    }

    /// Retrieves the stream buffer.
    StreamBuffer& GetStreamBuffer() noexcept {
        return stream_buffer;
    }

    /// Returns minimum granularity of a sparse memory bind.
    u32 GetSparsePageShift() const noexcept {
        return block_shift;
    }

    /// Invalidates any buffer in the logical page range.
    void InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks = false);

    /// engine: a guest write fault at `device_addr` was handled; unprotect its neighbourhood.
    void ExtendWriteFault(VAddr device_addr, u64 guest_rip = 0);

    /// Flushes any GPU modified buffer in the logical page range back to CPU memory.
    void ReadMemory(VAddr device_addr, u64 size, bool is_write = false, bool assume_locks = false);

    /// engine: a new draw or dispatch is being recorded: the per-binding housekeeping of
    /// EnsureResident (unmaps, demotions, assets, late writes) runs once for it, not per binding.
    void NewPacket() noexcept {
        ++packet_epoch;
    }

    /// Finds a buffer for the specified region.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBuffer(VAddr device_addr, u32 size,
                                                             bool is_written,
                                                             bool is_texel_buffer = false);

    /// B4S (BB_TBR_HOIST): a read-only binding at `base` of which only [lo, hi) is read (a vertex
    /// stream: the bytes its vertex indices can reach). Bound where `base` would be: the returned
    /// offset is that of `base`, the bytes before `lo` are not set. The part is copied into the
    /// stream ring by a host copy (no transfer command, no barrier: the render pass goes on) when
    /// the CPU has modified it, it is small and the GPU has not written it; otherwise it is
    /// synchronized in the arena for that part alone. nullopt: the caller takes ObtainBuffer.
    [[nodiscard]] std::optional<std::pair<const Buffer*, u64>> ObtainReadPart(VAddr base, u64 lo,
                                                                            u64 hi, bool& in_ring);

    /// Attempts to obtain a buffer without modifying the cache contents.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBufferForImage(VAddr device_addr, u32 size);

    /// B4S B4S_NDRAW_NATIVE=mesh (docs/research/ndraw-native-design.md §19.7): between BeginStreamReuse and
    /// EndStreamReuse (one native run, on the GPU command thread) a read-only range already copied into the stream
    /// ring during this run, in this submission, is bound from that copy again instead of being copied once more.
    /// A run holds registers, NOPs and draws only: no command between its draws writes guest memory (WRITE_DATA,
    /// DMA, labels), and a binding the GPU writes (is_written) ends the reuse for the rest of the run.
    void BeginStreamReuse() noexcept {
        ++stream_reuse_epoch;
        stream_reuse = true;
    }
    void EndStreamReuse() noexcept {
        stream_reuse = false;
    }
    /// B4S B4S_PM4_STREAM_REUSE (docs/research/gpu-thread-cost.md): the same rule on the PM4 path. The decoder ends
    /// the window (BreakStreamReuse) at every packet that is not a register write, a NOP or a direct draw, before and
    /// after it, and at each command buffer's start and end; a direct draw binds inside the current window
    /// (SetStreamReuse(true) for the draw, then the previous value back). Returns the previous value.
    bool SetStreamReuse(bool on) noexcept {
        const bool before = stream_reuse;
        stream_reuse = on;
        return before;
    }
    void BreakStreamReuse() noexcept {
        ++stream_reuse_epoch;
        ++stream_reuse_breaks;
    }
    /// Windows started (BreakStreamReuse) since the last call (the GPU command thread).
    u64 TakeStreamReuseBreaks() noexcept {
        const u64 out = stream_reuse_breaks;
        stream_reuse_breaks = 0;
        return out;
    }
    struct StreamReuseStats {
        u64 reused, reused_bytes, copied;
        u64 evicted; ///< B4S B4S_STREAM_REUSE_SLOTS: copies of the window pushed out of their slot by another range
    };
    /// The counts since the last call (the GPU command thread).
    StreamReuseStats TakeStreamReuseStats() noexcept {
        const StreamReuseStats out{stream_reused, stream_reused_bytes, stream_copied_in_runs, stream_reuse_evicted};
        stream_reused = stream_reused_bytes = stream_copied_in_runs = stream_reuse_evicted = 0;
        return out;
    }
    /// B4S B4S_STREAM_REUSE_SLOTS: the memo's size (the "PM4 draws" line).
    [[nodiscard]] std::size_t StreamReuseSlotCount() const noexcept {
        return stream_reuse_memo.size();
    }

    /// B4S, 2026-12-08 (BB_TBR_PREPASS): the decoder window (stream_reuse_epoch) and the CPU write
    /// epoch now. A pass's front takes uploads only while both are what they were at its begin
    /// (Scheduler::ArmPrePass): no packet that may write guest memory and no CPU write fault since.
    [[nodiscard]] std::pair<u64, u64> UploadWindow() const noexcept;

    /// engine BB_GUEST_IN_PLACE: where a command processor write (WRITE_DATA) the GPU performs in
    /// stream order lands: the arena over the game's memory, if the range is bound there in place.
    /// Not counted as a GPU write of the block (those move blocks to VRAM): it is CPU data, as a PC
    /// game's constant updates. The range counts as GPU-modified until the GPU has done it, so no
    /// copy of it is taken before (IsRegionGpuModified).
    [[nodiscard]] std::optional<std::pair<const Buffer*, u64>> CommandWriteTarget(VAddr device_addr,
                                                                                u32 size);

    /// Return true when a region is modified from the CPU
    [[nodiscard]] bool IsRegionCpuModified(VAddr addr, size_t size);

    /// Return true when a region is modified from the GPU
    [[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size);

    /// Processes the fault buffer.
    void ProcessFaultBuffer();

    /// Synchronizes all buffers needed for DMA.
    void SynchronizeDmaBuffers();

    /// engine (BB_PREUPLOAD): notes a guest mapping or unmapping (Rasterizer::MapMemory): the
    /// game's GPU memory (direct memory of type 3 with GPU access) is pre-uploaded.
    void NotePreuploadMapping(VAddr addr, u64 size, bool mapped);
    /// engine (BB_PREUPLOAD): uploads up to `budget` bytes of that memory which the CPU changed and
    /// then left alone for a few frames into the arena, ahead of its use (draw recording thread).
    void Preupload(u64 budget);
    /// engine (BB_GPU_WRITE_TWINS): forgets the twins of unmapped guest memory.
    void DropTwins(VAddr addr, u64 size);

    /// Commits pending sparse buffer memory binds. Must be called before every scheduler submit.
    void SubmitPendingArenaBinds(Vulkan::SubmitInfo& info);

    /// engine BB_GUEST_IN_PLACE: the game unmapped [addr, addr + size) (a guest thread): arena
    /// blocks bound to its memory there are unbound before the next binding (GPU side).
    void UnmapInPlace(VAddr addr, u64 size);
    /// Whether the range is bound to the game's own memory (no uploads, tracking or readbacks).
    [[nodiscard]] bool IsInPlace(VAddr addr, u64 size) const;
    /// engine BB_GUEST_IN_PLACE without write tracking: [addr, addr + size) gets data through a path
    /// the GPU side hears of (file reads, the game's resource loaders, DMA): its blocks may then
    /// keep a VRAM copy (any thread).
    void NoteAssetWrite(VAddr addr, u64 size);
    /// engine: the game's GPU memory allocator handed out [addr, addr + size) again (any thread): its
    /// blocks lose the asset mark and are bound in place, since what writes them next may be code
    /// the GPU side does not hear of.
    void NoteFreshRange(VAddr addr, u64 size);
    /// engine, without write tracking: the command processor wrote `data` at addr in decode order.
    /// Where the GPU's data there lives in VRAM (GPU-modified, not in place) the same bytes are
    /// written into it in stream order and true is returned; else the caller invalidates.
    bool UpdateGpuWritten(VAddr addr, std::span<const u8> data);
    /// engine: copies of [addr, addr + size) in VRAM (ShadowCopy) are stale from here on in stream
    /// order: the GPU or the command processor wrote there (GPU side thread).
    void DropShadows(VAddr addr, u64 size);
    /// engine, without write tracking (any thread): the command processor wrote these bytes into the
    /// game's memory outside the command stream (labels, timestamps, occlusion results; through
    /// the backing mapping, which nothing sees). Where VRAM holds a copy of them it gets them too, at
    /// the next binding.
    void NoteLateCommandWrite(VAddr addr, const void* data, u64 size);
    /// engine, without write tracking (any thread): the CPU wrote [addr, addr + size) next to data
    /// the GPU keeps in VRAM. Exactly those bytes are copied into VRAM from the game's memory at the
    /// next binding: no readback of the GPU's data, nothing uploaded over it.
    void NotePreciseUpload(VAddr addr, u64 size);
    /// engine: the CPU wrote [addr, addr + size) where the GPU side asked to hear of it (no write
    /// tracking): counted per block like a write fault, for moving per-frame data in place.
    void NoteCpuWriteRange(VAddr addr, u64 size);
    /// Whether any part of the range is.
    [[nodiscard]] bool IsAnyInPlace(VAddr addr, u64 size) const {
        return GuestInPlace() && size != 0 &&
               in_place_blocks.Overlaps(addr >> block_shift, ((addr + size - 1) >> block_shift) + 1);
    }

private:
    /// B4S §19.7: the stream copies of the current native run (BeginStreamReuse), direct-mapped by range.
    struct StreamReuse {
        VAddr addr = 0;
        u32 size = 0;
        u64 epoch = 0;
        u64 tick = 0;
        u64 offset = 0;
    };
    /// B4S B4S_STREAM_REUSE_SLOTS (docs/research/cpu-per-draw-plan.md): 256 slots and the original slot function by
    /// default; a larger table (a power of two) takes a multiplicative hash of the range.
    std::vector<StreamReuse> stream_reuse_memo = std::vector<StreamReuse>(BbPm4::StreamReuseSlots());
    const u64 stream_reuse_mask = u64(stream_reuse_memo.size()) - 1;
    std::size_t StreamReuseSlot(VAddr addr, u32 size) const noexcept {
        if (stream_reuse_mask == 255) {
            return ((addr >> 4) ^ (addr >> 13) ^ (u64(size) << 3)) % 256;
        }
        return std::size_t(((addr ^ (u64(size) << 44)) * 0x9E3779B97F4A7C15ull) >> 40) & stream_reuse_mask;
    }
    u64 stream_reuse_epoch = 1;
    bool stream_reuse = false;
    u64 stream_reused = 0, stream_reused_bytes = 0, stream_copied_in_runs = 0;
    u64 stream_reuse_evicted = 0; ///< B4S: a live copy of this window replaced in its slot by another range
    u64 stream_reuse_breaks = 0; ///< B4S B4S_PM4_STREAM_REUSE: windows started (stats)

    struct ArenaBinds {
        const Buffer* arena;
        boost::container::small_vector<vk::SparseMemoryBind, 32> binds;
    };

    ArenaBinds* BindsForArena(const Buffer* arena) {
        auto it = std::ranges::find(pending_binds, arena, &ArenaBinds::arena);
        if (it != pending_binds.end()) {
            return std::addressof(*it);
        }
        return &pending_binds.emplace_back(arena);
    }

    const Buffer* GetArena(u64 first_block, u64 last_block);

    /// B4S: without sparse buffers (Mali's stock drivers) the arenas are ordinary buffers over
    /// whole arena pages, their memory bound up front; residency only fills the BDA page table.
    const Buffer* GetDenseArena(u64 first_block, u64 last_block);
    /// B4S B4S_FREE_REPLACED_ARENAS=1: destroys the VkBuffers of replaced arenas the GPU is done with
    /// (retired_dense_arenas). `refresh`: asks the driver for the GPU's tick (a system call) when the oldest is
    /// not done by the tick last known.
    void ReapRetiredDenseArenas(bool refresh);
    /// The BDA page table entries of the blocks in `ranges` point into `arena`.
    void WriteBdaEntries(const Buffer* arena, const IntervalList<>& ranges);
    bool dense_arenas = false;
    /// B4S: the BDA page table at full size (BB_DIRECT_MEMORY_ACCESS=1 or B4S_BDA_TABLE=full): only shaders
    /// with direct memory access read it; without them its entries are not written (docs/research/memory-footprint.md).
    bool bda_table = true;
    /// B4S BB_COPY_INLINE=<bytes> (0: off): guest copies of at most this size run when decoded
    /// (SmallGuestCopy), not queued for the recording thread or the copy threads.
    u64 copy_inline_max = 0;

    /// `in_place`: bind what can be in place even when Garlic (texture data, read once into an
    /// image: a VRAM copy of it would only cost an upload).
    void EnsureResident(const Buffer* arena, u64 first_block, u64 last_block,
                        bool in_place = false);
    /// BB_GUEST_IN_PLACE: binds the blocks of [start, end) that are direct memory in a guest memory
    /// chunk to that memory; the others are added to `rest` (VRAM, as before).
    struct ResidentBind {
        u64 start, end; ///< blocks
        vk::DeviceMemory memory;
        u64 offset;
    };
    void BindInPlace(u64 start, u64 end, std::vector<ResidentBind>& out, IntervalList<>& rest,
                     bool any_type = false);
    /// engine: the housekeeping EnsureResident did before every binding (Process*), once a packet.
    void Maintain();
    u64 packet_epoch = 1, maintained_epoch = 0;
    /// engine: answers of EnsureResident ("all resident") and IsInPlace for block ranges, valid
    /// while resident_ranges and in_place_blocks keep their generation.
    struct ResidencyMemo {
        u64 first = ~0ull, last = 0, generation = 0;
        bool resident = false, in_place = false;
    };
    std::array<ResidencyMemo, 256> residency_memo{};
    static u64 ResidencyGeneration() noexcept {
        return TrackedIntervalList<Backing>::generation + TrackedIntervalList<>::generation;
    }
    void ProcessPendingUnmaps();
    /// engine BB_GUEST_IN_PLACE: a write fault (guest thread). Blocks the CPU keeps writing (faults in
    /// 3 frames of 60) move from VRAM to the game's memory in place: dynamic data, like an upload
    /// heap; static data stays in VRAM, like a default heap.
    void NoteCpuWrite(VAddr address, u64 guest_rip);
    /// GPU side: moves the requested blocks once the submission that may still upload into their
    /// VRAM copy was submitted; the rebind waits for it on the GPU (bind_wait_tick).
    void ProcessDemotions();
    void ProcessPendingAssets();
    void ProcessLateWrites();
    /// BB_FRAME_STATS: GPU-written bindings over 64 KiB, reported every 5 s (where they are bound,
    /// which images lie over them).
    void NoteLargeGpuWrite(VAddr addr, u64 size);
    /// engine BB_GUEST_IN_PLACE on a discrete GPU, BB_SHADOWS=1 (off by default: 85 copies, 20 MB a
    /// frame in Yahar'gul cost more than reading in place, 48 -> 44 FPS): a read-only binding of data the
    /// CPU writes in place is copied once per submission by the GPU into VRAM and bound there, as a
    /// PC game copies an upload heap into a default heap: one sequential copy over PCIe instead of
    /// every shader reading it across the bus.
    std::optional<std::pair<const Buffer*, u64>> ShadowCopy(VAddr addr, u64 size);
    struct Shadow {
        VAddr addr;
        u64 size, offset;
    };
    std::unique_ptr<StreamBuffer> shadow_buffer;
    std::vector<Shadow> shadows; ///< this submission's copies
    u64 shadow_tick = 0;
    /// BB_TRACE_SIZE=bytes (diagnostics): bindings over GPU-written buffers of that size, counted by
    /// the path they take, reported every 5 s.
    void TraceBinding(VAddr addr, u64 size, bool is_written, int kind);
    std::vector<std::pair<VAddr, u64>> traced_ranges;
    std::array<u64, 10> trace_counts{};
    u64 trace_texel = 0, trace_min = ~0ull, trace_max = 0;
    std::chrono::steady_clock::time_point trace_report{};
    struct LargeWrite {
        VAddr addr = 0;
        u64 size = 0, count = 0;
        u64 fresh = 0; ///< ranges handed out again over it in the window
        bool in_place = false;
        std::string images;
    };
    std::unordered_map<u64, LargeWrite> large_writes;
    std::chrono::steady_clock::time_point large_writes_report{};
    /// Without write tracking: [addr, addr + size) is bound for GPU writes (GPU side thread).
    void NoteGpuWrite(VAddr addr, u64 size);
    /// Whether a block may keep a VRAM copy without write tracking: Garlic data only loaders wrote.
    bool VramEligible(u64 block, bool garlic_known = false);
    /// Called as a submission goes out (its tick `submitted`): candidate blocks get VRAM for the next
    /// submission, bound once `submitted` is done on the GPU, filled from the game's memory there.
    /// Called as a submission goes out: blocks partly handed out again whose GPU data is in VRAM get
    /// that data copied back into the game's memory at its end, and are bound in place for the
    /// next submission (once `submitted` is done).
    void QueueCopyBacks(u64 submitted);
    void QueuePromotions(u64 submitted);
    /// Arena residency memory from the 64 MiB blocks: the memory and the byte offset in it.
    std::pair<vk::DeviceMemory, u64> AllocateResidency(u64 bytes);
    /// engine: BbStats::residency_unused_bytes after the free list or the current block changed.
    void NoteResidencyUnused();
    /// engine: idle VRAM blocks (see group_use).
    void NoteUse(VAddr address, u64 size);
    void ProcessIdleBlocks();
    /// A VRAM slot of a block that left it: reused by the next move to VRAM.
    void ReleaseResidencySlot(vk::DeviceMemory memory, u64 offset);
    /// Unbinds a VRAM block of memory the game unmapped (uploaded again if mapped and used).
    void EvictVramBlock(u64 block);
    [[nodiscard]] static u32 VramIdleSeconds();
    /// BB_CHUNK_TEXTURES: texture data read by the GPU straight from the guest memory chunk it is
    /// in (no CPU copy, no VRAM buffer copy), when the range is contiguous there.
    std::optional<std::pair<const Buffer*, u64>> GuestChunkSource(VAddr address, u64 size);

    void DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size);

    bool SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size, bool is_written,
                           bool is_texel_buffer);

    /// B4S, 2026-12-08 (BB_TBR_UPLOAD_ONCE, docs/research/mali-lowend-2026-12-08.md): the arena pages
    /// read-only bindings uploaded in the current decoder window (stream_reuse_epoch), submission and
    /// CPU write epoch, as sorted disjoint [lo, hi) runs. Hot pages (region_manager.h) stay "CPU
    /// modified" after every upload, so each binding of them uploaded them again: a sprite draw's V#
    /// runs from its vertices to the end of the game's per-frame vertex buffer, so a frame uploaded
    /// those pages 10-14 times over, and each upload inside a pass ended it (X7 Pro: 101-127 passes a
    /// frame begun again after a buffer copy). In one window the decoder ran no packet that may write
    /// guest memory, and the game wrote the vertices of a submitted command buffer before it submitted
    /// it (the rule B4S_PM4_STREAM_REUSE already relies on), so the first upload holds for the window.
    /// A CPU write fault (a page not hot that was written again) changes the epoch and empties it.
    struct UploadOnceMemo {
        u64 tick = 0;
        u64 window = 0;
        u64 epoch = 0;
        const Buffer* arena = nullptr;
        boost::container::small_vector<std::pair<VAddr, VAddr>, 16> runs;
        static constexpr std::size_t MaxRuns = 64; ///< past this the memo starts again (still correct)
        /// Calls `gap(lo, hi)` for each part of [lo, hi) no run covers; returns the bytes covered.
        template <typename Gap>
        u64 ForEachGap(VAddr lo, VAddr hi, Gap&& gap) const {
            u64 covered = 0;
            for (const auto& [run_lo, run_hi] : runs) {
                if (run_hi <= lo) {
                    continue;
                }
                if (run_lo >= hi) {
                    break;
                }
                if (run_lo > lo) {
                    gap(lo, run_lo);
                }
                covered += std::min(run_hi, hi) - std::max(run_lo, lo);
                lo = std::max(lo, run_hi);
                if (lo >= hi) {
                    return covered;
                }
            }
            gap(lo, hi);
            return covered;
        }
        void Add(VAddr lo, VAddr hi) {
            if (runs.size() >= MaxRuns) {
                runs.clear();
            }
            auto it = std::lower_bound(runs.begin(), runs.end(), std::pair<VAddr, VAddr>{lo, 0});
            // Merge with the run before it when they touch, then with the runs after it.
            if (it != runs.begin() && std::prev(it)->second >= lo) {
                --it;
                it->second = std::max(it->second, hi);
            } else {
                it = runs.insert(it, {lo, hi});
            }
            auto next = std::next(it);
            while (next != runs.end() && next->first <= it->second) {
                it->second = std::max(it->second, next->second);
                next = runs.erase(next);
            }
        }
    };
    std::array<UploadOnceMemo, 4> upload_once_memos;
    bool upload_once = false;    ///< BB_TBR_UPLOAD_ONCE, read by the constructor
    bool upload_prepass = false; ///< BB_TBR_PREPASS, read by the constructor
    /// B4S BB_TBR_PREPASS: records `copies` (staging `src` -> `arena`) in the open pass's front when
    /// nothing tracked accessed those arena bytes since the last barrier and none is GPU-written.
    bool PrePassUpload(const Buffer* src, const Buffer* arena, std::span<const vk::BufferCopy> copies,
                       VAddr device_addr, u32 size);

    /// engine: batched small copies on the copy threads (BbCopy::QueueCopy).
    static void RunGuestCopy(const BbCopy::Item& item);
    void SmallGuestCopy(const BbCopy::Item& item);

    const Buffer* UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies,
                               size_t total_size_bytes);

    bool SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    // engine: texel buffer ranges known not to alias an image, per image registry generation.
    struct ImageMiss {
        VAddr address = 0;
        u32 size = 0;
        u64 generation = ~0ULL;
    };
    std::array<ImageMiss, 256> image_miss_cache{};
    Vulkan::Runtime& runtime;
    Vulkan::StagingBufferPool& staging_pool;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    TextureCache& texture_cache;
    std::unique_ptr<MemoryTracker> memory_tracker;

    StreamBuffer stream_buffer;
    Buffer gds_buffer;
    RangeSet gpu_modified_ranges;

    std::unique_ptr<FaultManager> fault_manager;
    std::unique_ptr<Buffer> bda_pagetable_buffer;

    std::vector<const Buffer*> address_space; ///< per arena page (B4S: dense arenas use smaller ones)
    u64 arena_page_bits{MAX_ARENA_PAGE_BITS};
    u64 arena_page_size{u64{1} << MAX_ARENA_PAGE_BITS};
    u64 num_arena_pages{u64{1} << (ADDRESS_SPACE_BITS - MAX_ARENA_PAGE_BITS)};
    std::deque<Buffer> arenas;
    /// B4S, 2026-12-07 (B4S_FREE_REPLACED_ARENAS=1, docs/research/memory-adaptive.md): the arenas GetDenseArena
    /// replaced, oldest first. Their Buffers stay in `arenas` (a pointer to one stays valid and is never handed out
    /// again); only the VkBuffer and its memory go.
    struct RetiredDenseArena {
        const Buffer* arena;
        u64 packet; ///< packet_epoch when it was replaced
        u64 tick;   ///< destroyed once the GPU has finished this tick (0: not known yet)
    };
    std::deque<RetiredDenseArena> retired_dense_arenas;
    std::vector<ArenaBinds> pending_binds;
    std::mutex preupload_mutex;               ///< the map hooks come from guest threads
    std::map<VAddr, VAddr> preupload_ranges; ///< start -> end of pre-uploaded guest memory
    VAddr preupload_cursor = 0;
    u64 preupload_first_bytes = 0, preupload_again_bytes = 0; ///< BB_FRAME_STATS report
    Vulkan::Semaphore memory_semaphore;

    struct Backing : public Interval {
        vk::DeviceMemory memory;
        u64 offset; ///< in blocks, like start and end (SubRange, CanMergeWith)
        constexpr bool CanMergeWith(const Backing& other) const noexcept {
            return memory == other.memory && offset + (end - start) == other.offset;
        }
        constexpr Backing SubRange(u64 a, u64 b) const noexcept {
            return {{a, b}, memory, offset + (a - start)};
        }
    };
    TrackedIntervalList<Backing> resident_ranges;
    /// engine BB_GUEST_IN_PLACE: blocks bound to the game's own memory, and guest unmaps to apply.
    TrackedIntervalList<> in_place_blocks;
    std::mutex pending_unmaps_mutex;
    std::vector<std::pair<VAddr, u64>> pending_unmaps;
    std::atomic<bool> unmaps_pending{false};
    std::mutex dynamic_mutex;
    std::unordered_map<u64, std::pair<u32, u32>> cpu_write_frames; ///< block -> last frame, frames
    std::unordered_map<u64, std::pair<u32, u32>> gpu_write_frames; ///< written range -> last frame, frames
    std::vector<u64> demote_requests;
    std::atomic<bool> demotes_requested{false};
    struct Demotion {
        u64 block;
        u64 tick;         ///< requested at
        bool cpu_written; ///< written by the CPU often: in place from now on (else: handed out again)
        bool idle = false;  ///< bbport: not bound for BB_VRAM_IDLE_SECONDS (ProcessIdleBlocks)
        bool force = false; ///< bbport: its chunk is emptied, idle or not (back once bound)
    };
    std::vector<Demotion> demotions_waiting;
    IntervalList<> dynamic_blocks;                     ///< bound in place even when Garlic
    /// Bytes last written through a path the GPU side hears of (file reads, the game's resource
    /// loaders, DMA) and not handed out again by the game's GPU memory allocator since. Only blocks
    /// made of such bytes keep a VRAM copy: anything else in a block may be written by code we do
    /// not hear of.
    IntervalList<> asset_bytes;
    IntervalList<> promote_candidates; ///< in-place blocks that may get a VRAM copy again
    IntervalList<> copy_back_blocks;   ///< VRAM blocks with GPU data, handed out again in part
    IntervalList<> gpu_written_bytes;  ///< bound for GPU writes since handed out (known data too)
    u64 promoted_bytes = 0;
    /// VRAM slots of blocks that left VRAM, for the next blocks moved there (in their chunks).
    u64 free_slot_count = 0;
    std::mutex pending_assets_mutex;
    struct PendingRange {
        VAddr addr;
        u64 size;
        bool fresh; ///< handed out again by the game's GPU memory allocator (else: an asset)
    };
    std::vector<PendingRange> pending_assets;
    std::atomic<bool> assets_pending{false};
    std::mutex late_writes_mutex;
    std::vector<std::pair<VAddr, std::vector<u8>>> late_writes;
    std::vector<std::pair<VAddr, u64>> precise_uploads;
    std::atomic<bool> late_writes_pending{false};
    u64 bind_wait_tick = 0;                            ///< the next arena binds wait for it
    std::array<std::unique_ptr<Buffer>, 256> chunk_buffers{}; ///< per guest memory chunk (Chunk::index)

    u32 arena_memory_type_index{};
    vk::DeviceMemory residency_memory{}; ///< bbport: the 64 MiB block arena residency comes from
    u64 residency_size = 0, residency_used = 0;
    std::future<vk::DeviceMemory> spare_residency; ///< the next block, allocated in the background
    /// engine: VRAM blocks no longer needed. Per 2 MiB of guest addresses, the second
    /// (BbStats::coarse_second) it was last bound: blocks in VRAM unused for BB_VRAM_IDLE_SECONDS
    /// (60, 0: never) go back to the game's memory, and residency chunks left without blocks
    /// go back to the driver (ProcessIdleBlocks). Blocks of unmapped memory leave VRAM too.
    static constexpr u64 USE_GROUP_BITS = 21;
    std::vector<u32> group_use;
    /// Groups with blocks moved in place for idleness, and those blocks: bound again, they get a
    /// VRAM copy again (QueuePromotions). Else the GPU kept reading them over PCIe (FPS 90 -> 55).
    std::vector<u8> group_demoted;
    IntervalList<> idle_demoted;
    struct ResidencyChunk {
        u64 size;
        u64 used;         ///< bytes handed out and not returned
        u32 empty_second; ///< when `used` dropped to 0
        u64 empty_tick;   ///< the submission then being recorded (it carries the rebinds)
        std::vector<u64> free_offsets; ///< slots of blocks that left (byte offsets)
        u32 evacuated_second = 0;      ///< when its blocks were last sent away (ProcessIdleBlocks)
    };
    std::unordered_map<VkDeviceMemory, ResidencyChunk> residency_chunks;
    /// B4S, 2026-12-08 (docs/research/flicker-stale-frame-2026-12-08.md): blocks EvictVramBlock took out of VRAM
    /// without unbinding them (block -> the arena and the chunk memory its range there still maps). The block's next
    /// bind in that arena (EnsureResident) replaces the mapping; a chunk that goes back to the driver unbinds the
    /// ones still mapping it first (ProcessIdleBlocks), so the driver can release its memory.
    struct StaleBinding {
        const Buffer* arena;
        VkDeviceMemory memory;
    };
    std::unordered_map<u64, StaleBinding> stale_bindings;
    u32 idle_scan_second = 0;
    u32 last_evacuation = 0; ///< ProcessIdleBlocks: when a chunk was last emptied
    u32 block_size{};
    u32 block_shift{};
    u32 blocks_per_arena_page{};
    u32 blocks_per_arena_page_shift{};
};

} // namespace VideoCore
