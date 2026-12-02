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
//                     barriers (diagnostics only).

#pragma once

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

inline void Count(std::atomic<u64>& counter, u64 n = 1) {
    if (Stats()) {
        counter.fetch_add(n, std::memory_order_relaxed);
    }
}

} // namespace Vulkan::Tbr
