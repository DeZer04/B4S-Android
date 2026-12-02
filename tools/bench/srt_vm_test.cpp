// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: differential test and timing of the SRT walker's compact form (runtime/gpu/compat/
// srt_vm.cpp, CompileSrtWalker/RunSrtProgram) against its interpreter (RunSrtWalker), on a PC.
// Walkers are recorded through the same Xbyak stand-in the flatten pass uses, in the shapes of its
// VisitPointer/PushPtr (immediate and computed offsets, nested tables, dword copies) plus the
// arithmetic of its offset computations; guest loads outside the test's tables "fault" and read 0,
// as the fault handler makes them on the phone. Built by srt_vm_test.sh.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "srt_vm.h"

namespace {
uintptr_t g_valid_lo, g_valid_hi; // the readable guest range: the table pool

bool Valid(const void* p, size_t n) {
    const auto a = reinterpret_cast<uintptr_t>(p);
    return a >= g_valid_lo && a + n <= g_valid_hi;
}
} // namespace

// The phone's versions are in srt_vm_loads.S (a faulting load returns 0 through the fault handler).
extern "C" uint64_t b4s_srt_load64(const void* address) {
    uint64_t v = 0;
    if (Valid(address, 8)) {
        std::memcpy(&v, address, 8);
    }
    return v;
}
extern "C" uint32_t b4s_srt_load32(const void* address) {
    uint32_t v = 0;
    if (Valid(address, 4)) {
        std::memcpy(&v, address, 4);
    }
    return v;
}
extern "C" uint32_t b4s_srt_copy32(const void* source, void* dest, size_t count) {
    auto* s = static_cast<const uint8_t*>(source);
    auto* d = static_cast<uint8_t*>(dest);
    uint32_t v = 0;
    for (size_t i = 0; i < count; ++i) {
        v = b4s_srt_load32(s + 4 * i);
        std::memcpy(d + 4 * i, &v, 4);
    }
    return v;
}
extern "C" {
char b4s_srt_load64_insn[1], b4s_srt_load32_insn[1], b4s_srt_copy32_insn[1];
}

using namespace Xbyak;
using namespace Xbyak::util;

namespace {

constexpr uint32_t kTableDwords = 64;

struct Gen {
    std::mt19937_64 rng;
    CodeGenerator& c;
    std::vector<uint32_t>& pool; // reserved up front: tables never move
    uint32_t dst_off_dw = 16;
    bool computed_offsets = true; // also offsets computed at run time (dynamically indexed tables)

    uint32_t R(uint32_t n) { return uint32_t(rng() % n); }

    uint32_t NewTable() {
        const uint32_t at = uint32_t(pool.size());
        if (at + kTableDwords > pool.capacity()) {
            std::printf("FAIL: pool too small\n");
            std::exit(1);
        }
        for (uint32_t i = 0; i < kTableDwords; ++i) {
            pool.push_back(uint32_t(rng()));
        }
        return at;
    }

    // An offset computation like ComputeOffset's: r10d = f(constants), using rcx and the stack.
    void Offset(uint32_t want_dw) {
        c.mov(r10d, uint64_t(want_dw + 3));
        switch (R(6)) {
        case 0:
            c.sub(r10d, 3);
            break;
        case 1:
            c.push(r10);
            c.mov(r10d, uint64_t(3));
            c.neg(r10d);
            c.add(r10d, dword[rsp]);
            c.add(rsp, 8);
            break;
        case 2:
            c.mov(ecx, uint64_t(want_dw));
            c.cmp(r10d, ecx);
            c.cmova(r10d, ecx);
            break;
        case 3:
            c.imul(r10d, r10d, 1);
            c.sub(r10d, 3);
            break;
        case 4:
            c.shl(r10d, 1);
            c.shr(r10d, 1);
            c.sub(r10d, 3);
            break;
        default:
            c.xor_(r10d, 0);
            c.and_(r10d, 0xFFFF);
            c.sub(r10d, 3);
            break;
        }
    }

