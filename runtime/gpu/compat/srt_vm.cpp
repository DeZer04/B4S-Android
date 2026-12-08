// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: interpreter for the SRT walker bytecode recorded by srt_vm.h (arm64).
#include "srt_vm.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <vector>
// B4S: tools/bench/srt_vm_test.sh builds this file on a PC, and for arm64 to run under qemu-aarch64
// (srt_vm_loads.S and the fault handler below, without Core::Signals).
#if !defined(B4S_SRT_HOST_TEST) || defined(__aarch64__)
#include <ucontext.h>
#endif
#ifndef B4S_SRT_HOST_TEST
#include "core/signals.h"
#endif

extern "C" uint64_t b4s_srt_load64(const void* address);
extern "C" uint32_t b4s_srt_load32(const void* address);
extern "C" uint32_t b4s_srt_copy32(const void* source, void* dest, size_t count);
extern "C" char b4s_srt_load64_insn[], b4s_srt_load32_insn[], b4s_srt_copy32_insn[];
#if defined(__aarch64__)
// B4S, 2026-12-07 (B4S_SRT_FAST=pure): ops are SrtPureOps (below).
extern "C" void b4s_srt_run_pure(const void* ops, const uint32_t* user_data, uint32_t* flat_dst);
extern "C" char b4s_srt_pure_load64_insn[], b4s_srt_pure_copy64_insn[], b4s_srt_pure_copy32_insn[];
#endif

namespace Xbyak {

void CodeGenerator::Append(const uint8_t* data, size_t size) {
    if (used + size > capacity) {
        std::fprintf(stderr, "STOP: SRT walker arena full (%zu bytes)\n", capacity);
        std::abort();
    }
    std::memcpy(buffer.get() + used, data, size);
    used += size;
}

} // namespace Xbyak

