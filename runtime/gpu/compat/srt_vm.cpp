// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: interpreter for the SRT walker bytecode recorded by srt_vm.h (arm64).
#include "srt_vm.h"

#include <cstdio>
#include <cstdlib>
#include <vector>
#ifndef B4S_SRT_HOST_TEST // B4S: tools/bench/srt_vm_test.sh builds this file on a PC
#include <ucontext.h>

#include "core/signals.h"
#endif

extern "C" uint64_t b4s_srt_load64(const void* address);
extern "C" uint32_t b4s_srt_load32(const void* address);
extern "C" uint32_t b4s_srt_copy32(const void* source, void* dest, size_t count);
extern "C" char b4s_srt_load64_insn[], b4s_srt_load32_insn[], b4s_srt_copy32_insn[];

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

struct SrtProgram {
    std::vector<SrtFastOp> ops;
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

} // namespace

const SrtProgram* CompileSrtWalker(const uint8_t* code, size_t size) {
    static const bool enabled = [] {
        const char* env = std::getenv("B4S_SRT_FAST");
        return !(env && env[0] == '0');
    }();
    if (!enabled || !code) {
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

void RunSrtProgram(const SrtProgram* program, const uint32_t* user_data, uint32_t* flat_dst) {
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

#ifndef B4S_SRT_HOST_TEST
namespace {

// A guest load in the walker faulted: return 0 from it, like the x86 path's `xor reg, reg` patch.
bool SrtWalkerFaultHandler(void* context, void* fault_address) {
    auto* uc = static_cast<ucontext_t*>(context);
    const auto pc = static_cast<uintptr_t>(uc->uc_mcontext.pc);
    if (pc == reinterpret_cast<uintptr_t>(b4s_srt_copy32_insn)) { // B4S: the run loop loads into w3
        uc->uc_mcontext.regs[3] = 0;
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

} // namespace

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
