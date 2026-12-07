// SPDX-License-Identifier: GPL-2.0-or-later
// B4S: switches of the GPU command thread's CPU path (PM4 decode and per-draw binding), see
// docs/research/pm4-cpu-path.md. Each is read once from the environment; a switch that is on
// prints one line at startup (Log(), called from the Rasterizer's constructor).
//
//   BB_PM4_TLS_GATE=0      thread_local flags read on every access again (default: skipped while
//                          no thread ever set them; each read is a TLSDESC resolver call in the
//                          dlopen'ed libmain on Android)
//   BB_PM4_SPIN_LOCK=0     host copy source table under std::mutex again (default: a spin lock
//                          with inline LSE atomics; libc's mutex uses outline atomics)
//   BB_PM4_REGION_CACHE=0  one cached guest mapping per thread again (default: four)
//   BB_PM4_FASTPATH=0      redundant per-draw work back (default: removed; a FetchShaderData
//                          copy per draw, diagnostics' arguments evaluated with tracing off,
//                          a sampler lookup per binding, an LRU touch call per image lookup,
//                          a clock read per draw)
//   BB_PM4_STREAM_UNTRACKED=0  stream buffer reads tracked for barriers again (default: not;
//                          host-written ring ranges no GPU command writes)
//   BB_DECODE_COPIES=1     guest memory snapshots (constant/index/small staging copies) taken on
//                          the GPU command thread when the draw is decoded instead of on the
//                          Vulkan recording thread: an end-of-pipe label no longer waits for the
//                          recording thread (default off: changes ordering)
//   BB_DECODE_COPIES_MAX=B with BB_DECODE_COPIES: larger copies go to the copy threads (default
//                          65536)
//   BB_DECODE_COPIES_LAG=N with BB_DECODE_COPIES: the command thread runs at most N submissions
//                          ahead of the recording thread (default 1)
// B4S, 2026-12-06 (agent DECODE, docs/research/gpu-thread-cost.md; all default off):
//   B4S_PM4_STREAM_REUSE=1 the stream copy (constants, small index/vertex ranges) a direct draw made is
//                          bound again by later direct draws of the same submission while only register,
//                          NOP and draw packets came between (the nDraw stage 2 rule of design doc §19.7 on
//                          the PM4 path); any other packet, a GPU write and a new command buffer start over
//   B4S_PM4_PREP_EARLY=1   draw preparation as with B4S_NDRAW_NATIVE=mesh (design doc §20.1, §21.2) on the
//                          PM4 path: buffers taken once their scan starts, adaptive lanes, workers skip draws
//                          the GPU thread passed, helpers on the slowest cores (B4S_NDRAW_PREP_CORES=any:
//                          anywhere; B4S_NDRAW_PREP_LANES as there), the key hash taken from the worker
// B4S, 2026-12-07 (agent CPUDRAW, docs/research/cpu-per-draw-plan.md):
//   B4S_STREAM_REUSE_SLOTS=N  slots of the stream-reuse memo (B4S_PM4_STREAM_REUSE, =mesh runs): a power of two,
//                          256 (default: the original direct-mapped table and its slot function) to 8192. A window
//                          copies ~220 distinct ranges, and two ranges in one slot push each other out: the later
//                          binding of the first copies it again. The "PM4 draws" line counts those ("lost to
//                          another range"). Same rule, same copies when no slot is shared: only the hit rate moves.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace BbPm4 {

namespace Detail {
inline bool Read(const char* name, bool default_on) {
    const char* env = std::getenv(name);
    if (env && env[0]) {
        return env[0] != '0';
    }
    return default_on;
}
} // namespace Detail

inline bool TlsGate() {
    static const bool on = Detail::Read("BB_PM4_TLS_GATE", true);
    return on;
}
inline bool SpinLock() {
    static const bool on = Detail::Read("BB_PM4_SPIN_LOCK", true);
    return on;
}
inline bool RegionCache4() {
    static const bool on = Detail::Read("BB_PM4_REGION_CACHE", true);
    return on;
}
inline bool FastPath() {
    static const bool on = Detail::Read("BB_PM4_FASTPATH", true);
    return on;
}
inline bool StreamUntracked() {
    static const bool on = Detail::Read("BB_PM4_STREAM_UNTRACKED", true);
    return on;
}
inline bool DecodeCopies() {
    static const bool on = Detail::Read("BB_DECODE_COPIES", false);
    return on;
}
/// BB_DECODE_COPIES_MAX (bytes, default 64 KiB): larger snapshot copies (upload staging) go to
/// the copy threads instead of running on the GPU command thread.
inline unsigned long long DecodeCopiesMax() {
    static const unsigned long long max = [] {
        const char* env = std::getenv("BB_DECODE_COPIES_MAX");
        return env && env[0] ? std::strtoull(env, nullptr, 10) : 64ull * 1024;
    }();
    return max;
}
inline unsigned DecodeCopiesLag() {
    static const unsigned lag = [] {
        const char* env = std::getenv("BB_DECODE_COPIES_LAG");
        const long value = env && env[0] ? std::strtol(env, nullptr, 10) : 1;
        return value < 0 ? 0u : value > 8 ? 8u : static_cast<unsigned>(value);
    }();
    return lag;
}
/// B4S B4S_PM4_STREAM_REUSE=1 (default off; docs/research/gpu-thread-cost.md).
inline bool StreamReuse() {
    static const bool on = Detail::Read("B4S_PM4_STREAM_REUSE", false);
    return on;
}
/// B4S B4S_PM4_PREP_EARLY=1 (default off; docs/research/gpu-thread-cost.md).
inline bool PrepEarly() {
    static const bool on = Detail::Read("B4S_PM4_PREP_EARLY", false);
    return on;
}