    // VisitPointer: enter the child table at pointer slot `slot` of the current one, copy some of
    // its dwords into the flat buffer, visit its children, return.
    void Visit(uint32_t table, uint32_t slot_dw, int depth, bool computed) {
        const uint32_t child = NewTable();
        // The parent's slot points at the child (sometimes at nothing mapped: a fault).
        const bool bad = R(16) == 0;
        uint64_t target = bad ? 0x10ull : reinterpret_cast<uint64_t>(pool.data() + child);
        target |= uint64_t(R(0x10000)) << 48; // high bits the walker masks off
        std::memcpy(pool.data() + table + slot_dw, &target, 8);

        c.push(rdi);
        if (!computed) {
            c.mov(rdi, ptr[rdi + uint32_t(slot_dw << 2)]);
        } else {
            Offset(slot_dw);
            c.shl(r10d, 2);
            c.mov(r10d, r10d);
            c.mov(rdi, ptr[rdi + r10]);
        }
        c.mov(r10, 0xFFFFFFFFFFFFULL);
        c.and_(rdi, r10);

        // Copies: mostly contiguous runs (the pass sorts its uses by offset), some gaps, some
        // computed offsets. Slots 0-7 hold child pointers, so copies start at 8.
        const uint32_t uses = 1 + R(12);
        uint32_t src = 8 + R(8);
        for (uint32_t u = 0; u < uses && src < kTableDwords; ++u) {
            if (computed_offsets && R(8) == 0) {
                Offset(src);
                c.shl(r10d, 2);
                c.mov(r10d, r10d);
                c.mov(r10d, dword[rdi + r10]);
            } else {
                c.mov(r10d, ptr[rdi + uint32_t(src << 2)]);
            }
            c.mov(ptr[rsi + uint32_t(dst_off_dw << 2)], r10d);
            ++dst_off_dw;
            src += R(5) == 0 ? 1 + R(3) : 1;
        }
        if (depth < 3) {
            const uint32_t kids = R(3);
            for (uint32_t k = 0; k < kids; ++k) {
                Visit(child, 2 * k, depth + 1, computed_offsets && R(6) == 0);
            }
        }
        c.pop(rdi);
    }
};

struct Walker {
    const uint8_t* code;
    size_t size;
    const Shader::SrtProgram* program;
    uint32_t flat_dw;
    uint32_t user_data; // table in the pool
};

} // namespace

int main(int argc, char** argv) {
    const int walkers = argc > 1 ? std::atoi(argv[1]) : 2000;
    const int reps = argc > 2 ? std::atoi(argv[2]) : 200;
    const bool computed = argc > 3 ? std::atoi(argv[3]) != 0 : true;
    CodeGenerator c(256 << 20);
    std::vector<uint32_t> pool;
    pool.reserve(size_t(walkers) * 48 * kTableDwords);
    std::vector<Walker> list;
    std::mt19937_64 seed(12345);
    for (int w = 0; w < walkers; ++w) {
        Gen g{std::mt19937_64(seed()), c, pool};
        g.computed_offsets = computed;
        Walker wk{};
        wk.user_data = g.NewTable(); // the 16 user-data dwords and the root pointers in them
        wk.code = c.getCurr();
        const uint32_t roots = 1 + g.R(3);
        for (uint32_t r = 0; r < roots; ++r) {
            g.Visit(wk.user_data, 2 * r, 0, false);
        }
        c.ret();
        wk.size = size_t(c.getCurr() - wk.code);
        wk.flat_dw = g.dst_off_dw;
        list.push_back(wk);
    }
    g_valid_lo = reinterpret_cast<uintptr_t>(pool.data());
    g_valid_hi = reinterpret_cast<uintptr_t>(pool.data() + pool.size());
    size_t insns = 0;
    for (auto& wk : list) {
        wk.program = Shader::CompileSrtWalker(wk.code, wk.size);
        if (!wk.program) {
            std::printf("FAIL: walker not translated\n");
            return 1;
        }
        insns += wk.size / sizeof(Insn);
    }
    // Same flat buffers from both.
    size_t words = 0;
    for (const auto& wk : list) {
        const uint32_t* ud = pool.data() + wk.user_data;
        std::vector<uint32_t> a(wk.flat_dw, 0xDEADBEEF), b(wk.flat_dw, 0xDEADBEEF);
        std::memcpy(a.data(), ud, 64);
        std::memcpy(b.data(), ud, 64);
        Shader::RunSrtWalker(wk.code, ud, a.data());
        Shader::RunSrtProgram(wk.program, ud, b.data());
        if (a != b) {
            std::printf("FAIL: walker %zu differs\n", size_t(&wk - list.data()));
            return 1;
        }
        words += wk.flat_dw;
    }
    std::printf("ok: %d walkers (%zu recorded instructions), %zu flat dwords, results identical (computed offsets %s)\n",
                walkers, insns, words, computed ? "on" : "off");
    // Timing (the test's loads are C functions with a range check, the same for both).
    std::vector<uint32_t> flat(1 << 16);
    for (int pass = 0; pass < 2; ++pass) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r) {
            for (const auto& wk : list) {
                const uint32_t* ud = pool.data() + wk.user_data;
                if (pass == 0) {
                    Shader::RunSrtWalker(wk.code, ud, flat.data());
                } else {
                    Shader::RunSrtProgram(wk.program, ud, flat.data());
                }
            }
        }
        const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
        std::printf("%s: %.1f ns per walker\n", pass == 0 ? "interpreter" : "compact", ns / (double(reps) * walkers));
    }
    return 0;
}
