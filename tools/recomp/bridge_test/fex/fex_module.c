/* tools/recomp/bridge_test/fex: a hand-written module in the lifter's shape (b4s_recomp.h, ABI 2) for the FEX
 * harness: lifts of fex_guest.S's f_add, f_escape and cave_fn, and native-only loops that cross into FEX, the
 * HLE path or the bridge's dispatch N times (rdi = N), for counting instructions per crossing. */
#include "b4s_recomp.h"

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

void g_1000(B4SRecompCtx *c) { /* f_add */
    c->gpr[B4S_RAX] = c->gpr[B4S_RDI] + c->gpr[B4S_RSI];
    RET();
}

void g_1100(B4SRecompCtx *c) { /* f_escape: as if 0x1180 were something the lifter cannot translate */
    c->gpr[B4S_RAX] = c->gpr[B4S_RDI] * 2;
    c->rip = BASE + 0x1180;
    c->escape_rsp = RSP; /* ABI 3: the entry rsp (nothing pushed yet) */
    b4s_recomp_escape(c, BASE + 0x1180);
    return;
}

/* N native -> FEX crossings: rax = g_inc(g_inc(...)) */
void g_4000(B4SRecompCtx *c) {
    const uint64_t n = c->gpr[B4S_RDI];
    uint64_t v = 0;
    for (uint64_t i = 0; i < n; ++i) {
        c->gpr[B4S_RDI] = v;
        push(c, BASE + 0x4010);
        c->rip = BASE + 0x3000;
        b4s_recomp_call(c, BASE + 0x3000);
        v = c->gpr[B4S_RAX];
    }
    c->gpr[B4S_RAX] = v;
    RET();
}

/* N HLE calls from native code: rsi = the stub of a host function x -> x + 1 */
void g_4100(B4SRecompCtx *c) {
    const uint64_t n = c->gpr[B4S_RDI], stub = c->gpr[B4S_RSI];
    uint64_t v = 0;
    for (uint64_t i = 0; i < n; ++i) {
        c->gpr[B4S_RDI] = v;
        push(c, BASE + 0x4110);
        c->rip = stub;
        b4s_recomp_call(c, stub);
        v = c->gpr[B4S_RAX];
    }
    c->gpr[B4S_RAX] = v;
    RET();
}

/* N native calls through b4s_recomp_call (the dispatch with its frame record) */
void g_4200(B4SRecompCtx *c) {
    const uint64_t n = c->gpr[B4S_RDI];
    uint64_t v = 0;
    for (uint64_t i = 0; i < n; ++i) {
        c->gpr[B4S_RDI] = v;
        c->gpr[B4S_RSI] = 1;
        push(c, BASE + 0x4210);
        c->rip = BASE + 0x1000;
        b4s_recomp_call(c, BASE + 0x1000);
        v = c->gpr[B4S_RAX];
    }
    c->gpr[B4S_RAX] = v;
    RET();
}

/* N direct native calls (the baseline for g_4200) */
void g_4300(B4SRecompCtx *c) {
    const uint64_t n = c->gpr[B4S_RDI];
    uint64_t v = 0;
    for (uint64_t i = 0; i < n; ++i) {
        c->gpr[B4S_RDI] = v;
        c->gpr[B4S_RSI] = 1;
        push(c, BASE + 0x4310);
        g_1000(c);
        v = c->gpr[B4S_RAX];
    }
    c->gpr[B4S_RAX] = v;
    RET();
}

/* x87: rax = st(0)'s mantissa, rdx = fcw, r8 = tags; st(0) becomes 2.0 */
void g_4400(B4SRecompCtx *c) {
    const unsigned top = (c->x87.fsw >> 11) & 7;
    uint64_t mantissa;
    memcpy(&mantissa, c->x87.r[top], 8);
    c->gpr[B4S_RAX] = mantissa;
    c->gpr[B4S_RDX] = c->x87.fcw;
    c->gpr[B4S_R8] = c->x87.ftw;
    static const uint8_t two[10] = {0, 0, 0, 0, 0, 0, 0, 0x80, 0x00, 0x40};
    memcpy(c->x87.r[top], two, 10);
    RET();
}

