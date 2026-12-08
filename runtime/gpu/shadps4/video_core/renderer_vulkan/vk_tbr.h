// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-02: render pass options for tiled GPUs (Adreno). Each is off unless its variable is 1;
// off, the commands recorded are the same as before. docs/research/adreno-tbr-audit.md, "Implemented".
//   BB_TBR_MERGE=1    a pass begun with a clear goes on for the next draws with the same attachments
//                     (they used to end it and begin it again with LOAD: a store and a load of every
//                     attachment); MaybeSplit cuts passes of 1 Mpx or more only after 8x the length.
//   BB_TBR_STORE=1    VK_ATTACHMENT_STORE_OP_NONE for a depth or stencil aspect whose layout is read-only
//                     (nothing in the pass can write it; it keeps its contents without a store).
//   BB_TBR_BARRIER=1  no image barrier between reads in one layout once the reads are visible (a
//                     read-only depth attachment that is also sampled: one barrier, not one per draw).
//   BB_TBR_STATS=1    every 5 s: render passes per frame, why passes were begun again, load/store ops,
//                     barriers, which bindings' uploads ended passes (diagnostics only).
//   BB_TBR_HOIST=1    a draw's vertex stream whose guest memory the CPU has written (the game's per-frame
//                     vertex buffers) is bound from only the bytes its vertex indices can reach: copied
//                     into the stream ring when small (a host copy: no vkCmdCopyBuffer, no barrier, so
//                     the render pass goes on), otherwise synchronized for that part alone. A V# of the
//                     dynamic vertex buffer reaches to its end, and every draw uploaded that whole rest.
//   BB_TBR_DEPTHRW=1  a draw that does not write depth keeps the writable depth view and layout when it does
//                     not sample the depth image (its writes are off in the dynamic state): toggling depth
//                     writes no longer changes the view and layout, so it no longer begins a new pass.
//   BB_TBR_CLEARATT=1 a clear of the open pass's attachments is vkCmdClearAttachments inside the pass
//                     instead of ending it and beginning it again with LOAD_OP_CLEAR; the draws after it
//                     continue the pass.
//   BB_TBR_DISCARD=1  (2026-12-06) a depth/stencil aspect whose stored contents were dead (cleared before
//                     anything read them) in 60 frames in a row is stored DONT_CARE (vk_tbr_discard.h).
//   BB_TBR_UPLOAD_ONCE=1 (2026-12-08) pages a draw's binding uploaded into the arena are not uploaded again
//                     for the later draws of the same decoder window (B4S_PM4_STREAM_REUSE's window, same
//                     submission, no CPU write fault since). The game's per-frame vertex buffer is "hot" (always
//                     counted as CPU-written): each sprite draw's V# runs to its end, so every draw uploaded the
//                     same pages again, and each upload ended the render pass (docs/research/mali-lowend-2026-12-08.md).
//   BB_TBR_PREPASS=1  (2026-12-08) an upload that a draw needs while its render pass is open is recorded in front
//                     of that pass's begin (with one barrier) instead of ending the pass, while the pass is still
//                     in the decoder window it began in and the recording thread has not reached its begin.

#pragma once

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "common/types.h"

