// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: the SRT walker without x86 code generation.
//
// On x86-64 the flatten-extended-userdata pass emits a small x86 program per shader with xbyak
// (shader_recompiler/ir/passes/flatten_extended_userdata_pass.cpp). On arm64 this header provides
// the subset of the Xbyak API that pass uses; instead of machine code it records a bytecode with
// the same x86 semantics (32-bit ops zero-extend, shifts mask the count to 5 bits, cmova/cmovb on
// unsigned compares, a push/pop stack), which RunSrtWalker() interprets. The pass itself is
// unchanged, and the pipeline cache still stores the walker as a byte blob (RegisterWalkerCode).
//
// Guest memory reads go through fault-tolerant loads (srt_vm_loads.S): a read of an unmapped
// address returns 0, as the x86 path patches a faulting load into `xor reg, reg`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include "srt_walker_ref.h"

namespace Xbyak {

enum class Kind : uint8_t { None, Reg, Imm, Mem };
// Register file of the walker: rdi (current table), rsi (flat_dst), r10, rcx, rdx, rsp (stack).
enum RegId : uint8_t { RDI, RSI, R10, RCX, RDX, RSP, NUM_REGS };

struct Reg {
    RegId id;
    uint8_t bits;
    constexpr bool operator==(const Reg& o) const { return id == o.id && bits == o.bits; }
    constexpr bool operator!=(const Reg& o) const { return !(*this == o); }
};
struct Reg8 : Reg {};
struct Reg32 : Reg {
    constexpr Reg cvt64() const { return Reg{id, 64}; }
};
struct Reg64 : Reg {
    constexpr Reg cvt64() const { return *this; }
};

struct RegExp {
    RegId base;
    bool has_index;
    RegId index;
    int64_t disp;
};
constexpr RegExp operator+(const Reg& base, int64_t disp) { return {base.id, false, RSP, disp}; }
constexpr RegExp operator+(const Reg& base, uint32_t disp) { return {base.id, false, RSP, int64_t(disp)}; }
constexpr RegExp operator+(const Reg& base, int disp) { return {base.id, false, RSP, int64_t(disp)}; }
constexpr RegExp operator+(const Reg& base, const Reg& index) { return {base.id, true, index.id, 0}; }

struct Address {
    RegExp exp;
    uint8_t bits; // 0 = size taken from the register operand
};
struct AddressFrame {
    uint8_t bits;
    constexpr Address operator[](const RegExp& e) const { return {e, bits}; }
    constexpr Address operator[](const Reg& r) const { return {{r.id, false, RSP, 0}, bits}; }
};

namespace util {
inline constexpr Reg64 rdi{{RDI, 64}}, rsi{{RSI, 64}}, r10{{R10, 64}}, rcx{{RCX, 64}}, rdx{{RDX, 64}}, rsp{{RSP, 64}};
inline constexpr Reg32 r10d{{R10, 32}}, ecx{{RCX, 32}}, edx{{RDX, 32}};
inline constexpr Reg8 cl{{RCX, 8}};
inline constexpr AddressFrame ptr{0}, dword{32}, qword{64};
} // namespace util

// One recorded instruction. Plain bytes, so a walker can be copied into the pipeline cache.
enum class Op : uint8_t {
    Ret, Mov, Push, Pop, Add, Sub, Neg, Not, Imul, Imul3, Shl, Shr, And, Or, Xor, Cmp, Cmova, Cmovb, Dec,
    // mov r32, [rdi + src.value]; mov [rsi + imm3], r32 (dst: the register), fused by mov() below:
    // most of a walker copies SRT dwords into the flat buffer this way.
    CopyGuest32,
};
struct Operand {
    Kind kind;
    uint8_t bits;
    RegId reg;   // Reg: the register; Mem: the base register
    RegId index; // Mem: index register when has_index
    uint8_t has_index;
    uint8_t pad[3];
    int64_t value; // Imm: the immediate; Mem: the displacement
};
struct Insn {
    Op op;
    uint8_t pad[7];
    Operand dst, src;
    int64_t imm3; // third operand of imul reg, reg, imm
};
static_assert(sizeof(Insn) % 8 == 0);

class CodeGenerator {
public:
    explicit CodeGenerator(size_t size) : capacity(size), buffer(new uint8_t[size]) {}

    const uint8_t* getCurr() const { return buffer.get() + used; }
    template <class T>
    T getCurr() const { return T(getCurr()); }
    size_t getSize() const { return used; }
    void ready() {}
    void db(const uint8_t* data, size_t size) { Append(data, size); }

