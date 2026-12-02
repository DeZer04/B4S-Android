// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: host test of the GPU command thread's fast-path helpers (runtime/gpu/shim/
// bbport_pm4_fast.h, docs/research/pm4-cpu-path.md) on a PC:
//   - BbPm4::SpinMutex (BB_PM4_SPIN_LOCK): mutual exclusion under contention in both modes, and the
//     uncontended lock/unlock time against std::mutex;
//   - BbPm4::RegionWays (BB_PM4_REGION_CACHE): differential test against a reference model
//     (the last `ways` regions inserted at the current generation), including the generation reset
//     and the single-entry mode;
//   - the switch parser (unset/empty: default, "0": off, else on).
// Built and run by pm4_fast_test.sh.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#include "bbport_pm4_fast.h"

namespace {
int failures = 0;

void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

void TestSpinMutex(bool spin) {
    BbPm4::SpinMutex mutex{spin};
    constexpr int Threads = 4, Iterations = 200000;
    long long counter = 0; // unsynchronized but for the lock
    std::vector<std::thread> threads;
    for (int t = 0; t < Threads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < Iterations; ++i) {
                std::scoped_lock lk{mutex};
                counter = counter + 1;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    Check(counter == static_cast<long long>(Threads) * Iterations,
          spin ? "SpinMutex (spin) lost increments" : "SpinMutex (mutex) lost increments");
}

template <typename Lock>
double UncontendedNs(Lock& lock) {
    constexpr int N = 5'000'000;
    volatile int sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; ++i) {
        lock.lock();
        sink = sink + 1;
        lock.unlock();
    }
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / N;
}

/// Reference model of the region cache: the last `ways` regions inserted at the generation of the
/// last lookup.
struct Reference {
    unsigned ways;
    std::uint64_t generation = 1;
    std::deque<std::pair<std::uintptr_t, std::uintptr_t>> regions;

    bool Contains(std::uint64_t gen, std::uintptr_t address, std::uint64_t size) {
        if (gen != generation) {
            generation = gen;
            regions.clear();
            return false;
        }
        for (const auto& [from, to] : regions) {
            if (address >= from && address + size <= to) {
                return true;
            }
        }
        return false;
    }
    void Insert(std::uintptr_t from, std::uintptr_t to) {
        regions.emplace_back(from, to);
        if (regions.size() > ways) {
            regions.pop_front();
        }
    }
};

void TestRegionWaysFixed() {
    BbPm4::RegionWays<4> cache;
    const auto has = [&](std::uint64_t gen, std::uintptr_t address, std::uint64_t size) {
        return cache.Contains(gen, address, size, 4);
    };
    Check(!has(2, 0, 1), "empty cache contains address 0");
    Check(!has(2, 0x1000, 0x10), "empty cache contains 0x1000");
    cache.Insert(0x1000, 0x2000, 4);
    Check(has(2, 0x1800, 0x100), "inside the region");
    Check(has(2, 0x1000, 0x1000), "the whole region");
    Check(!has(2, 0x1f00, 0x200), "crossing the region's end");
    Check(!has(2, 0xf00, 0x200), "crossing the region's start");
    cache.Insert(0x3000, 0x4000, 4);
    cache.Insert(0x5000, 0x6000, 4);
    cache.Insert(0x7000, 0x8000, 4);
    Check(has(2, 0x1000, 1) && has(2, 0x7fff, 1), "four regions kept");
    cache.Insert(0x9000, 0xa000, 4);
    Check(!has(2, 0x1000, 1), "the oldest region replaced");
    Check(has(2, 0x9000, 1) && has(2, 0x3000, 1), "the others kept");
    Check(!has(4, 0x3000, 1), "a new generation misses");
    Check(!has(4, 0x3000, 1), "and empties the cache");
    // Single-entry mode (BB_PM4_REGION_CACHE=0): only the last region.
    BbPm4::RegionWays<4> one;
    Check(!one.Contains(6, 0x1000, 1, 1), "single: empty");
    one.Insert(0x1000, 0x2000, 1);
    one.Insert(0x3000, 0x4000, 1);
    Check(!one.Contains(6, 0x1000, 1, 1), "single: older region gone");
    Check(one.Contains(6, 0x3000, 0x1000, 1), "single: last region kept");
}

void TestRegionWaysRandom(unsigned ways) {
    std::mt19937_64 rng{12345 + ways};
    BbPm4::RegionWays<4> cache;
    Reference reference{ways, 1, {}};
    std::uint64_t generation = 2;
    for (int step = 0; step < 2'000'000; ++step) {
        const unsigned op = rng() % 100;
        if (op < 2) {
            generation += 2; // the mapping table changed
        }
        const std::uintptr_t page = rng() % 64;
        const std::uintptr_t address = 0x1000'0000 + page * 0x1000 + rng() % 0x1000;
        const std::uint64_t size = 1 + rng() % 0x3000;
        const bool got = cache.Contains(generation, address, size, ways);
        const bool want = reference.Contains(generation, address, size);
        if (got != want) {
            Check(false, "random: lookup differs from the reference");
            std::printf("  ways %u step %d address %#llx size %#llx: %d vs %d\n", ways, step,
                        static_cast<unsigned long long>(address),
                        static_cast<unsigned long long>(size), int(got), int(want));
            return;
        }
        if (!got) {
            // The runtime's answer: a mapped region of 1-8 pages around the address.
            const std::uintptr_t from = (address & ~std::uintptr_t{0xfff}) - (rng() % 4) * 0x1000;
            const std::uintptr_t to = (address & ~std::uintptr_t{0xfff}) + (1 + rng() % 4) * 0x1000;
            cache.Insert(from, to, ways);
            reference.Insert(from, to);
        }
    }
}

void TestSwitchParser() {
    setenv("BB_PM4_TEST_SWITCH", "0", 1);
    Check(!BbPm4::Detail::Read("BB_PM4_TEST_SWITCH", true), "\"0\" turns a switch off");
    setenv("BB_PM4_TEST_SWITCH", "1", 1);
    Check(BbPm4::Detail::Read("BB_PM4_TEST_SWITCH", false), "\"1\" turns a switch on");
    setenv("BB_PM4_TEST_SWITCH", "", 1);
    Check(BbPm4::Detail::Read("BB_PM4_TEST_SWITCH", true) &&
              !BbPm4::Detail::Read("BB_PM4_TEST_SWITCH", false),
          "empty: the default");
    unsetenv("BB_PM4_TEST_SWITCH");
    Check(BbPm4::Detail::Read("BB_PM4_TEST_SWITCH", true), "unset: the default");
}
} // namespace

int main() {
    TestSpinMutex(true);
    TestSpinMutex(false);
    TestRegionWaysFixed();
    TestRegionWaysRandom(4);
    TestRegionWaysRandom(1);
    TestSwitchParser();
    BbPm4::SpinMutex spin{true};
    std::mutex mutex;
    const double spin_ns = UncontendedNs(spin);
    const double mutex_ns = UncontendedNs(mutex);
    std::printf("uncontended lock+unlock: SpinMutex %.1f ns, std::mutex %.1f ns (this host)\n",
                spin_ns, mutex_ns);
    std::printf(failures ? "pm4_fast_test: %d FAILED\n" : "pm4_fast_test: all passed\n", failures);
    return failures ? 1 : 0;
}