namespace Vulkan::Tbr {

namespace Detail {
inline bool Flag(const char* name, const char* what) {
    const char* env = std::getenv(name);
    const bool on = env && env[0] == '1';
    if (on) {
        std::printf("GPU: %s=1: %s\n", name, what);
    }
    return on;
}
} // namespace Detail

inline bool MergeClears() {
    static const bool on = Detail::Flag(
        "BB_TBR_MERGE", "a render pass begun with a clear continues for the draws after the clear");
    return on;
}

inline bool StoreNone() {
    static const bool on = Detail::Flag(
        "BB_TBR_STORE", "read-only depth/stencil attachments are not stored (STORE_OP_NONE)");
    return on;
}

inline bool ElideBarriers() {
    static const bool on = Detail::Flag(
        "BB_TBR_BARRIER", "no image barriers between reads of one layout once they are visible");
    return on;
}

inline bool Stats() {
    static const bool on = Detail::Flag("BB_TBR_STATS", "render pass statistics every 5 s");
    return on;
}

inline bool DepthWritable() {
    static const bool on = Detail::Flag(
        "BB_TBR_DEPTHRW", "depth attachments keep the writable view and layout unless sampled");
    return on;
}

inline bool ClearAttachments() {
    static const bool on = Detail::Flag(
        "BB_TBR_CLEARATT", "clears of the open pass's attachments are recorded inside the pass");
    return on;
}

/// B4S 2026-12-06 (vk_tbr_discard.h): depth/stencil stores learned to be dead are DONT_CARE.
inline bool Discard() {
    static const bool on = Detail::Flag(
        "BB_TBR_DISCARD", "depth/stencil stores nothing read in the last 60 frames are DONT_CARE "
                          "(learned per pass; a read after one blocks that pass)");
    return on;
}

inline bool Hoist() {
    static const bool on = Detail::Flag(
        "BB_TBR_HOIST", "CPU-written vertex streams bound from the bytes the draw reads (no "
                        "upload inside the render pass)");
    return on;
}

/// B4S, 2026-12-08: see the list at the top. Read once by their users' constructors.
inline bool UploadOnce() {
    static const bool on = Detail::Flag(
        "BB_TBR_UPLOAD_ONCE", "pages uploaded for a draw are not uploaded again in the same decoder "
                              "window (the per-frame vertex buffer once, not once per draw)");
    return on;
}

inline bool PrePass() {
    static const bool on = Detail::Flag(
        "BB_TBR_PREPASS", "uploads needed inside an open render pass are recorded before its begin "
                          "(the pass goes on)");
    return on;
}

/// What the buffer being obtained is for (BB_TBR_STATS: which uploads end render passes). Set by
/// the GPU command thread around its ObtainBuffer calls.
enum class Upload : u8 { Other, Vertex, Index, Shader, Indirect, Count };
inline constexpr const char* UploadNames[] = {"other", "vertex", "index", "shader buffers",
                                              "indirect args"};
inline std::atomic<u8> upload_origin{0};
struct UploadScope {
    explicit UploadScope(Upload what) {
        upload_origin.store(u8(what), std::memory_order_relaxed);
    }
    ~UploadScope() {
        upload_origin.store(0, std::memory_order_relaxed);
    }
};

/// Why a render pass ended (BB_TBR_STATS): the reason of the end before a pass that begins again
/// with the same attachments says what split it.
enum class PassEnd : u8 {
    Other,        ///< an EndRendering() without a reason (the caller is noted)
    TargetChange, ///< BeginRendering with other attachments
    ClearInPass,  ///< BeginRendering with the same attachments and a clear
    ImageBarrier, ///< Runtime::FlushBarriers with image barriers (layout or access change)
    BufferBarrier,///< Runtime::FlushBarriers with only the memory barrier (a buffer hazard)
    BufferCopy,   ///< CopyBuffer (uploads from staging, GPU copies), CopyFromGuestChunk
    BufferWrite,  ///< UpdateBuffer, InlineData, FillBuffer
    ImageUpload,  ///< UploadImage, DownloadImage
    ImageCopy,    ///< image copies, resolves, MSAA backing swaps
    ImageClear,   ///< Runtime::ClearImage (fast clear elimination, compute clears)
    Cut,          ///< MaybeSplit, direct segments
    Profiler,     ///< BB_GPU_PROFILE timestamps
    Submit,       ///< a submission
    Count,
};

inline constexpr const char* PassEndNames[] = {
    "other",        "target change", "clear in pass", "image barrier", "buffer barrier",
    "buffer copy",  "buffer write",  "image upload",  "image copy",    "image clear",
    "cut",          "profiler",      "submit",
};
static_assert(sizeof(PassEndNames) / sizeof(PassEndNames[0]) == u32(PassEnd::Count));

/// Counters of the code outside the scheduler (relaxed; read for the 5 s report).
inline std::atomic<u64> barriers{0};          ///< FlushBarriers that recorded a barrier
inline std::atomic<u64> image_barriers{0};    ///< image barriers in them
inline std::atomic<u64> elided_barriers{0};   ///< image barriers BB_TBR_BARRIER left out
inline std::atomic<u64> widened_barriers{0};  ///< barriers it widened to earlier reads
inline std::atomic<u64> feedback_draws{0};    ///< draws sampling their own color attachment
inline std::atomic<u64> image_clears{0};      ///< Runtime::ClearImage (could be a load op)
/// Buffer copies/updates recorded while a render pass was open (they end it), by Upload kind.
inline std::array<std::atomic<u64>, u32(Upload::Count)> pass_uploads{};
/// BB_TBR_HOIST: vertex streams bound from their reachable bytes: copied into the stream ring, or
/// synchronized in the arena for that part alone; and the bytes the old path would have synced.
inline std::atomic<u64> streams_ring{0}, streams_arena{0}, streams_skipped_bytes{0};
/// New passes on the same images as the open one, without a clear (a depth-write or stencil toggle
/// changes the depth view and layout); clears recorded inside the pass (BB_TBR_CLEARATT).
inline std::atomic<u64> image_flips{0}, clears_in_pass{0};
/// B4S, 2026-12-08: BB_TBR_UPLOAD_ONCE's syncs that found every page already uploaded in the window,
/// and the bytes it left out; BB_TBR_PREPASS's uploads moved in front of their pass (and bytes), and
/// those it could not move: the pass's front already recorded or another window ("sealed"), an earlier
/// access of the range in the barrier tracker or GPU-written data ("hazard").
inline std::atomic<u64> once_skipped{0}, once_skipped_bytes{0};
inline std::atomic<u64> prepass_moved{0}, prepass_moved_bytes{0}, prepass_sealed{0},
    prepass_hazard{0};

/// Image barriers that ended an open render pass, by the strongest kind in the flush: after a
/// write (a real hazard), a layout change between reads, a part of an image (per mip/layer
/// tracking), reads in one layout (what BB_TBR_BARRIER leaves out). Most frequent (kind, old
/// layout, new layout): key (kind + 1) << 60 | old << 30 | new (Vulkan layouts are below 2^30).
enum class BarrierKind : u8 { AfterWrite, Layout, Partial, Reads, Count };
inline constexpr const char* BarrierKindNames[] = {"after a write", "layout change",
                                                   "part of an image", "reads in one layout"};
inline std::array<std::atomic<u64>, u32(BarrierKind::Count)> pass_barriers{};
inline std::array<std::atomic<u64>, 16> barrier_pair_keys{}, barrier_pair_counts{};

inline void NoteBarrierPair(u64 key) {
    for (u32 i = 0; i < barrier_pair_keys.size(); ++i) {
        u64 k = barrier_pair_keys[i].load(std::memory_order_relaxed);
        if (k == 0 && barrier_pair_keys[i].compare_exchange_strong(k, key, std::memory_order_relaxed)) {
            k = key;
        }
        if (k == key) {
            barrier_pair_counts[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

/// Stats() read once by the Scheduler's constructor: a plain bool for the per-copy and per-draw
/// counters (a function-local static's guard is a load-acquire on every call).
inline bool stats_on = false;

inline void Count(std::atomic<u64>& counter, u64 n = 1) {
    if (stats_on) {
        counter.fetch_add(n, std::memory_order_relaxed);
    }
}

/// Guest memory copies (BufferCache::SmallGuestCopy: the copy threads' by default, or the recording
/// thread's host copies with toggle 524288) by the binding being resolved, count and bytes; those into
/// the stream ring, and of them BB_TBR_HOIST's vertex parts (ObtainReadPart).
inline std::array<std::atomic<u64>, u32(Upload::Count)> guest_copies{}, guest_copy_bytes{};
inline std::atomic<u64> ring_copies{0}, ring_copy_bytes{0}, part_copies{0}, part_copy_bytes{0};
/// BB_COPY_INLINE: the copies taken when decoded.
inline std::atomic<u64> inline_copies{0}, inline_copy_bytes{0};

inline void NoteGuestCopy(u64 size, bool into_ring, bool inlined) {
    if (stats_on) {
        if (inlined) {
            inline_copies.fetch_add(1, std::memory_order_relaxed);
            inline_copy_bytes.fetch_add(size, std::memory_order_relaxed);
        }
        const u8 origin = upload_origin.load(std::memory_order_relaxed);
        const u32 i = origin < u32(Upload::Count) ? origin : 0;
        guest_copies[i].fetch_add(1, std::memory_order_relaxed);
        guest_copy_bytes[i].fetch_add(size, std::memory_order_relaxed);
        if (into_ring) {
            ring_copies.fetch_add(1, std::memory_order_relaxed);
            ring_copy_bytes.fetch_add(size, std::memory_order_relaxed);
        }
    }
}

/// A buffer copy or update about to end the open render pass (`rendering`), by upload kind.
inline void NotePassUpload(bool rendering) {
    if (rendering && stats_on) {
        const u8 origin = upload_origin.load(std::memory_order_relaxed);
        pass_uploads[origin < u32(Upload::Count) ? origin : 0].fetch_add(1,
                                                                        std::memory_order_relaxed);
    }
}

} // namespace Vulkan::Tbr
