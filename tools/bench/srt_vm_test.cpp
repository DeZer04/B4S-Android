// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: differential test and timing of the SRT walker's compact forms (runtime/gpu/compat/
// srt_vm.cpp: the op list, CompileSrtWalker/RunSrtProgram, and the pure form of B4S_SRT_FAST=pure)
// against its interpreter (RunSrtWalker). Walkers are recorded through the same Xbyak stand-in the
// flatten pass uses, in the shapes of its VisitPointer/PushPtr (immediate and computed offsets, nested
// tables, dword copies) plus the arithmetic of its offset computations, and directed ones: empty
// tables, runs of copies from a page into one mapped PROT_NONE (every position of the boundary in the
// run, sources 8-byte aligned and 4 off), table pointers read across that boundary, tables up to 17
// deep, and walkers the pure form must leave to the op list. Every walker runs in every form (and
// checked, B4S_SRT_VERIFY) from the same flat buffer, which must come out identical to the
// interpreter's, 8 dwords past its end included.
//
// On a PC guest loads outside the test's readable ranges "fault" and read 0, as the fault handler
// makes them on the phone, and the pure form runs as srt_vm.cpp's C++ version. The arm64 build
// (srt_vm_test.sh, under qemu-aarch64) links srt_vm_loads.S: real loads and faults, and srt_vm.cpp's
// fault handler called from a plain SIGSEGV handler that counts the faults per load. Built by
// srt_vm_test.sh.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <csignal>
#include <ucontext.h>
#endif

#include "srt_vm.h"

namespace {
struct Range {
    uintptr_t lo, hi;
};
Range g_valid[3]; // the readable guest ranges: the table pool, the directed cases' pages, their large table
} // namespace

