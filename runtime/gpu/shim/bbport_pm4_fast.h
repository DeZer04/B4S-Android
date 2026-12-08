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
// B4S, 2026-12-07 (agent TLSCLEAN):
//   B4S_TLS_SLOTS=1        per-thread caches of the GPU threads (guest mapping regions, residency and sync memos,
//                          the pipeline and descriptor set bound last) in ThreadSlots below, found by the thread
//                          pointer, instead of thread_locals (a thread_local read is a TLSDESC resolver call in the
//                          dlopen'ed libmain). Default off since dev40 (TlsSlots): the thread_locals, as in dev38.
//   The switches here are kept in plain bytes once read (Detail::Known), no longer in function-local statics:
//   those cost a load-acquire of their guard on every call (~40-50 a draw with BbSections::Enabled).
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>

namespace BbPm4 {

namespace Detail {
inline bool Read(const char* name, bool default_on) {
    const char* env = std::getenv(name);
    if (env && env[0]) {
        return env[0] != '0';
    }
    return default_on;
}

/// B4S, 2026-12-07: a value computed once (from the environment), kept in `known` (constant-initialized to
/// `unknown`, so reading it needs no guard). A function-local static's guard is a load-acquire on every call, and
/// such loads wait for the write-combined staging stores before them (gpu/shim/bbgpu.cpp, B4S_FAST_COPY).
/// Relaxed: `compute` gives every thread the same value (a function-local static inside it where it has side
/// effects, such as a printed line, so they still happen once). A value equal to `unknown` is computed again.
template <typename T, typename F>
[[gnu::noinline, gnu::cold]] T Remember(std::atomic<T>& known, F compute) {
    const T value = compute();
    known.store(value, std::memory_order_relaxed);
    return value;
}
template <typename T, typename F>
inline T Known(std::atomic<T>& known, std::type_identity_t<T> unknown, F compute) {
    const T value = known.load(std::memory_order_relaxed);
    return value != unknown ? value : Remember(known, compute);
}
/// A switch (-1: not read yet).
template <typename F>
inline bool KnownFlag(std::atomic<signed char>& known, F compute) {
    return Known<signed char>(known, -1, [&] { return static_cast<signed char>(compute() ? 1 : 0); }) != 0;
}
} // namespace Detail

inline bool TlsGate() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("BB_PM4_TLS_GATE", true); });
}
inline bool SpinLock() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("BB_PM4_SPIN_LOCK", true); });
}
inline bool RegionCache4() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("BB_PM4_REGION_CACHE", true); });
}
inline bool FastPath() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("BB_PM4_FASTPATH", true); });
}
inline bool StreamUntracked() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("BB_PM4_STREAM_UNTRACKED", true); });
}
inline bool DecodeCopies() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("BB_DECODE_COPIES", false); });
}
/// BB_DECODE_COPIES_MAX (bytes, default 64 KiB): larger snapshot copies (upload staging) go to
/// the copy threads instead of running on the GPU command thread.
inline unsigned long long DecodeCopiesMax() {
    static constinit std::atomic<unsigned long long> max{~0ull};
    return Detail::Known(max, ~0ull, [] {
        const char* env = std::getenv("BB_DECODE_COPIES_MAX");
        return env && env[0] ? std::strtoull(env, nullptr, 10) : 64ull * 1024;
    });
}
inline unsigned DecodeCopiesLag() {
    static constinit std::atomic<unsigned> lag{~0u};
    return Detail::Known(lag, ~0u, [] {
        const char* env = std::getenv("BB_DECODE_COPIES_LAG");
        const long value = env && env[0] ? std::strtol(env, nullptr, 10) : 1;
        return value < 0 ? 0u : value > 8 ? 8u : static_cast<unsigned>(value);
    });
}
/// B4S B4S_PM4_STREAM_REUSE=1 (default off; docs/research/gpu-thread-cost.md).
inline bool StreamReuse() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("B4S_PM4_STREAM_REUSE", false); });
}
/// B4S B4S_PM4_PREP_EARLY=1 (default off; docs/research/gpu-thread-cost.md).
inline bool PrepEarly() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("B4S_PM4_PREP_EARLY", false); });
}
/// B4S B4S_TLS_SLOTS (default off since dev40; =1 on): ThreadSlots below. dev39 had it on untested: a Mali-G76 tester
/// got a white screen after character select there (cause not proven; the arena switch it ran with was cleared).
inline bool TlsSlots() {
    static constinit std::atomic<signed char> on{-1};
    return Detail::KnownFlag(on, [] { return Detail::Read("B4S_TLS_SLOTS", false); });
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
        if (TlsSlots()) {
            std::printf("GPU: the GPU threads' per-thread caches found by their thread pointer, not in "
                        "thread_locals (B4S_TLS_SLOTS)\n");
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

/// The calling thread's thread pointer (0: none to read here).
inline std::uintptr_t ThreadPointer() noexcept {
    std::uintptr_t tp = 0;
#if defined(__aarch64__)
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
#elif defined(__x86_64__) && defined(__linux__)
    __asm__("mov %%fs:0, %0" : "=r"(tp));
#endif
    return tp;
}

namespace Detail {
/// ThreadSlots' owner word of a slot nobody holds any more (its thread exited; never a thread pointer).
inline constexpr std::uintptr_t SlotGivenUp = 1;
/// The slots a thread holds: put back to their initial state and given up when it exits (at most MaxSlotResets
/// a thread; a thread that would need more uses its thread_locals for the rest).
inline constexpr unsigned MaxSlotResets = 16;
struct SlotResets {
    struct Entry {
        void (*reset)(void*);
        void* slot;
        std::atomic<std::uintptr_t>* owner;
    };
    Entry entries[MaxSlotResets]{};
    unsigned count = 0;
    bool exited = false; ///< no slot is taken after this (a later thread_local destructor of the thread)
    ~SlotResets() {
        exited = true;
        for (unsigned i = 0; i < count; ++i) {
            entries[i].reset(entries[i].slot);
            entries[i].owner->store(SlotGivenUp, std::memory_order_release); // the reset before the next owner
        }
    }
};
/// This thread's list (one thread_local access per slot taken, not per lookup).
inline SlotResets& ThreadSlotResets() noexcept {
    thread_local SlotResets resets;
    return resets;
}
/// ThreadSlots::Get's fallback, value-initialized like the thread_locals it replaces. Not inlined: there its TLSDESC
/// call could be hoisted in front of the branch that only rarely needs it.
template <typename Tag, typename T>
[[gnu::noinline, gnu::cold]] T& ThreadLocalOf() noexcept {
    thread_local T value{};
    return value;
}
} // namespace Detail

/// B4S, 2026-12-07 (B4S_TLS_SLOTS=1; off by default since dev40): per-thread state of the GPU threads without a thread_local.
/// libmain is dlopen'ed: every thread_local access is a TLSDESC resolver call (the guest mapping cache alone was
/// read 20-40k times a frame). A thread takes one of N slots, found again by its thread pointer (unique among
/// live threads) with open addressing: the lookup starts at a hash of it (one load and compare when that is the
/// thread's slot) and goes on until the thread's slot or a never-used one. A thread takes the first slot of its
/// sequence that is unused or given up, so no never-used slot comes before its own. When a thread exits, its slots
/// go back to their initial state and are given up (Detail::SlotResets): a later thread starts as with a new
/// thread_local. Find() gives nullptr when no slot is left, with B4S_TLS_SLOTS=0, or without a thread pointer: the
/// caller uses its thread_local then, as before (a thread that found none takes a slot given up later, starting
/// over from the initial state: every user keeps a cache). Only the owning thread touches a slot's state.
/// T: trivially destructible and constant-initializable (the slots are constinit statics: no guard either).
template <typename T, unsigned N>
class ThreadSlots {
    static_assert(N != 0 && (N & (N - 1)) == 0, "N: a power of two");
    static_assert(std::is_trivially_destructible_v<T>);

public:
    T* Find() noexcept {
#if defined(__aarch64__) || (defined(__x86_64__) && defined(__linux__))
        const std::uintptr_t tp = ThreadPointer();
        const unsigned home = Home(tp);
        if (owners[home].load(std::memory_order_relaxed) == tp) [[likely]] {
            return &slots[home].value;
        }
        return Probe(home, tp);
#else
        return nullptr;
#endif
    }
    /// Find(), else this thread's thread_local for `Tag` (one per user, as each had its own).
    template <typename Tag>
    T& Get() noexcept {
        T* slot = Find();
        return slot ? *slot : Detail::ThreadLocalOf<Tag, T>();
    }

private:
    static unsigned Home(std::uintptr_t tp) noexcept {
        // Thread pointers lie in each thread's own mapping, sharing their low bits: a multiplicative hash.
        return static_cast<unsigned>((static_cast<std::uint64_t>(tp) * 0x9E3779B97F4A7C15ull) >> 40) & (N - 1);
    }
    /// The rest of the lookup (the home slot is not the thread's), and the first slot it may take.
    [[gnu::noinline]] T* Probe(unsigned i, std::uintptr_t tp) noexcept {
        unsigned first_free = N;
        for (unsigned probe = 0; probe < N; ++probe, i = (i + 1) & (N - 1)) {
            const std::uintptr_t owner = owners[i].load(std::memory_order_relaxed);
            if (owner == tp) {
                return &slots[i].value;
            }
            if (owner == 0 || owner == Detail::SlotGivenUp) {
                first_free = first_free == N ? i : first_free;
                if (owner == 0) {
                    break; // never used: the thread's slot would have come before
                }
            }
        }
        return first_free == N ? nullptr : Claim(first_free, tp);
    }
    [[gnu::noinline, gnu::cold]] T* Claim(unsigned i, std::uintptr_t tp) noexcept {
        if (!TlsSlots()) {
            return nullptr;
        }
        auto& resets = Detail::ThreadSlotResets();
        if (resets.exited || resets.count == Detail::MaxSlotResets) {
            return nullptr;
        }
        // From the first free slot on: one another thread took meanwhile is passed (never-used slots are
        // never used again, so the lookup still meets this thread's slot first).
        for (unsigned probe = 0; probe < N; ++probe, i = (i + 1) & (N - 1)) {
            std::uintptr_t owner = owners[i].load(std::memory_order_relaxed);
            if ((owner == 0 || owner == Detail::SlotGivenUp) &&
                owners[i].compare_exchange_strong(owner, tp, std::memory_order_acquire,
                                                  std::memory_order_relaxed)) {
                resets.entries[resets.count++] = {[](void* slot) { ::new (slot) T{}; }, &slots[i].value,
                                                  &owners[i]};
                return &slots[i].value;
            }
        }
        return nullptr;
    }

    std::atomic<std::uintptr_t> owners[N]{};
    struct alignas(64) Slot {
        T value{};
    };
    Slot slots[N]{};
};

} // namespace BbPm4
