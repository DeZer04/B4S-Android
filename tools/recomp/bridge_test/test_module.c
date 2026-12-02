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

/* 0x1600: an escape without escape_rsp (a contract break: the runtime stops) */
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

/* ---- escapes (ABI 3: b4s_recomp_escape after writing everything back and setting escape_rsp to the
 * function's entry rsp, then return, as the lifter does) ----
 * 0x1e00: rax = rdi * 2, rounding down, ymm3's upper half set, then escapes at 0x3300 (guest code that adds
 * 1000 to rax and returns) */
void g_1e00(B4SRecompCtx *c) {
    const uint64_t entry_rsp = RSP;
    c->gpr[B4S_RAX] = c->gpr[B4S_RDI] * 2;
    c->mxcsr = (c->mxcsr & ~0x6000u) | 0x2000u;
    c->ymm[3].u64[2] = 0x1234;
    c->rip = BASE + 0x3300;
    c->escape_rsp = entry_rsp;
    b4s_recomp_escape(c, BASE + 0x3300);
    return;
}
/* 0x1e10: calls 0x1e00 through b4s_recomp_call (a dispatched frame), then rax += 1 and r8 = ymm4[0] */
void g_1e10(B4SRecompCtx *c) {
    push(c, BASE + 0x1e15);
    c->rip = BASE + 0x1e00;
    b4s_recomp_call(c, BASE + 0x1e00);
    c->gpr[B4S_RAX] += 1;
    c->gpr[B4S_R8] = c->ymm[4].u64[0];
    RET();
}
/* 0x1e30: calls 0x1e00 directly, then rax += 10 and r9 = 0x1e30 (natively: FEX runs only 0x1e00's rest) */
void g_1e30(B4SRecompCtx *c) {
    push(c, BASE + 0x1e35);
    g_1e00(c);
    c->gpr[B4S_RAX] += 10;
    c->gpr[B4S_R9] = 0x1e30;
    RET();
}
/* 0x1e40: dispatches 0x1e30, then rax += 1 */
void g_1e40(B4SRecompCtx *c) {
    push(c, BASE + 0x1e45);
    b4s_recomp_call(c, BASE + 0x1e30);
    c->gpr[B4S_RAX] += 1;
    RET();
}
/* 0x1e50: escapes at 0x3500 (guest code: rax = 7 ; ret 16) */
void g_1e50(B4SRecompCtx *c) {
    c->rip = BASE + 0x3500;
    c->escape_rsp = RSP;
    b4s_recomp_escape(c, BASE + 0x3500);
    return;
}
/* 0x1e60: two stack arguments, dispatches 0x1e50 (which pops them), then rax += 1 */
void g_1e60(B4SRecompCtx *c) {
    RSP -= 16;
    B4S_ST(uint64_t, RSP, 1);
    B4S_ST(uint64_t, RSP + 8, 2);
    push(c, BASE + 0x1e65);
    b4s_recomp_call(c, BASE + 0x1e50);
    c->gpr[B4S_RAX] += 1;
    RET();
}
/* 0x1e70: escapes at 0x3600 (ud2: a fatal trap under FEX, as on the PS4) */
void g_1e70(B4SRecompCtx *c) {
    c->rip = BASE + 0x3600;
    c->escape_rsp = RSP;
    b4s_recomp_escape(c, BASE + 0x3600);
    return;
}
/* 0x1e80: push rbx ; rbx = 0x1234 ; escape at 0x3700 (guest code: pop rbx ; rax = 0x77 ; ret): the escape
 * happens below the entry rsp */
void g_1e80(B4SRecompCtx *c) {
    const uint64_t entry_rsp = RSP;
    push(c, c->gpr[B4S_RBX]);
    c->gpr[B4S_RBX] = 0x1234;
    c->rip = BASE + 0x3700;
    c->escape_rsp = entry_rsp;
    b4s_recomp_escape(c, BASE + 0x3700);
    return;
}
/* 0x1f00: guest code 0x3400 under FEX (it calls 0x1e00 through its patched entry, which escapes), then
 * rax += 1 */
void g_1f00(B4SRecompCtx *c) {
    push(c, BASE + 0x1f05);
    c->rip = BASE + 0x3400;
    b4s_recomp_call(c, BASE + 0x3400);
    c->gpr[B4S_RAX] += 1;
    RET();
}

/* ---- x87 (ABI 2): 0x2000 returns fcw in rax, the tags in rdx, st(0)'s low 8 bytes in r8 and TOP in r9, pops
 * st(0) and resets the control word */
void g_2000(B4SRecompCtx *c) {
    const unsigned top = (c->x87.fsw >> 11) & 7;
    uint64_t st0;
    memcpy(&st0, c->x87.r[top], 8);
    c->gpr[B4S_RAX] = c->x87.fcw;
    c->gpr[B4S_RDX] = c->x87.ftw;
    c->gpr[B4S_R8] = st0;
    c->gpr[B4S_R9] = top;
    c->x87.ftw &= (uint8_t)~(1u << top);
    c->x87.fsw = (uint16_t)((c->x87.fsw & ~0x3800u) | (((top + 1) & 7) << 11));
    c->x87.fcw = 0x037F;
    RET();
}