    void ret() { Emit(Op::Ret, {}, {}); }
    void mov(const Reg& d, const Reg& s) { Emit(Op::Mov, R(d), R(s)); }
    void mov(const Reg& d, uint64_t imm) { Emit(Op::Mov, R(d), I(int64_t(imm))); }
    void mov(const Reg& d, const Address& s) { Emit(Op::Mov, R(d), M(s, d.bits)); }
    void mov(const Address& d, const Reg& s) {
        // A store of the register the previous instruction loaded from the guest table: one
        // CopyGuest32. Walkers are straight-line code, so the pair always runs together.
        if (used >= sizeof(Insn) && s.bits == 32 && (d.bits == 0 || d.bits == 32) && d.exp.base == RSI &&
            !d.exp.has_index) {
            auto* last = reinterpret_cast<Insn*>(buffer.get() + used - sizeof(Insn));
            if (last->op == Op::Mov && last->dst.kind == Kind::Reg && last->dst.reg == s.id &&
                last->dst.bits == 32 && last->src.kind == Kind::Mem && last->src.reg == RDI &&
                !last->src.has_index && last->src.bits == 32) {
                last->op = Op::CopyGuest32;
                last->imm3 = d.exp.disp;
                return;
            }
        }
        Emit(Op::Mov, M(d, s.bits), R(s));
    }
    void push(const Reg& r) { Emit(Op::Push, R(r), {}); }
    void pop(const Reg& r) { Emit(Op::Pop, R(r), {}); }
    void add(const Reg& d, int64_t imm) { Emit(Op::Add, R(d), I(imm)); }
    void add(const Reg& d, const Address& s) { Emit(Op::Add, R(d), M(s, d.bits)); }
    void sub(const Reg& d, int64_t imm) { Emit(Op::Sub, R(d), I(imm)); }
    void neg(const Reg& d) { Emit(Op::Neg, R(d), {}); }
    void not_(const Reg& d) { Emit(Op::Not, R(d), {}); }
    void dec(const Reg& d) { Emit(Op::Dec, R(d), {}); }
    void imul(const Reg& d, const Reg& s, int64_t imm) { Emit(Op::Imul3, R(d), R(s), imm); }
    void imul(const Reg& d, const Address& s) { Emit(Op::Imul, R(d), M(s, d.bits)); }
    void shl(const Reg& d, int64_t imm) { Emit(Op::Shl, R(d), I(imm)); }
    void shl(const Reg& d, const Reg8& c) { Emit(Op::Shl, R(d), R(c)); }
    void shr(const Reg& d, int64_t imm) { Emit(Op::Shr, R(d), I(imm)); }
    void shr(const Reg& d, const Reg8& c) { Emit(Op::Shr, R(d), R(c)); }
    void shr(const Address& d, const Reg8& c) { Emit(Op::Shr, M(d, 32), R(c)); }
    void and_(const Reg& d, int64_t imm) { Emit(Op::And, R(d), I(imm)); }
    void and_(const Reg& d, const Reg& s) { Emit(Op::And, R(d), R(s)); }
    void and_(const Reg& d, const Address& s) { Emit(Op::And, R(d), M(s, d.bits)); }
    void and_(const Address& d, const Reg& s) { Emit(Op::And, M(d, s.bits), R(s)); }
    void or_(const Reg& d, int64_t imm) { Emit(Op::Or, R(d), I(imm)); }
    void or_(const Reg& d, const Address& s) { Emit(Op::Or, R(d), M(s, d.bits)); }
    void xor_(const Reg& d, int64_t imm) { Emit(Op::Xor, R(d), I(imm)); }
    void xor_(const Reg& d, const Address& s) { Emit(Op::Xor, R(d), M(s, d.bits)); }
    void cmp(const Reg& d, const Reg& s) { Emit(Op::Cmp, R(d), R(s)); }
    void cmp(const Reg& d, const Address& s) { Emit(Op::Cmp, R(d), M(s, d.bits)); }
    void cmova(const Reg& d, const Reg& s) { Emit(Op::Cmova, R(d), R(s)); }
    void cmova(const Reg& d, const Address& s) { Emit(Op::Cmova, R(d), M(s, d.bits)); }
    void cmovb(const Reg& d, const Reg& s) { Emit(Op::Cmovb, R(d), R(s)); }
    void cmovb(const Reg& d, const Address& s) { Emit(Op::Cmovb, R(d), M(s, d.bits)); }

private:
    static Operand R(const Reg& r) { return {Kind::Reg, r.bits, r.id, RSP, 0, {}, 0}; }
    static Operand I(int64_t v) { return {Kind::Imm, 64, RSP, RSP, 0, {}, v}; }
    static Operand M(const Address& a, uint8_t reg_bits) {
        return {Kind::Mem, a.bits ? a.bits : reg_bits, a.exp.base, a.exp.index, uint8_t(a.exp.has_index), {}, a.exp.disp};
    }
    void Emit(Op op, Operand d, Operand s, int64_t imm3 = 0) {
        Insn insn{};
        insn.op = op;
        insn.dst = d;
        insn.src = s;
        insn.imm3 = imm3;
        Append(reinterpret_cast<const uint8_t*>(&insn), sizeof insn);
    }
    void Append(const uint8_t* data, size_t size);

    size_t capacity;
    size_t used = 0;
    std::unique_ptr<uint8_t[]> buffer;
};

} // namespace Xbyak