/* dispatches f_escape (which escapes), then rax += 1 */
void g_4500(B4SRecompCtx *c) {
    push(c, BASE + 0x4510);
    c->rip = BASE + 0x1100;
    b4s_recomp_call(c, BASE + 0x1100);
    c->gpr[B4S_RAX] += 1;
    RET();
}

/* ymm and mxcsr from FEX: rax = ymm3's top quadword, ymm4 = {mxcsr, 0x4444...45, ...46, ...47}, rounding to nearest */
void g_4600(B4SRecompCtx *c) {
    c->gpr[B4S_RAX] = c->ymm[3].u64[3];
    c->gpr[B4S_RDX] = c->mxcsr;
    c->ymm[4].u64[0] = c->mxcsr; /* what FEX's ldmxcsr left */
    for (int i = 1; i < 4; ++i) c->ymm[4].u64[i] = 0x4444444444444444ull + (uint64_t)i;
    c->mxcsr = 0x1F80;
    RET();
}

/* cave_fn as the lifter lifts a patched variant whose bytes jump into a code cave (B4S, 2026-12-06,
 * docs/research/crash-evm014.md; the font canary's 0xc32cf2 in g_c328e0_p574619f6): the jmp out of the function
 * is taken for a tail jump through b4s_recomp_call, with the function's frame still on the stack. */
void g_5000(B4SRecompCtx *c) {
    push(c, c->gpr[B4S_RBP]);          /* push rbp */
    c->gpr[B4S_RBP] = RSP;             /* mov rbp, rsp */
    RSP -= 32;                         /* sub rsp, 32 */
    c->gpr[B4S_RAX] = c->gpr[B4S_RDI]; /* mov rax, rdi */
    c->rip = BASE + 0x5400;            /* 0x500b: jmp 0x5400 */
    b4s_recomp_call(c, BASE + 0x5400);
}

/* jt_fn as the lifter lifts a function whose jump table it could not resolve (B4S, 2026-12-08,
 * docs/research/crash-decodeproc-2026-12-08.md; 0xd845f0 and 0xd846f8 in g_d84090): the in-body jmp rax is taken
 * for a tail call through b4s_recomp_call, with the function's frame still on the stack. */
void g_6000(B4SRecompCtx *c) {
    push(c, c->gpr[B4S_RBP]);                                 /* push rbp */
    c->gpr[B4S_RBP] = RSP;                                    /* mov rbp, rsp */
    push(c, c->gpr[B4S_RBX]);                                 /* push rbx */
    RSP -= 24;                                                /* sub rsp, 24 */
    B4S_ST(uint64_t, RSP, 0);                                 /* mov qword ptr [rsp], 0 */
    c->gpr[B4S_RBX] = c->gpr[B4S_RDI];                        /* mov rbx, rdi */
    const uint64_t table = BASE + 0x60c0;                     /* lea rsi, [rip + jt_table] */
    c->gpr[B4S_RSI] = table;
    int32_t rel;                                              /* movsxd rax, dword ptr [rsi + rax*4] ; add rax, rsi */
    memcpy(&rel, (const void *)(uintptr_t)(table + 4 * (c->gpr[B4S_RDI] & 3)), 4);
    const uint64_t t = table + (uint64_t)(int64_t)rel;
    c->gpr[B4S_RAX] = t;
    c->rip = t;                                               /* jmp rax: taken for a tail call */
    b4s_recomp_call(c, t);
}

const B4SRecompEntry b4s_recomp_table[] = {{0x1000, g_1000}, {0x1100, g_1100}, {0x4000, g_4000}, {0x4100, g_4100},
                                           {0x4200, g_4200}, {0x4300, g_4300}, {0x4400, g_4400}, {0x4500, g_4500},
                                           {0x4600, g_4600}, {0x5000, g_5000}, {0x6000, g_6000}, {0, 0}};
const unsigned b4s_recomp_abi = B4S_RECOMP_ABI;
