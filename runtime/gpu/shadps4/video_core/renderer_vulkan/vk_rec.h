// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-02 (agent GPU): the Vulkan recording thread's own cost. Each option is off unless its
// variable is 1; off, the commands and the copy protocol are the same as before.
//   BB_REC_NOTIFY=1  guest copies on the recording thread publish their completion with a release store;
//                    the check for a waiting GPU command thread (a seq_cst fence, then wake_at) runs once
//                    per ordered chunk and before any other ordered task, instead of a seq_cst store and
//                    load per copy (each drained the copy's write-combined staging stores).
//   BB_REC_DEDUP=1   vkCmdSetVertexInputEXT is not recorded when the vertex input equals the one recorded
//                    last in the same command buffer (DynamicState epoch); the graphics pipeline bind is
//                    also keyed on that epoch (a pass recorded in between, e.g. scene resampling, binds
//                    its own pipeline).
//   BB_REC_COPYFENCE=1 (with BB_REC_NOTIFY) a copy publishes its completion after a load fence (dmb ishld)
//                    with a plain store instead of a store-release: the waiting thread needs the copy's
//                    reads of guest memory done (the guest may rewrite it after the label), not its stores
//                    into the staging ring (the submission, later on the same thread, makes those
//                    visible to the GPU). A store-release waits for the copy's write-combined stores
//                    to drain (inferred: ~1 us per copy on the X6 recording thread).
// Counters for the "Submit:" line (BB_FRAME_STATS=1).

#pragma once

#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "bbport_pm4_fast.h"
#include "common/types.h"

namespace Vulkan::Rec {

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

// B4S, 2026-12-07: BatchNotify (every guest copy) and Dedup (every draw) answer from a plain byte once known
// (BbPm4::Detail::KnownFlag): a function-local static's guard is a load-acquire on every call. The statics inside
// still decide once, and print their line once.
inline bool BatchNotify() {
    static constinit std::atomic<signed char> known{-1};
    return BbPm4::Detail::KnownFlag(known, [] {
        static const bool on = Detail::Flag(
            "BB_REC_NOTIFY", "guest copies announce their completion once per ordered chunk");
        return on;
    });
}

inline bool Dedup() {
    static constinit std::atomic<signed char> known{-1};
    return BbPm4::Detail::KnownFlag(known, [] {
        static const bool on = Detail::Flag(
            "BB_REC_DEDUP", "unchanged vertex input is not recorded again in a command buffer");
        return on;
    });
}

inline bool CopyFence() {
    static const bool on = Detail::Flag(
        "BB_REC_COPYFENCE",
        "guest copies publish their completion after a load fence, not with a store-release");
    return on;
}
/// CopyFence() read once by the Scheduler's constructor: a plain bool for the per-copy path (a
/// function-local static's guard is a load-acquire on every call).
inline bool copy_fence = false;

/// Recorded and skipped vkCmdSetVertexInputEXT calls (BB_FRAME_STATS).
inline std::atomic<u64> vertex_inputs{0}, vertex_inputs_skipped{0};

} // namespace Vulkan::Rec