#if !defined(__aarch64__)
namespace {
bool Valid(const void* p, size_t n) {
    const auto a = reinterpret_cast<uintptr_t>(p);
    for (const Range& r : g_valid) {
        if (a >= r.lo && a + n <= r.hi) {
            return true;
        }
    }
    return false;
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
#else
extern "C" char b4s_srt_load64_insn[], b4s_srt_load32_insn[], b4s_srt_copy32_insn[], b4s_srt_pure_load64_insn[],
    b4s_srt_pure_copy64_insn[], b4s_srt_pure_copy32_insn[];

namespace {
// The faults srt_vm.cpp's handler took, by load.
constexpr int kSites = 6;
const char* const kSiteNames[kSites] = {"interpreter load64", "interpreter load32", "op list copy32",
                                        "pure load64",        "pure copy64",        "pure copy32"};
std::atomic<uint64_t> g_faults[kSites];

void OnFault(int sig, siginfo_t* info, void* context) {
    const char* const sites[kSites] = {b4s_srt_load64_insn,      b4s_srt_load32_insn,      b4s_srt_copy32_insn,
                                       b4s_srt_pure_load64_insn, b4s_srt_pure_copy64_insn, b4s_srt_pure_copy32_insn};
    const auto pc = static_cast<uintptr_t>(static_cast<ucontext_t*>(context)->uc_mcontext.pc);
    for (int i = 0; i < kSites; ++i) {
        if (pc == reinterpret_cast<uintptr_t>(sites[i])) {
            g_faults[i].fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!Shader::SrtWalkerFaultHandler(context, info->si_addr)) {
        std::signal(sig, SIG_DFL); // not a walker load: it faults again, without this handler
    }
}
} // namespace
#endif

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
    bool faults = true;           // some table pointers point at nothing mapped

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
        const bool bad = faults && R(16) == 0;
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
    const Shader::SrtProgram* ops;  // the op list
    const Shader::SrtProgram* pure; // the pure form where it takes the walker, else the op list
    uint32_t flat_dw;
    uint32_t user_data; // table in the pool
};

int g_checked = 0, g_failed = 0;

// Runs the walker in the interpreter, the op list, the pure form and the checked pure form, each from
// the same flat buffer (its 16 user-data dwords, then 0xDEADBEEF). want_pure: 1 or 0 if the pure form
// must or must not take the walker, -1 for either.
bool Check(const char* name, const uint8_t* code, size_t size, const uint32_t* user_data, uint32_t flat_dw,
           int want_pure, const Shader::SrtProgram** ops_out = nullptr, const Shader::SrtProgram** pure_out = nullptr) {
    static const char* const kForms[3] = {"op list", "pure form", "pure form, checked"};
    ++g_checked;
    const Shader::SrtProgram* forms[3] = {
        Shader::CompileSrtWalker(code, size, Shader::SrtFastMode::Ops, false),
        Shader::CompileSrtWalker(code, size, Shader::SrtFastMode::Pure, false),
        Shader::CompileSrtWalker(code, size, Shader::SrtFastMode::Pure, true),
    };
    for (int f = 0; f < 3; ++f) {
        if (!forms[f]) {
            std::printf("FAIL: %s: not translated (%s)\n", name, kForms[f]);
            ++g_failed;
            return false;
        }
    }
    if (want_pure >= 0 && Shader::IsPureSrtProgram(forms[1]) != (want_pure == 1)) {
        std::printf("FAIL: %s: the pure form %s it\n", name, want_pure == 1 ? "does not take" : "takes");
        ++g_failed;
        return false;
    }
    if (ops_out) {
        *ops_out = forms[0];
        *pure_out = forms[1];
    }
    std::vector<uint32_t> start(size_t(flat_dw) + 8, 0xDEADBEEF);
    std::memcpy(start.data(), user_data, 64);
    std::vector<uint32_t> ref = start;
    Shader::RunSrtWalker(code, user_data, ref.data());
    for (int f = 0; f < 3; ++f) {
        std::vector<uint32_t> out = start;
        Shader::RunSrtProgram(forms[f], user_data, out.data());
        if (out != ref) {
            size_t at = 0;
            while (out[at] == ref[at]) {
                ++at;
            }
            std::printf("FAIL: %s (%s): flat dword %zu is 0x%08x, the interpreter's 0x%08x\n", name, kForms[f], at,
                        out[at], ref[at]);
            ++g_failed;
            return false;
        }
    }
    return true;
}

// A directed walker, the way VisitPointer records one.
struct Builder {
    CodeGenerator& c;
    uint32_t dst = 16;
    const uint8_t* code = c.getCurr();

    void Enter(uint32_t slot_dw, uint64_t mask = 0xFFFFFFFFFFFFULL) {
        c.push(rdi);
        c.mov(rdi, ptr[rdi + uint32_t(slot_dw << 2)]);
        c.mov(r10, mask);
        c.and_(rdi, r10);
    }
    void Copy(uint32_t src_dw, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            c.mov(r10d, ptr[rdi + uint32_t((src_dw + i) << 2)]);
            c.mov(ptr[rsi + uint32_t(dst << 2)], r10d);
            ++dst;
        }
    }
    void Pop() { c.pop(rdi); }
    size_t Ret() {
        c.ret();
        return size_t(c.getCurr() - code);
    }
};

void SetPointer(void* slot, const void* target) {
    const uint64_t v = reinterpret_cast<uint64_t>(target) | (0xBEEFull << 48); // high bits the walker masks off
    std::memcpy(slot, &v, 8);
}

void Directed(CodeGenerator& c) {
    const size_t page = size_t(sysconf(_SC_PAGESIZE));
    // Three readable pages, then one that faults; and a large readable table for offsets beyond the
    // pure form's 16 bits.
    auto* base = static_cast<uint8_t*>(
        mmap(nullptr, 4 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    const size_t big_size = 0x50000;
    auto* big =
        static_cast<uint32_t*>(mmap(nullptr, big_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (base == MAP_FAILED || big == MAP_FAILED || mprotect(base + 3 * page, page, PROT_NONE) != 0) {
        std::printf("FAIL: mmap/mprotect\n");
        std::exit(1);
    }
    uint8_t* const boundary = base + 3 * page;
    g_valid[1] = {reinterpret_cast<uintptr_t>(base), reinterpret_cast<uintptr_t>(boundary)};
    g_valid[2] = {reinterpret_cast<uintptr_t>(big), reinterpret_cast<uintptr_t>(big) + big_size};
    std::mt19937_64 rng(777);
    for (size_t i = 0; i < 3 * page / 4; ++i) {
        reinterpret_cast<uint32_t*>(base)[i] = uint32_t(rng());
    }
    for (size_t i = 0; i < big_size / 4; ++i) {
        big[i] = uint32_t(rng());
    }
    const auto table = [&](size_t at_dw) { return reinterpret_cast<uint32_t*>(base) + at_dw; };
    uint32_t* const ud = table(0);
    uint32_t* const a = table(64);
    uint32_t* const b = table(128);
    uint32_t* const t3 = table(192);
    const int before = g_checked, failed = g_failed;
    char name[160];

    // Runs of copies into the PROT_NONE page: the table m dwords before it (m = 0-20: the boundary at
    // every dword of the run, the source 8-byte aligned or 4 off as m - s is even or odd), a run of
    // `count` from its dword s, one to three tables deep.
    for (int depth = 1; depth <= 3; ++depth) {
        for (uint32_t s = 0; s < 4; ++s) {
            for (uint32_t count : {1u, 2u, 3u, 4u, 8u, 12u, 16u}) {
                Builder w{c};
                for (int k = 0; k < depth; ++k) {
                    w.Enter(0);
                }
                w.Copy(s, count);
                for (int k = 0; k < depth; ++k) {
                    w.Pop();
                }
                const size_t size = w.Ret();
                for (uint32_t m = 0; m <= 20; ++m) {
                    uint32_t* const chain[3] = {ud, a, b};
                    for (int k = 0; k + 1 < depth; ++k) {
                        SetPointer(chain[k], chain[k + 1]);
                    }
                    SetPointer(chain[depth - 1], boundary - 4 * m);
                    std::snprintf(name, sizeof name,
                                  "page boundary: %u dwords from dword %u of a table %u dwords before it, depth %d",
                                  count, s, m, depth);
                    Check(name, w.code, size, ud, w.dst, 1);
                }
            }
        }
    }

    // Empty tables, one and two deep, then a root's table with copies.
    SetPointer(ud, a);
    SetPointer(a, b);
    SetPointer(ud + 2, t3);
    {
        Builder w{c};
        w.Enter(0);
        w.Pop();
        w.Enter(0);
        w.Enter(0);
        w.Pop();
        w.Pop();
        w.Enter(2);
        w.Copy(8, 4);
        w.Pop();
        Check("empty tables", w.code, w.Ret(), ud, w.dst, 1);
    }
    {
        Builder w{c};
        w.Enter(0);
        w.Pop();
        Check("only an empty table", w.code, w.Ret(), ud, w.dst, 1);
    }
    // Copies before and after a nested table (the pop restores the outer one), then a second root.
    {
        Builder w{c};
        w.Enter(0);
        w.Copy(8, 4);
        w.Enter(0);
        w.Copy(9, 3);
        w.Pop();
        w.Copy(13, 5);
        w.Pop();
        w.Enter(2);
        w.Copy(11, 2);
        w.Pop();
        Check("copies after a nested table, second root", w.code, w.Ret(), ud, w.dst, 1);
    }
    // No pop before the ret.
    {
        Builder w{c};
        w.Enter(0);
        w.Enter(0);
        w.Copy(8, 6);
        Check("no pops", w.code, w.Ret(), ud, w.dst, 1);
    }
    // Table pointers read across the boundary: a table 2 dwords before it (its pointer slot 1
    // straddles), and user data 17 dwords before it (slot 16 straddles, slot 14 is whole).
    {
        uint8_t* const p = boundary - 8;
        SetPointer(ud, p);
        Builder w{c};
        w.Enter(0);
        w.Enter(1);
        w.Copy(8, 4);
        w.Pop();
        w.Copy(0, 2);
        w.Copy(2, 3);
        w.Pop();
        Check("a table pointer across the boundary", w.code, w.Ret(), ud, w.dst, 1);
    }
    {
        auto* const ud2 = reinterpret_cast<uint32_t*>(boundary - 4 * 17);
        SetPointer(ud2 + 14, a);
        Builder w{c};
        w.Enter(16);
        w.Copy(8, 2);
        w.Pop();
        w.Enter(14);
        w.Copy(8, 3);
        w.Pop();
        Check("a root pointer across the boundary", w.code, w.Ret(), ud2, w.dst, 1);
    }
    // A root's table in the PROT_NONE page: aligned and unaligned copies and a table pointer, all faulting.
    {
        SetPointer(ud, boundary + 64);
        Builder w{c};
        w.Enter(0);
        w.Copy(0, 8);
        w.Copy(9, 3);
        w.Enter(2);
        w.Copy(8, 2);
        w.Pop();
        w.Pop();
        Check("a table in the PROT_NONE page", w.code, w.Ret(), ud, w.dst, 1);
    }
    // 16 tables deep (the pure form's limit) and 17, with copies on the way in and out.
    for (int deep : {16, 17}) {
        uint32_t* chain[18];
        chain[0] = ud;
        for (int k = 1; k <= deep; ++k) {
            chain[k] = table(256 + 64 * size_t(k));
            SetPointer(chain[k - 1], chain[k]);
        }
        Builder w{c};
        for (int k = 0; k < deep; ++k) {
            w.Enter(0);
            w.Copy(8 + k % 4, 1 + k % 3);
        }
        for (int k = 0; k < deep; ++k) {
            w.Pop();
            if (k + 1 < deep) {
                w.Copy(20, 1);
            }
        }
        std::snprintf(name, sizeof name, "%d tables deep", deep);
        Check(name, w.code, w.Ret(), ud, w.dst, deep <= 16 ? 1 : 0);
    }
    // 65536 dwords in one run: two pure ops.
    {
        SetPointer(ud, big);
        Builder w{c};
        w.dst = 0;
        w.Enter(0);
        w.Copy(0, 65536);
        w.Pop();
        Check("a run of 65536 dwords", w.code, w.Ret(), ud, w.dst, 1);
    }

    // Walkers the pure form must leave to the op list.
    SetPointer(ud, a);
    {
        Builder w{c};
        w.Enter(0, 0xFFFFFFFFFFC0ULL);
        w.Copy(8, 4);
        w.Pop();
        Check("not pure: another mask", w.code, w.Ret(), ud, w.dst, 0);
    }
    SetPointer(ud, big);
    SetPointer(big + 0x10000, a);
    {
        Builder w{c};
        w.Enter(0);
        w.Enter(0x10000);
        w.Copy(8, 4);
        w.Pop();
        w.Pop();
        Check("not pure: a table offset of 0x10000 dwords", w.code, w.Ret(), ud, w.dst, 0);
    }
    {
        Builder w{c};
        w.Enter(0);
        w.Copy(0x10002, 3);
        w.Pop();
        Check("not pure: a source offset of 0x10002 dwords", w.code, w.Ret(), ud, w.dst, 0);
    }
    SetPointer(ud, a);
    {
        Builder w{c};
        w.dst = 0x10000;
        w.Enter(0);
        w.Copy(8, 2);
        w.Pop();
        Check("not pure: a flat buffer offset of 0x10000 dwords", w.code, w.Ret(), ud, w.dst, 0);
    }
    {
        Builder w{c};
        w.Copy(4, 2);
        w.Enter(0);
        w.Copy(8, 1);
        w.Pop();
        Check("not pure: copies from user data", w.code, w.Ret(), ud, w.dst, 0);
    }
    {
        Builder w{c};
        w.Enter(0);
        c.mov(r10d, ptr[rdi + 6u]);
        c.mov(ptr[rsi + 66u], r10d);
        w.Pop();
        Check("not pure: offsets that are not whole dwords", w.code, w.Ret(), ud, 18, 0);
    }
    {
        Builder w{c};
        w.Enter(0);
        c.push(r10);
        w.Copy(8, 2);
        c.pop(r10);
        w.Pop();
        Check("not pure: a push of r10", w.code, w.Ret(), ud, w.dst, 0);
    }
    {
        a[8] = 0x10; // the copy register is rdi: the next copies read near address 0x10 (faults)
        constexpr Reg32 edi{{RDI, 32}};
        Builder w{c};
        w.Enter(0);
        c.mov(edi, ptr[rdi + 32u]);
        c.mov(ptr[rsi + 64u], edi);
        w.dst = 17;
        w.Copy(9, 2);
        w.Pop();
        Check("not pure: a copy into rdi", w.code, w.Ret(), ud, w.dst, 0);
    }

    if (g_failed == failed) {
        std::printf("ok: %d directed walkers identical in every form\n", g_checked - before);
    }
}

// Random walkers like the flatten pass's: with computed offsets (some fall back to the op list) or
// not (all pure), with faulting table pointers or not; then the time per walker of each form.
void RandomSet(CodeGenerator& c, int walkers, bool computed, bool faults, int reps) {
    std::vector<uint32_t> pool;
    pool.reserve(size_t(walkers) * 48 * kTableDwords);
    std::vector<Walker> list;
    std::mt19937_64 seed(computed ? 12345 : 54321);
    for (int w = 0; w < walkers; ++w) {
        Gen g{std::mt19937_64(seed()), c, pool};
        g.computed_offsets = computed;
        g.faults = faults;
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
    g_valid[0] = {reinterpret_cast<uintptr_t>(pool.data()), reinterpret_cast<uintptr_t>(pool.data() + pool.size())};
    const int failed = g_failed;
    size_t insns = 0, words = 0, pure = 0;
    char name[96];
    for (auto& wk : list) {
        std::snprintf(name, sizeof name, "random walker %zu", size_t(&wk - list.data()));
        if (!Check(name, wk.code, wk.size, pool.data() + wk.user_data, wk.flat_dw, computed ? -1 : 1, &wk.ops,
                   &wk.pure)) {
            return;
        }
        insns += wk.size / sizeof(Insn);
        words += wk.flat_dw;
        pure += Shader::IsPureSrtProgram(wk.pure);
    }
    if (g_failed == failed) {
        std::printf("ok: %d walkers (%zu recorded instructions, %zu pure), %zu flat dwords, identical in every form "
                    "(computed offsets %s, faulting table pointers %s)\n",
                    walkers, insns, pure, words, computed ? "on" : "off", faults ? "on" : "off");
    }
    if (reps <= 0) {
        return;
    }
    // Timing: each form twice, in the order 0 1 2 2 1 0, the faster run counts.
    std::vector<uint32_t> flat(1 << 16);
    double ns[3] = {1e30, 1e30, 1e30};
    for (int form : {0, 1, 2, 2, 1, 0}) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r) {
            for (const auto& wk : list) {
                const uint32_t* ud = pool.data() + wk.user_data;
                if (form == 0) {
                    Shader::RunSrtWalker(wk.code, ud, flat.data());
                } else {
                    Shader::RunSrtProgram(form == 1 ? wk.ops : wk.pure, ud, flat.data());
                }
            }
        }
        const double t = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
        ns[form] = std::min(ns[form], t / (double(reps) * walkers));
    }
    std::printf("  ns per walker: interpreter %.1f, op list %.1f, pure form %.1f\n", ns[0], ns[1], ns[2]);
}

} // namespace

int main(int argc, char** argv) {
    const int walkers = argc > 1 ? std::atoi(argv[1]) : 2000;
    const int reps = argc > 2 ? std::atoi(argv[2]) : 200;
    const int computed_only = argc > 3 ? std::atoi(argv[3]) : -1; // 0 or 1: only that random set
#if defined(__aarch64__)
    struct sigaction sa {};
    sa.sa_sigaction = OnFault;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    std::printf("arm64: srt_vm_loads.S, faults through srt_vm.cpp's handler\n");
#else
    std::printf("PC: emulated loads, the pure form in C++\n");
#endif
    CodeGenerator c(size_t(1) << 30);
    Directed(c);
    for (int computed = 0; computed < 2; ++computed) {
        if (computed_only < 0 || computed_only == computed) {
            RandomSet(c, walkers, computed != 0, true, 0);     // faulting table pointers: results only
            RandomSet(c, walkers, computed != 0, false, reps); // none: results and timing
        }
    }
#if defined(__aarch64__)
    std::printf("faults taken by the handler:");
    for (int i = 0; i < kSites; ++i) {
        std::printf(" %s %llu%s", kSiteNames[i], static_cast<unsigned long long>(g_faults[i].load()),
                    i + 1 < kSites ? "," : "\n");
    }
    for (int i = 3; i < kSites; ++i) {
        if (g_faults[i].load() == 0) {
            std::printf("FAIL: no fault at the %s load\n", kSiteNames[i]);
            ++g_failed;
        }
    }
#endif
    if (g_failed) {
        std::printf("FAIL: %d of %d walkers\n", g_failed, g_checked);
        return 1;
    }
    std::printf("ok: %d walkers, all forms identical to the interpreter\n", g_checked);
    return 0;
}
