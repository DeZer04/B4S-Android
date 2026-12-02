/* tools/recomp/bridge_test: a hand-written module in the shape of the lifter's output (b4s_recomp.h), for
 * the bridge test (test_bridge.cpp). Built like a real module by tools/recomp/build_module.sh (TARGET=host,
 * loaded with dlopen), or linked into the test binary (arm64 under qemu). The fake image the test maps at
 * B4S_RECOMP_IMAGE_BASE has, at each function's offset, 32 bytes of nop (0x90); PLT stubs at 0x4000. */
#include "b4s_recomp.h"

#ifndef B4S_RECOMP_SRC_INFO_DEFINED
#define B4S_RECOMP_SRC_INFO_DEFINED
typedef struct B4SRecompSrcInfo {
    uint32_t size;
    uint32_t fnv1a;
} B4SRecompSrcInfo;
#endif

#define BASE B4S_RECOMP_IMAGE_BASE
#define RSP (c->gpr[B4S_RSP])
static inline void push(B4SRecompCtx *c, uint64_t v) {
    RSP -= 8;
    B4S_ST(uint64_t, RSP, v);
}
#define RET() \
    do {      \
        RSP += 8; \
        return; \
    } while (0)

/* 0x1000: rax = rdi + rsi; ZF from the result (a leaf) */
void g_1000(B4SRecompCtx *c) {
    c->gpr[B4S_RAX] = c->gpr[B4S_RDI] + c->gpr[B4S_RSI];
    c->rflags = (c->rflags & ~(uint64_t)B4S_ZF) | (c->gpr[B4S_RAX] ? 0 : B4S_ZF);
    RET();
}

/* 0x1100: call 0x1000 (a direct C call), then rax *= 2 */
void g_1100(B4SRecompCtx *c) {
    push(c, BASE + 0x1105);
    g_1000(c);
    c->gpr[B4S_RAX] *= 2;
    RET();
}

/* 0x1200: call rdx (indirect: b4s_recomp_call), then rax += 1 */
void g_1200(B4SRecompCtx *c) {
    const uint64_t target = c->gpr[B4S_RDX];
    push(c, BASE + 0x1203);
    b4s_recomp_call(c, target);
    c->gpr[B4S_RAX] += 1;
    RET();
}

/* 0x1300: sum10(1, ..., 10) through the PLT stub at 0x4000 (args 7-10 on the stack) */
void g_1300(B4SRecompCtx *c) {
    RSP -= 32;
    for (int i = 0; i < 4; ++i) B4S_ST(uint64_t, RSP + 8 * i, 7 + i);
    c->gpr[B4S_RDI] = 1;
    c->gpr[B4S_RSI] = 2;
    c->gpr[B4S_RDX] = 3;
    c->gpr[B4S_RCX] = 4;
    c->gpr[B4S_R8] = 5;
    c->gpr[B4S_R9] = 6;
    push(c, BASE + 0x1320);
    b4s_recomp_call(c, BASE + 0x4000);
    RSP += 32;
    RET();
}

/* 0x1400: xmm8 = fadd(xmm0, xmm1) (PLT 0x4010), then pair(rax = rdi) (PLT 0x4020): rax, rdx */
void g_1400(B4SRecompCtx *c) {
    push(c, BASE + 0x1410);
    b4s_recomp_call(c, BASE + 0x4010);
    c->ymm[8].u64[0] = c->ymm[0].u64[0];
    push(c, BASE + 0x1420);
    b4s_recomp_call(c, BASE + 0x4020);
    RET();
}

/* 0x1500: guest code under FEX (0x3000 through the PLT stub at 0x4030), then rax += 100 and r8 = rflags */
void g_1500(B4SRecompCtx *c) {
    push(c, BASE + 0x1510);
    b4s_recomp_call(c, BASE + 0x4030);
    c->gpr[B4S_RAX] += 100;
    c->gpr[B4S_R8] = c->rflags;
    RET();
}

/* 0x1550: guest code with two stack arguments (0x3100, a direct target): rax = 40 + 2 */
void g_1550(B4SRecompCtx *c) {
    RSP -= 16;
    B4S_ST(uint64_t, RSP, 40);
    B4S_ST(uint64_t, RSP + 8, 2);
    push(c, BASE + 0x1560);
    b4s_recomp_call(c, BASE + 0x3100);
    RSP += 16;
    RET();
}

/* 0x1600: an escape (the runtime stops) */
void g_1600(B4SRecompCtx *c) {
    b4s_recomp_escape(c, BASE + 0x1610);
}

/* 0x1700: ldmxcsr with rounding down */
void g_1700(B4SRecompCtx *c) {
    c->mxcsr = (c->mxcsr & ~0x6000u) | 0x2000u;
    RET();
}

/* 0x1800: its bytes differ from what the module says it was lifted from (the entry stays under FEX) */
void g_1800(B4SRecompCtx *c) {
    c->gpr[B4S_RAX] = 0x1800;
    RET();
}

/* 0x1900: the PLT stub at 0x4040 leads to 0x1000, a recompiled function */
void g_1900(B4SRecompCtx *c) {
    push(c, BASE + 0x1910);
    b4s_recomp_call(c, BASE + 0x4040);
    RET();
}

/* 0x1a00: writes the upper half of ymm3 */
void g_1a00(B4SRecompCtx *c) {
    c->ymm[3].u64[2] = 0xDEAD0003;
    c->ymm[3].u64[3] = 0xBEEF0003;
    RET();
}

/* 0x1b00: ret 16 (callee pops its stack arguments) */
void g_1b00(B4SRecompCtx *c) {
    c->gpr[B4S_RAX] = 0x1b00;
    RSP += 8 + 16;
}

/* 0x1c00: three bytes long (too small for the 5-byte entry patch) */
void g_1c00(B4SRecompCtx *c) {
    c->gpr[B4S_RAX] = 0;
    RET();
}

/* 0x1d00: call the linked libc's strcasecmp export at 0x3200 (rdi, rsi): the host's libc, not FEX */
void g_1d00(B4SRecompCtx *c) {
    push(c, BASE + 0x1d10);
    b4s_recomp_call(c, BASE + 0x3200);
    RET();
}

#define NOP32 0x7d1efe45u /* FNV-1a 32 of 32 bytes of 0x90 */
const B4SRecompEntry b4s_recomp_table[] = {
    {0x1000, g_1000}, {0x1100, g_1100}, {0x1200, g_1200}, {0x1300, g_1300}, {0x1400, g_1400}, {0x1500, g_1500},
    {0x1550, g_1550}, {0x1600, g_1600}, {0x1700, g_1700}, {0x1800, g_1800}, {0x1900, g_1900}, {0x1a00, g_1a00},
    {0x1b00, g_1b00}, {0x1c00, g_1c00}, {0x1d00, g_1d00}, {0, 0}};
const B4SRecompSrcInfo b4s_recomp_src[] = {
    {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32},     {32, NOP32}, {32, NOP32},
    {32, NOP32}, {32, NOP32}, {32, ~NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {3, 0}, {32, NOP32}};
const unsigned b4s_recomp_abi = B4S_RECOMP_ABI;