/* ---- patched variants: 0x2100 (the image has variant B's bytes), 0x2200 (no candidate matches: FEX),
 * 0x2300 (the original bytes) ---- */
void g_2100(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0x2100; RET(); }
void g_2100_pa(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0xA; RET(); }
void g_2100_pb(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0xB; RET(); }
void g_2200_pa(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0x22A; RET(); }
void g_2200_pb(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0x22B; RET(); }
void g_2300(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0x2300; RET(); }
void g_2300_pa(B4SRecompCtx *c) { c->gpr[B4S_RAX] = 0x23A; RET(); }

/* 0x2400: as 0x1200 (call rdx, then rax += 1), but through a context whose runtime is NULL: the bridge
 * falls back to the calling thread's data */
void g_2400(B4SRecompCtx *c) {
    void *const runtime = c->runtime;
    c->runtime = 0;
    push(c, BASE + 0x2403);
    b4s_recomp_call(c, c->gpr[B4S_RDX]);
    c->runtime = runtime;
    c->gpr[B4S_RAX] += 1;
    RET();
}

/* ---- host wrappers (b4s_recomp_bridge_wrap): the test wraps 0x2500 ----
 * 0x2500: rax = rdi * 3 + 1 (noinline: a lifted function this small would be inlined into its caller, the
 * real wrapped one, the 1,680-byte executor 0xdbf170, is not) */
__attribute__((noinline)) void g_2500(B4SRecompCtx *c) {
    c->gpr[B4S_RAX] = c->gpr[B4S_RDI] * 3 + 1;
    RET();
}
/* 0x2580: calls 0x2500 directly (a bl the bridge redirects to the wrapper on arm64), then rax += 1000 */
void g_2580(B4SRecompCtx *c) {
    push(c, BASE + 0x2585);
    g_2500(c);
    c->gpr[B4S_RAX] += 1000;
    RET();
}

#ifndef B4S_RECOMP_VARIANT_DEFINED
#define B4S_RECOMP_VARIANT_DEFINED
typedef struct B4SRecompVariant {
    uint64_t image_offset;
    uint32_t size;
    uint32_t fnv1a;
    void (*fn)(B4SRecompCtx *c);
    const char *label;
} B4SRecompVariant;
#endif
#define FNV_91 0x6ccf2965u /* 32 bytes of 0x91 */
#define FNV_92 0x7cf21bc5u /* 32 bytes of 0x92 */
const B4SRecompVariant b4s_recomp_variants[] = {
    {0x2100, 32, FNV_92, g_2100_pa, "patch A"}, {0x2100, 32, FNV_91, g_2100_pb, "patch B"},
    {0x2200, 32, FNV_91, g_2200_pb, "patch B"}, {0x2200, 32, FNV_92, g_2200_pa, "patch A"},
    {0x2300, 32, FNV_92, g_2300_pa, "patch A"}, {0, 0, 0, 0, 0}};

#define NOP32 0x7d1efe45u /* FNV-1a 32 of 32 bytes of 0x90 */
const B4SRecompEntry b4s_recomp_table[] = {
    {0x1000, g_1000}, {0x1100, g_1100}, {0x1200, g_1200}, {0x1300, g_1300}, {0x1400, g_1400}, {0x1500, g_1500},
    {0x1550, g_1550}, {0x1600, g_1600}, {0x1700, g_1700}, {0x1800, g_1800}, {0x1900, g_1900}, {0x1a00, g_1a00},
    {0x1b00, g_1b00}, {0x1c00, g_1c00}, {0x1d00, g_1d00}, {0x1e00, g_1e00}, {0x1e10, g_1e10}, {0x1e30, g_1e30},
    {0x1e40, g_1e40}, {0x1e50, g_1e50}, {0x1e60, g_1e60}, {0x1e70, g_1e70}, {0x1e80, g_1e80}, {0x1f00, g_1f00},
    {0x2000, g_2000},
    {0x2100, g_2100}, {0x2300, g_2300}, {0x2400, g_2400}, {0x2500, g_2500}, {0x2580, g_2580}, {0, 0}};
const B4SRecompSrcInfo b4s_recomp_src[] = {
    {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32},
    {32, NOP32}, {32, ~NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {3, 0}, {32, NOP32},
    {8, 0x238f9a65u}, {8, 0x238f9a65u}, {8, 0x238f9a65u}, {8, 0x238f9a65u}, {8, 0x238f9a65u}, {8, 0x238f9a65u},
    {8, 0x238f9a65u}, {8, 0x238f9a65u}, {8, 0x238f9a65u}, {32, NOP32}, {32, NOP32}, {32, NOP32}, {32, NOP32},
    {32, NOP32}, {32, NOP32}};
const unsigned b4s_recomp_abi = B4S_RECOMP_ABI;