/// B4S B4S_STREAM_REUSE_SLOTS (default 256; docs/research/cpu-per-draw-plan.md): a power of two in [256, 8192].
inline unsigned StreamReuseSlots() {
    static const unsigned slots = [] {
        const char* env = std::getenv("B4S_STREAM_REUSE_SLOTS");
        const unsigned long asked = env && env[0] ? std::strtoul(env, nullptr, 10) : 256ul;
        unsigned value = 256;
        while (value < asked && value < 8192) {
            value <<= 1;
        }
        return value;
    }();
    return slots;
}

/// One line per switch that is on (once).
inline void Log() {
    static const bool logged = [] {
        if (TlsGate()) {
            std::printf("GPU: thread_local reads skipped while unused (BB_PM4_TLS_GATE)\n");
        }
        if (SpinLock()) {
            std::printf("GPU: host copy source table under a spin lock (BB_PM4_SPIN_LOCK)\n");
        }
        if (RegionCache4()) {
            std::printf("GPU: four cached guest mappings per thread (BB_PM4_REGION_CACHE)\n");
        }
        if (FastPath()) {
            std::printf("GPU: per-draw redundant work removed (BB_PM4_FASTPATH)\n");
        }
        if (StreamUntracked()) {
            std::printf("GPU: stream buffer reads left out of barrier tracking "
                        "(BB_PM4_STREAM_UNTRACKED)\n");
        }
        if (DecodeCopies()) {
            std::printf("GPU: guest memory snapshots up to %llu bytes taken when draws are "
                        "decoded (larger: copy threads), at most %u submission(s) ahead of the "
                        "recording thread (BB_DECODE_COPIES, BB_DECODE_COPIES_MAX, "
                        "BB_DECODE_COPIES_LAG)\n",
                        DecodeCopiesMax(), DecodeCopiesLag());
        }
        if (StreamReuse()) {
            std::printf("GPU: stream copies reused by later direct draws while only registers, NOPs "
                        "and draws come between (B4S_PM4_STREAM_REUSE)\n");
        }
        if (PrepEarly()) {
            std::printf("GPU: draw preparation reaches the PM4 draws early (B4S_PM4_PREP_EARLY)\n");
        }
        if (StreamReuseSlots() != 256) {
            std::printf("GPU: the stream-reuse memo has %u slots (B4S_STREAM_REUSE_SLOTS; default 256)\n",
                        StreamReuseSlots());
        }
        std::fflush(stdout);
        return true;
    }();
    (void)logged;
}

/// BB_PM4_SPIN_LOCK: a lock held for a few stores, nearly always by one thread. Uncontended it is
/// an inline LSE swap (acquire) and a release store: bionic's pthread_mutex goes through libc's
/// out-of-line atomics (__aarch64_cas2_acq, __aarch64_swp2_rel). Contended it spins, then yields.
/// `spin` false: a std::mutex (the old behaviour). Tested by tools/bench/pm4_fast_test.cpp.
class SpinMutex {
public:
    explicit SpinMutex(bool spin_ = SpinLock()) : spin{spin_} {}

    void lock() noexcept {
        if (!spin) {
            mutex.lock();
            return;
        }
        while (flag.exchange(true, std::memory_order_acquire)) {
            for (unsigned spins = 0; flag.load(std::memory_order_relaxed); ++spins) {
                if (spins >= 128) {
                    std::this_thread::yield();
                }
            }
        }
    }
    void unlock() noexcept {
        if (!spin) {
            mutex.unlock();
            return;
        }
        flag.store(false, std::memory_order_release);
    }

private:
    const bool spin;
    std::atomic<bool> flag{false};
    std::mutex mutex;
};

/// BB_PM4_REGION_CACHE: mapped guest regions of one mapping-table generation, `Ways` at most,
/// replaced round robin (shim/bbgpu.cpp CachedMapped, per thread). A lookup at another generation
/// empties it first. `ways` (<= Ways) is the number in use (1: the old single-entry cache).
/// Tested by tools/bench/pm4_fast_test.cpp.
template <unsigned Ways>
struct RegionWays {
    // Constant-initialized (a thread_local of it needs no init guard): the odd generation matches
    // no lookup, which empties the entries (Clear) before any is read.
    std::uint64_t generation = 1; // odd: no valid generation (the table is being changed)
    std::uintptr_t start[Ways]{};
    std::uintptr_t end[Ways]{};
    unsigned next = 0;

    void Clear() {
        for (unsigned i = 0; i < Ways; ++i) {
            start[i] = UINTPTR_MAX; // empty: contains nothing
            end[i] = 0;
        }
    }
    /// Whether [address, address + size) lies in a cached region of generation `gen`.
    bool Contains(std::uint64_t gen, std::uintptr_t address, std::uint64_t size, unsigned ways) {
        if (generation != gen) {
            generation = gen;
            Clear();
            return false;
        }
        for (unsigned i = 0; i < ways; ++i) {
            if (address >= start[i] && address + size <= end[i]) {
                return true;
            }
        }
        return false;
    }
    /// Remembers [from, to) (looked up at the generation of the last Contains call).
    void Insert(std::uintptr_t from, std::uintptr_t to, unsigned ways) {
        const unsigned way = next++ % ways;
        start[way] = from;
        end[way] = to;
    }
};

} // namespace BbPm4