namespace Shader {

namespace {

using namespace Xbyak;

constexpr int kStackSlots = 256;

struct Vm {
    uint64_t regs[NUM_REGS]{};
    uint64_t stack[kStackSlots];
    int sp = 0;
    bool cf = false, zf = false;
};

uint64_t Mask(uint8_t bits) {
    return bits >= 64 ? ~uint64_t(0) : (uint64_t(1) << bits) - 1;
}

uint64_t Address(const Vm& vm, const Operand& o) {
    uint64_t a = vm.regs[o.reg] + uint64_t(o.value);
    if (o.has_index) {
        a += vm.regs[o.index];
    }
    return a;
}

uint64_t Read(Vm& vm, const Operand& o) {
    switch (o.kind) {
    case Kind::Reg:
        return vm.regs[o.reg] & Mask(o.bits);
    case Kind::Imm:
        return uint64_t(o.value);
    case Kind::Mem:
        if (o.reg == RSP) { // top of the push/pop stack
            return vm.sp > 0 ? vm.stack[vm.sp - 1] & Mask(o.bits) : 0;
        }
        if (o.reg == RSI) { // the flattened buffer (host memory)
            const auto* p = reinterpret_cast<const uint8_t*>(Address(vm, o));
            if (o.bits == 64) {
                uint64_t v;
                std::memcpy(&v, p, 8);
                return v;
            }
            uint32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }
        { // guest memory: a faulting read returns 0
            const void* p = reinterpret_cast<const void*>(Address(vm, o));
            return o.bits == 64 ? b4s_srt_load64(p) : b4s_srt_load32(p);
        }
    default:
        return 0;
    }
}

void Write(Vm& vm, const Operand& o, uint64_t v) {
    if (o.kind == Kind::Reg) {
        // x86: a 32-bit register write zero-extends; 8/16-bit writes keep the rest.
        if (o.bits >= 32) {
            vm.regs[o.reg] = v & Mask(o.bits);
        } else {
            vm.regs[o.reg] = (vm.regs[o.reg] & ~Mask(o.bits)) | (v & Mask(o.bits));
        }
        return;
    }
    if (o.kind != Kind::Mem) {
        return;
    }
    if (o.reg == RSP) {
        if (vm.sp > 0) {
            uint64_t& slot = vm.stack[vm.sp - 1];
            slot = (slot & ~Mask(o.bits)) | (v & Mask(o.bits));
        }
        return;
    }
    if (o.reg == RSI) {
        auto* p = reinterpret_cast<uint8_t*>(Address(vm, o));
        if (o.bits == 64) {
            std::memcpy(p, &v, 8);
        } else {
            const uint32_t w = uint32_t(v);
            std::memcpy(p, &w, 4);
        }
    }
    // The walker never writes guest memory.
}

uint64_t ShiftCount(const Operand& count_operand, Vm& vm, uint8_t bits) {
    return Read(vm, count_operand) & (bits == 64 ? 63 : 31);
}

// One recorded instruction; false at ret.
inline bool Step(Vm& vm, const Insn& insn) {
    if (insn.op == Op::CopyGuest32) { // the common case first
        const uint32_t v = b4s_srt_load32(reinterpret_cast<const void*>(vm.regs[RDI] + uint64_t(insn.src.value)));
        vm.regs[insn.dst.reg] = v;
        std::memcpy(reinterpret_cast<uint8_t*>(vm.regs[RSI] + uint64_t(insn.imm3)), &v, 4);
        return true;
    }
    const Operand& d = insn.dst;
    const Operand& s = insn.src;
    const uint8_t bits = d.bits ? d.bits : 64;
    const uint64_t m = Mask(bits);
    switch (insn.op) {
    case Op::CopyGuest32: // handled above
        break;
    case Op::Ret:
        return false;
    case Op::Mov:
        Write(vm, d, Read(vm, s));
        break;
    case Op::Push:
        if (vm.sp < kStackSlots) {
            vm.stack[vm.sp++] = vm.regs[d.reg];
        }
        break;
    case Op::Pop:
        vm.regs[d.reg] = vm.sp > 0 ? vm.stack[--vm.sp] : 0;
        break;
    case Op::Add:
        if (d.kind == Kind::Reg && d.reg == RSP) { // add rsp, 8: drop the pushed slot
            vm.sp -= int(Read(vm, s) / 8);
            if (vm.sp < 0) {
                vm.sp = 0;
            }
        } else {
            Write(vm, d, (Read(vm, d) + Read(vm, s)) & m);
        }
        break;
    case Op::Sub:
        Write(vm, d, (Read(vm, d) - Read(vm, s)) & m);
        break;
    case Op::Neg:
        Write(vm, d, (0 - Read(vm, d)) & m);
        break;
    case Op::Not:
        Write(vm, d, ~Read(vm, d) & m);
        break;
    case Op::Dec:
        Write(vm, d, (Read(vm, d) - 1) & m);
        break;
    case Op::Imul:
        Write(vm, d, (Read(vm, d) * Read(vm, s)) & m);
        break;
    case Op::Imul3:
        Write(vm, d, (Read(vm, s) * uint64_t(insn.imm3)) & m);
        break;
    case Op::Shl:
        Write(vm, d, (Read(vm, d) << ShiftCount(s, vm, bits)) & m);
        break;
    case Op::Shr:
        Write(vm, d, (Read(vm, d) & m) >> ShiftCount(s, vm, bits));
        break;
    case Op::And:
        Write(vm, d, Read(vm, d) & Read(vm, s) & m);
        break;
    case Op::Or:
        Write(vm, d, (Read(vm, d) | Read(vm, s)) & m);
        break;
    case Op::Xor:
        Write(vm, d, (Read(vm, d) ^ Read(vm, s)) & m);
        break;
    case Op::Cmp: {
        const uint64_t a = Read(vm, d) & m, b = Read(vm, s) & m;
        vm.cf = a < b;
        vm.zf = a == b;
        break;
    }
    case Op::Cmova: { // x86: cmov r32 zero-extends the destination whether or not it moves
        const uint64_t v = (!vm.cf && !vm.zf) ? Read(vm, s) : Read(vm, d);
        Write(vm, d, v & m);
        break;
    }
    case Op::Cmovb: {
        const uint64_t v = vm.cf ? Read(vm, s) : Read(vm, d);
        Write(vm, d, v & m);
        break;
    }
    }
    return true;
}

} // namespace

void RunSrtWalker(const uint8_t* code, const uint32_t* user_data, uint32_t* flat_dst) {
    Vm vm;
    vm.regs[RDI] = reinterpret_cast<uint64_t>(user_data);
    vm.regs[RSI] = reinterpret_cast<uint64_t>(flat_dst);
    // The walker arena and the pipeline cache keep instructions 8-byte aligned (sizeof(Insn) % 8 == 0).
    for (const Insn* pc = reinterpret_cast<const Insn*>(code); Step(vm, *pc); ++pc) {
    }
}

// B4S, 2026-12-01: the walker as a compact op list, translated once when it is recorded or loaded
// from the pipeline cache. In the Poco X6 battle profile (2026-11-25) the interpreter above took
// ~8 % of the renderer threads (RunSrtWalker, Read, Write, b4s_srt_load32): every walker runs on
// a draw-preparation worker and again on the GPU thread (TryPreparedPipeline), per stage and draw.
// Nearly all of a walker is the flatten pass's VisitPointer: push rdi; mov rdi, [rdi + k];
// mov r10, 0xFFFFFFFFFFFF; and rdi, r10 to enter a table, a run of dword copies from it into the
// flat buffer, then pop rdi. Those run here directly (a run of copies in one assembly loop, still
// fault-tolerant per dword); every other instruction runs as recorded (Step). Same results, same
// order of guest reads. B4S_SRT_FAST=0 keeps the interpreter for all walkers.
enum class FastOp : uint8_t { Ret, Enter, Copy, CopyRun, Push, Pop, Slow };

struct SrtFastOp {
    FastOp op;
    uint8_t reg;     // Enter: the register pushed and loaded; Copy/CopyRun: the copy register; Push/Pop
    uint16_t pad;
    uint32_t count;  // CopyRun: dwords
    int64_t a;       // Enter, Copy, CopyRun: displacement from rdi
    int64_t b;       // Enter: the mask (also left in r10); Copy, CopyRun: displacement from rsi
    const Insn* insn; // Slow: the recorded instruction
};

// B4S, 2026-12-07 (B4S_SRT_FAST=pure): the op list in 8 bytes an op, run by b4s_srt_run_pure
// (srt_vm_loads.S) in one loop that keeps the current table in a register and calls nothing. For
// walkers that only enter tables at immediate offsets with the 48-bit mask and copy dwords from them
// (no Slow op, no push or pop but rdi's, at most 16 tables deep, dword offsets below 0x10000), which
// is what VisitPointer records without computed offsets. rdi at depth 0 is always user_data, so the
// first table of a root is read straight from it (EnterRoot pushes nothing and its pop goes), and
// pops right before the ret go too: nothing reads a table after them. The assembly reads the fields
// from one 64-bit load: kind [7:0], count [31:16], src_dw [47:32], dst_dw [63:48].
enum class PureOp : uint8_t { CopyRun, Ret, EnterRoot, Enter, Pop };

struct SrtPureOp {
    PureOp op;
    uint8_t pad;
    uint16_t count;  // CopyRun: dwords, at least 1
    uint16_t src_dw; // CopyRun, Enter: dword offset in the current table; EnterRoot: in user_data
    uint16_t dst_dw; // CopyRun: dword offset in the flat buffer
};
static_assert(sizeof(SrtPureOp) == 8 && offsetof(SrtPureOp, count) == 2 && offsetof(SrtPureOp, src_dw) == 4 &&
              offsetof(SrtPureOp, dst_dw) == 6);

constexpr int kPureMaxDepth = 16; // b4s_srt_run_pure's 128-byte stack: 15 outer tables (user_data is not pushed)
constexpr uint64_t kTableMask = 0xFFFFFFFFFFFFULL;

struct SrtProgram {
    std::vector<SrtFastOp> ops;
    // B4S, 2026-12-07: B4S_SRT_FAST and B4S_SRT_VERIFY as they were when it was translated, so that a
    // run reads no switch.
    bool pure = false;   // runs pure_ops (b4s_srt_run_pure) instead of ops
    bool verify = false; // B4S_SRT_VERIFY=1: every run is checked against the interpreter
    uint32_t flat_dw = 0;          // verify: the flat buffer dwords the walker reads or writes
    const uint8_t* code = nullptr; // verify: the recorded walker
    std::vector<SrtPureOp> pure_ops;
};

namespace {

bool IsReg(const Operand& o, RegId reg, uint8_t bits) {
    return o.kind == Kind::Reg && o.reg == reg && o.bits == bits;
}

// push rdi; mov rdi, [rdi + k] (64-bit); mov r10, imm; and rdi, r10 (PushPtr with an immediate offset).
bool IsEnter(const Insn* p, size_t left) {
    return left >= 4 && p[0].op == Op::Push && IsReg(p[0].dst, RDI, 64) && p[1].op == Op::Mov &&
           IsReg(p[1].dst, RDI, 64) && p[1].src.kind == Kind::Mem && p[1].src.reg == RDI &&
           !p[1].src.has_index && p[1].src.bits == 64 && p[2].op == Op::Mov && IsReg(p[2].dst, R10, 64) &&
           p[2].src.kind == Kind::Imm && p[3].op == Op::And && IsReg(p[3].dst, RDI, 64) &&
           IsReg(p[3].src, R10, 64);
}

// The op list as pure ops, or false: a walker b4s_srt_run_pure cannot run (see SrtPureOp).
bool BuildPureOps(const std::vector<SrtFastOp>& ops, std::vector<SrtPureOp>& out) {
    const auto dword = [](int64_t offset) { return offset >= 0 && offset % 4 == 0 && offset / 4 <= 0xFFFF; };
    int depth = 0;
    for (const SrtFastOp& op : ops) {
        switch (op.op) {
        case FastOp::Ret:
            while (!out.empty() && out.back().op == PureOp::Pop) {
                out.pop_back();
            }
            out.push_back({PureOp::Ret, 0, 0, 0, 0});
            return true;
        case FastOp::Enter:
            if (uint64_t(op.b) != kTableMask || !dword(op.a) || depth == kPureMaxDepth) {
                return false;
            }
            out.push_back({depth == 0 ? PureOp::EnterRoot : PureOp::Enter, 0, 0, uint16_t(op.a / 4), 0});
            ++depth;
            break;
        case FastOp::Copy:
        case FastOp::CopyRun: {
            // At depth 0 the current table is user_data, which the pure form does not keep; a copy
            // register of rdi or rsi would move the next reads or writes.
            if (depth == 0 || op.reg == RDI || op.reg == RSI || !dword(op.a) || !dword(op.b)) {
                return false;
            }
            uint32_t src = uint32_t(op.a / 4), dst = uint32_t(op.b / 4);
            for (uint32_t left = op.count; left > 0;) {
                if (src > 0xFFFF || dst > 0xFFFF) {
                    return false;
                }
                const uint32_t n = std::min<uint32_t>(left, 0xFFFF);
                out.push_back({PureOp::CopyRun, 0, uint16_t(n), uint16_t(src), uint16_t(dst)});
                src += n;
                dst += n;
                left -= n;
            }
            break;
        }
        case FastOp::Pop:
            if (op.reg != RDI || depth == 0) {
                return false;
            }
            if (--depth > 0) {
                out.push_back({PureOp::Pop, 0, 0, 0, 0});
            }
            break;
        case FastOp::Push:
        case FastOp::Slow:
            return false;
        }
    }
    return false;
}

// B4S_SRT_VERIFY: the flat buffer dwords the first `count` instructions read or write (at least the 16
// user-data dwords), or 0 if an address there is not a constant.
uint32_t FlatDwords(const Insn* insns, size_t count) {
    int64_t end = 16 * 4;
    for (size_t i = 0; i < count; ++i) {
        if (insns[i].op == Op::CopyGuest32) {
            end = std::max(end, insns[i].imm3 + 4);
            continue;
        }
        for (const Operand* o : {&insns[i].dst, &insns[i].src}) {
            if (o->kind == Kind::Mem && o->reg == RSI) {
                if (o->has_index || o->value < 0) {
                    return 0;
                }
                end = std::max(end, o->value + o->bits / 8);
            }
        }
    }
    return uint32_t((end + 3) / 4);
}

} // namespace

const SrtProgram* CompileSrtWalker(const uint8_t* code, size_t size) {
    // B4S, 2026-12-08: the op list again by default; B4S_SRT_FAST=pure opts in. dev45 made pure the default (512/512
    // walkers verified on the Poco), but its measured gain was nil (the 20261208-cpu-* fps gain came from the
    // recorder's spin), and a realme GT Master (Adreno 642L) on dev45 lost the device in its first Ultimate battle,
    // 4,096 walkers in, where dev41 had played it (tester log 20261208-134119). Pure stays opt-in until a
    // B4S_SRT_VERIFY=1 run over such scenes is clean.
    static const SrtFastMode mode = [] {
        const char* env = std::getenv("B4S_SRT_FAST");
        if (env && env[0] == '0') {
            return SrtFastMode::Off;
        }
        return env && std::strcmp(env, "pure") == 0 ? SrtFastMode::Pure : SrtFastMode::Ops;
    }();
    static const bool verify = [] {
        const char* env = std::getenv("B4S_SRT_VERIFY");
        return env && env[0] == '1';
    }();
    const SrtProgram* program = CompileSrtWalker(code, size, mode, verify);
    if (program && (mode == SrtFastMode::Pure || verify)) {
        // B4S, 2026-12-07: how many walkers the pure form takes, at 1, 64, 128, 256, ... translated.
        static std::atomic<uint32_t> translated{0}, pure{0};
        const uint32_t n = translated.fetch_add(1) + 1;
        const uint32_t p = program->pure ? pure.fetch_add(1) + 1 : pure.load();
        if (n == 1 || (n >= 64 && (n & (n - 1)) == 0)) {
            std::fprintf(stderr, "B4S: SRT walkers (B4S_SRT_FAST=%s%s): %u translated, %u pure\n",
                         mode == SrtFastMode::Pure ? "pure" : "ops", verify ? ", B4S_SRT_VERIFY=1" : "", n, p);
        }
    }
    return program;
}

const SrtProgram* CompileSrtWalker(const uint8_t* code, size_t size, SrtFastMode mode, bool verify) {
    if (mode == SrtFastMode::Off || !code) {
        return nullptr;
    }
    const auto* insns = reinterpret_cast<const Insn*>(code);
    const size_t count = size / sizeof(Insn);
    auto program = std::make_unique<SrtProgram>();
    auto& ops = program->ops;
    for (size_t i = 0; i < count;) {
        const Insn& insn = insns[i];
        SrtFastOp op{};
        if (insn.op == Op::Ret) {
            op.op = FastOp::Ret;
            ops.push_back(op);
            if (std::vector<SrtPureOp> pure_ops; mode == SrtFastMode::Pure && BuildPureOps(ops, pure_ops)) {
                program->pure = true;
                program->pure_ops = std::move(pure_ops);
                std::vector<SrtFastOp>().swap(ops);
            }
            if (verify) {
                program->flat_dw = FlatDwords(insns, i + 1);
                program->code = code;
                program->verify = program->flat_dw != 0; // else run unchecked
            }
            return program.release();
        }
        if (IsEnter(insns + i, count - i)) {
            op.op = FastOp::Enter;
            op.a = insns[i + 1].src.value;
            op.b = insns[i + 2].src.value;
            ops.push_back(op);
            i += 4;
            continue;
        }
        if (insn.op == Op::CopyGuest32) {
            // Consecutive copies with the same register, both addresses 4 bytes on: one run.
            size_t n = 1;
            while (i + n < count && insns[i + n].op == Op::CopyGuest32 && insns[i + n].dst.reg == insn.dst.reg &&
                   insns[i + n].src.value == insn.src.value + int64_t(4 * n) &&
                   insns[i + n].imm3 == insn.imm3 + int64_t(4 * n)) {
                ++n;
            }
            op.op = n > 1 ? FastOp::CopyRun : FastOp::Copy;
            op.reg = insn.dst.reg;
            op.count = uint32_t(n);
            op.a = insn.src.value;
            op.b = insn.imm3;
            ops.push_back(op);
            i += n;
            continue;
        }
        if ((insn.op == Op::Push || insn.op == Op::Pop) && insn.dst.kind == Kind::Reg) {
            op.op = insn.op == Op::Push ? FastOp::Push : FastOp::Pop;
            op.reg = insn.dst.reg;
            ops.push_back(op);
            ++i;
            continue;
        }
        op.op = FastOp::Slow;
        op.insn = &insn;
        ops.push_back(op);
        ++i;
    }
    return nullptr; // no ret within the size: keep interpreting
}

bool IsPureSrtProgram(const SrtProgram* program) {
    return program && program->pure;
}

namespace {

void RunOps(const SrtProgram* program, const uint32_t* user_data, uint32_t* flat_dst) {
    Vm vm;
    vm.regs[RDI] = reinterpret_cast<uint64_t>(user_data);
    vm.regs[RSI] = reinterpret_cast<uint64_t>(flat_dst);
    for (const SrtFastOp* op = program->ops.data();; ++op) {
        switch (op->op) {
        case FastOp::Ret:
            return;
        case FastOp::Enter:
            if (vm.sp < kStackSlots) {
                vm.stack[vm.sp++] = vm.regs[RDI];
            }
            vm.regs[RDI] = b4s_srt_load64(reinterpret_cast<const void*>(vm.regs[RDI] + uint64_t(op->a))) &
                           uint64_t(op->b);
            vm.regs[R10] = uint64_t(op->b);
            break;
        case FastOp::Copy: {
            const uint32_t v = b4s_srt_load32(reinterpret_cast<const void*>(vm.regs[RDI] + uint64_t(op->a)));
            vm.regs[op->reg] = v;
            std::memcpy(reinterpret_cast<uint8_t*>(vm.regs[RSI] + uint64_t(op->b)), &v, 4);
            break;
        }
        case FastOp::CopyRun:
            vm.regs[op->reg] = b4s_srt_copy32(reinterpret_cast<const void*>(vm.regs[RDI] + uint64_t(op->a)),
                                              reinterpret_cast<void*>(vm.regs[RSI] + uint64_t(op->b)), op->count);
            break;
        case FastOp::Push:
            if (vm.sp < kStackSlots) {
                vm.stack[vm.sp++] = vm.regs[op->reg];
            }
            break;
        case FastOp::Pop:
            vm.regs[op->reg] = vm.sp > 0 ? vm.stack[--vm.sp] : 0;
            break;
        case FastOp::Slow:
            if (!Step(vm, *op->insn)) {
                return;
            }
            break;
        }
    }
}

#if defined(__aarch64__)
void RunPure(const SrtPureOp* op, const uint32_t* user_data, uint32_t* flat_dst) {
    b4s_srt_run_pure(op, user_data, flat_dst);
}
#else
// B4S: b4s_srt_run_pure in C++ for builds without srt_vm_loads.S (the PC test): the same reads, one
// dword at a time.
void RunPure(const SrtPureOp* op, const uint32_t* user_data, uint32_t* flat_dst) {
    uint64_t stack[kPureMaxDepth];
    int sp = 0;
    uint64_t table = 0;
    for (;; ++op) {
        switch (op->op) {
        case PureOp::CopyRun:
            b4s_srt_copy32(reinterpret_cast<const void*>(table + uint64_t(op->src_dw) * 4), flat_dst + op->dst_dw,
                           op->count);
            break;
        case PureOp::Ret:
            return;
        case PureOp::EnterRoot:
            table = b4s_srt_load64(reinterpret_cast<const uint8_t*>(user_data) + uint64_t(op->src_dw) * 4) & kTableMask;
            break;
        case PureOp::Enter:
            stack[sp++] = table;
            table = b4s_srt_load64(reinterpret_cast<const void*>(table + uint64_t(op->src_dw) * 4)) & kTableMask;
            break;
        case PureOp::Pop:
            table = stack[--sp];
            break;
        }
    }
}
#endif

void RunCompact(const SrtProgram* program, const uint32_t* user_data, uint32_t* flat_dst) {
    if (program->pure) {
        RunPure(program->pure_ops.data(), user_data, flat_dst);
    } else {
        RunOps(program, user_data, flat_dst);
    }
}

// B4S_SRT_VERIFY=1: the compact form into flat_dst and the interpreter into a copy of it as it was
// before. A difference that a second run of both from that copy repeats stops the process; one that
// goes away was the guest writing a table in between (the walker reads live guest memory).
[[gnu::noinline]] void RunVerified(const SrtProgram* program, const uint32_t* user_data, uint32_t* flat_dst) {
    const size_t n = program->flat_dw;
    const std::vector<uint32_t> before(flat_dst, flat_dst + n);
    std::vector<uint32_t> ref = before;
    RunCompact(program, user_data, flat_dst);
    RunSrtWalker(program->code, user_data, ref.data());
    if (std::memcmp(flat_dst, ref.data(), n * 4) == 0) [[likely]] {
        return;
    }
    std::vector<uint32_t> again = before;
    ref = before;
    RunCompact(program, user_data, again.data());
    RunSrtWalker(program->code, user_data, ref.data());
    size_t at = 0;
    while (at < n && again[at] == ref[at]) {
        ++at;
    }
    if (at == n) {
        static std::atomic<uint32_t> changed{0};
        if (changed.fetch_add(1) < 8) {
            std::fprintf(stderr, "B4S_SRT_VERIFY: walker %p read a guest table while it changed (not a difference)\n",
                         static_cast<const void*>(program->code));
        }
        return;
    }
    std::fprintf(stderr,
                 "STOP: B4S_SRT_VERIFY: SRT walker %p (%s, %zu ops) wrote 0x%08x to flat dword %zu, the interpreter "
                 "0x%08x (on both runs)\n",
                 static_cast<const void*>(program->code), program->pure ? "pure" : "op list",
                 program->pure ? program->pure_ops.size() : program->ops.size(), again[at], at, ref[at]);
    if (program->pure) {
        for (const SrtPureOp& op : program->pure_ops) {
            std::fprintf(stderr, "  op %u count %u src_dw %u dst_dw %u\n", unsigned(op.op), op.count, op.src_dw,
                         op.dst_dw);
        }
    }
    std::abort();
}

} // namespace

void RunSrtProgram(const SrtProgram* program, const uint32_t* user_data, uint32_t* flat_dst) {
    if (program->verify) [[unlikely]] {
        RunVerified(program, user_data, flat_dst);
    } else if (program->pure) {
        RunPure(program->pure_ops.data(), user_data, flat_dst);
    } else {
        RunOps(program, user_data, flat_dst);
    }
}

#if !defined(B4S_SRT_HOST_TEST) || defined(__aarch64__)
// A guest load in the walker faulted: return 0 from it, like the x86 path's `xor reg, reg` patch.
bool SrtWalkerFaultHandler(void* context, void* fault_address) {
    auto* uc = static_cast<ucontext_t*>(context);
    const auto pc = static_cast<uintptr_t>(uc->uc_mcontext.pc);
    if (pc == reinterpret_cast<uintptr_t>(b4s_srt_copy32_insn) || // B4S: the run loops load into w3/x3
        pc == reinterpret_cast<uintptr_t>(b4s_srt_pure_copy64_insn) ||
        pc == reinterpret_cast<uintptr_t>(b4s_srt_pure_copy32_insn)) {
        uc->uc_mcontext.regs[3] = 0;
        uc->uc_mcontext.pc = pc + 4;
        return true;
    }
    if (pc == reinterpret_cast<uintptr_t>(b4s_srt_pure_load64_insn)) { // B4S: the pure walker's table, x4
        uc->uc_mcontext.regs[4] = 0;
        uc->uc_mcontext.pc = pc + 4;
        return true;
    }
    if (pc != reinterpret_cast<uintptr_t>(b4s_srt_load64_insn) && pc != reinterpret_cast<uintptr_t>(b4s_srt_load32_insn)) {
        return false;
    }
    (void)fault_address;
    uc->uc_mcontext.regs[0] = 0;
    uc->uc_mcontext.pc = pc + 4;
    return true;
}
#endif

#ifndef B4S_SRT_HOST_TEST
void RegisterSrtWalkerFaultHandler() {
    static bool registered = false;
    if (!registered) {
        registered = true;
        // Same priority as the x86 walker's handler: after the memory invalidation handler.
        Core::Signals::Instance()->RegisterAccessViolationHandler(SrtWalkerFaultHandler, 1);
    }
}
#endif

} // namespace Shader
