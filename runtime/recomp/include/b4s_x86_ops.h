/* B4S static recompilation: x86 semantics helpers for the lifter's generated C (tools/recomp/lifter).
 * Owned by the lifter (agent LIFT); the contract itself is b4s_recomp.h.
 *
 * Everything here is static inline and has the exact x86-64 result for every input the lifter passes
 * (flags are computed in the generated code; see tools/recomp/lifter/flags.py). Known differences from
 * the hardware are listed in tools/recomp/lifter/README.md (NaN sign/payload of NaNs *created* by an
 * invalid operation: x86 makes the negative default NaN 0xFFC00000, ARM the positive 0x7FC00000).
 *
 * Required compiler flags for the generated code (both targets):
 *   -O2 -fno-strict-aliasing -ffp-contract=off -fno-math-errno -fwrapv
 * (-ffp-contract=off: no fused multiply-add, x86 SSE rounds every operation; the pragmas below repeat it).
 * The guest MXCSR is assumed to be the default (round to nearest, no FTZ/DAZ): the v1.02 eboot contains no
 * ldmxcsr/vldmxcsr (the lifter has no handler for them, so one would show up as an escape in coverage.md).
 */
#ifndef B4S_X86_OPS_H
#define B4S_X86_OPS_H

#include "b4s_recomp.h"

#include <stdint.h>
#include <string.h>

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
/* guest code may access literal small addresses (null-pointer writes on purpose, dead paths): GCC's
 * object-size diagnostics treat those as host pointers into nothing */
#pragma GCC diagnostic ignored "-Warray-bounds"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif

#define B4S_IMG(off) (B4S_RECOMP_IMAGE_BASE + (uint64_t)(off))

/* Integer (GPR) guest memory accesses of the generated code. x86 allows any alignment, but under TSO
 * B4S_LD/B4S_ST are acquire/release atomics, which fault on a misaligned address on arm64 without LSE2
 * (Cortex-A78/A55). B4S_LDX/B4S_STX keep B4S_LD/B4S_ST (the contract's ordering policy) for naturally
 * aligned addresses and otherwise do a plain unaligned access with the matching fence: acquire after a
 * load, release before a store (FEX's "half barrier" for unaligned TSO accesses). The branch is
 * predictable; byte accesses have no check. With B4S_RECOMP_TSO=0 both paths are plain. */
#if B4S_RECOMP_TSO
#define B4S_FENCE_ACQ() __atomic_thread_fence(__ATOMIC_ACQUIRE)
#define B4S_FENCE_REL() __atomic_thread_fence(__ATOMIC_RELEASE)
#else
#define B4S_FENCE_ACQ() ((void)0)
#define B4S_FENCE_REL() ((void)0)
#endif
#ifndef B4S_LDX
#define B4S_LDX(T, addr) __extension__({ \
    uint64_t b4s_xa_ = (uint64_t)(addr); T b4s_xv_; \
    if (__builtin_expect((b4s_xa_ & (sizeof(T) - 1)) == 0, 1)) b4s_xv_ = B4S_LD(T, b4s_xa_); \
    else { memcpy(&b4s_xv_, B4S_PTR(const void, b4s_xa_), sizeof(T)); B4S_FENCE_ACQ(); } \
    b4s_xv_; })
#define B4S_STX(T, addr, v) ((void)__extension__({ \
    uint64_t b4s_xa_ = (uint64_t)(addr); T b4s_xv_ = (T)(v); \
    if (__builtin_expect((b4s_xa_ & (sizeof(T) - 1)) == 0, 1)) B4S_ST(T, b4s_xa_, b4s_xv_); \
    else { B4S_FENCE_REL(); memcpy(B4S_PTR(void, b4s_xa_), &b4s_xv_, sizeof(T)); } }))
#endif

/* Hot/cold functions (lift.py --hot): hot ones in .text.hot at the build's -O2, cold ones in .text.unlikely.
 * B4S_COLD_MODE: 0 plain -O2 (default), 1 cold attribute (clang: optsize, like -Os), 2 cold + minsize (like
 * -Oz). Modes 1 and 2 are NOT safe with clang 18 / NDK r28c clang 19: under optsize the SLP vectorizer turns a
 * B4SVec write-back into a `store <3 x i32>` whose lanes 1-2 the backend drops (x86 and arm64; difftest
 * 29c3a0, 18c1c0: c->ymm[2] bytes 4..11 not written). -fno-slp-vectorize avoids it. */
#ifndef B4S_COLD_MODE
#define B4S_COLD_MODE 0
#endif
#ifndef B4S_HOT
#define B4S_HOT __attribute__((hot))
#if B4S_COLD_MODE == 0
#define B4S_COLD
#elif B4S_COLD_MODE == 1 || !defined(__clang__)
#define B4S_COLD __attribute__((cold))
#else
#define B4S_COLD __attribute__((cold, minsize))
#endif
#endif

/* Stack slots: base rsp (B4S_LDS/B4S_STS; FEX treats these as non-TSO) and base rbp in functions with the
 * push rbp; mov rbp, rsp prologue that never reassign rbp (B4S_LDF/B4S_STF, frame locals; FEX keeps those
 * TSO). Both default to the alignment-safe TSO path; a runtime that knows a class is thread-private can
 * define it as plain (memcpy) accesses before including this header (tools/recomp/build_module.sh
 * STACK_TSO=0 does that for B4S_LDS/B4S_STS). */
#ifndef B4S_LDS
#define B4S_LDS(T, addr) B4S_LDX(T, addr)
#define B4S_STS(T, addr, v) B4S_STX(T, addr, v)
#endif
#ifndef B4S_LDF
#define B4S_LDF(T, addr) B4S_LDX(T, addr)
#define B4S_STF(T, addr, v) B4S_STX(T, addr, v)
#endif

/* Tail jump to another generated function: a guaranteed tail call where the compiler supports it, so a
 * chain of tail jumps cannot grow the host stack even without optimization. */
#if defined(__clang__) && defined(__has_attribute)
#if __has_attribute(musttail)
#define B4S_TAILCALL(call) do { __attribute__((musttail)) return call; } while (0)
#endif
#endif
#ifndef B4S_TAILCALL
#define B4S_TAILCALL(call) do { call; return; } while (0)
#endif

#define B4S_INL static inline __attribute__((always_inline, unused))

/* ---------------------------------------------------------------------------------------------------- */
/* integer                                                                                                */
B4S_INL uint64_t b4s_pf(uint64_t r) { return !__builtin_parity((unsigned)(r & 0xff)); }

B4S_INL uint64_t b4s_mask(unsigned w) { return w >= 64 ? ~0ull : ((1ull << w) - 1); }

B4S_INL uint64_t b4s_rol(uint64_t a, unsigned n, unsigned w)
{
    if (!n) return a;
    return ((a << n) | (a >> (w - n))) & b4s_mask(w);
}

B4S_INL uint64_t b4s_ror(uint64_t a, unsigned n, unsigned w)
{
    if (!n) return a;
    return ((a >> n) | (a << (w - n))) & b4s_mask(w);
}

/* BMI1 bextr: start = ctl[7:0], length = ctl[15:8] */
B4S_INL uint64_t b4s_bextr(uint64_t src, uint64_t ctl, unsigned w)
{
    unsigned start = ctl & 0xff, len = (ctl >> 8) & 0xff;
    if (start >= w) return 0;
    uint64_t v = src >> start;
    if (len < 64) v &= (1ull << len) - 1;
    return v & b4s_mask(w);
}

B4S_INL uint32_t b4s_crc32c(uint32_t crc, uint64_t v, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++) {
        crc ^= (uint8_t)(v >> (8 * i));
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1)));
    }
    return crc;
}

/* 16-bit shld/shrd, count 1..31: counts above 16 shift op1:op2:op1 (the Intel test host) */
B4S_INL uint64_t b4s_shld16(uint64_t a, uint64_t b, unsigned n, unsigned *cf)
{
    uint32_t t = (uint32_t)((a & 0xffff) << 16 | (b & 0xffff)), r = t << n;
    if (n > 16) r |= (uint32_t)(a & 0xffff) << (n - 16);
    *cf = (t >> (32 - n)) & 1;
    return (r >> 16) & 0xffff;
}
B4S_INL uint64_t b4s_shrd16(uint64_t a, uint64_t b, unsigned n, unsigned *cf)
{
    uint32_t t = (uint32_t)((b & 0xffff) << 16 | (a & 0xffff)), r = t >> n;
    if (n > 16) r |= (uint32_t)(a & 0xffff) << (32 - n);
    *cf = (t >> (n - 1)) & 1;
    return r & 0xffff;
}

/* cmpxchg16b on a 16-byte aligned address: 1 if equal (stored), else lo and hi get the memory value */
B4S_INL int b4s_cas128(uint64_t a, uint64_t *lo, uint64_t *hi, uint64_t nlo, uint64_t nhi)
{
#if defined(__x86_64__)
    unsigned char ok;
    __asm__ volatile("lock cmpxchg16b %1\n\tsete %0" : "=q"(ok), "+m"(*B4S_PTR(unsigned __int128, a)), "+a"(*lo), "+d"(*hi)
                     : "b"(nlo), "c"(nhi) : "memory", "cc");
    return ok;
#else
    unsigned __int128 e = ((unsigned __int128)*hi << 64) | *lo, n = ((unsigned __int128)nhi << 64) | nlo;
    int ok = __atomic_compare_exchange_n(B4S_PTR(unsigned __int128, a), &e, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    *lo = (uint64_t)e;
    *hi = (uint64_t)(e >> 64);
    return ok;
#endif
}

/* div/idiv: 0 = #DE (divide by zero or quotient overflow), the generated code then escapes to the runtime
 * (FEX raises the fault exactly like the hardware). */
B4S_INL int b4s_divu8(uint64_t ax, uint64_t d, uint64_t *q, uint64_t *r)
{
    d &= 0xff; ax &= 0xffff;
    if (!d || (ax >> 8) >= d) return 0;
    *q = ax / d; *r = ax % d; return 1;
}
B4S_INL int b4s_divu16(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *q, uint64_t *r)
{
    d &= 0xffff;
    if (!d || (hi & 0xffff) >= d) return 0;
    uint64_t n = ((hi & 0xffff) << 16) | (lo & 0xffff);
    *q = n / d; *r = n % d; return 1;
}
B4S_INL int b4s_divu32(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *q, uint64_t *r)
{
    d &= 0xffffffffull;
    if (!d || (hi & 0xffffffffull) >= d) return 0;
    uint64_t n = ((hi & 0xffffffffull) << 32) | (lo & 0xffffffffull);
    *q = n / d; *r = n % d; return 1;
}
B4S_INL int b4s_divu64(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *q, uint64_t *r)
{
    if (!d || hi >= d) return 0;
    if (!hi) { *q = lo / d; *r = lo % d; return 1; }
    unsigned __int128 n = ((unsigned __int128)hi << 64) | lo;
    *q = (uint64_t)(n / d); *r = (uint64_t)(n % d); return 1;
}
B4S_INL int b4s_divi8(uint64_t ax, uint64_t d, uint64_t *q, uint64_t *r)
{
    int64_t n = (int16_t)ax, v = (int8_t)d;
    if (!v) return 0;
    int64_t qq = n / v;
    if (qq != (int8_t)qq) return 0;
    *q = (uint64_t)qq; *r = (uint64_t)(n % v); return 1;
}
B4S_INL int b4s_divi16(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *q, uint64_t *r)
{
    int64_t n = (int32_t)(((hi & 0xffff) << 16) | (lo & 0xffff)), v = (int16_t)d;
    if (!v) return 0;
    int64_t qq = n / v;
    if (qq != (int16_t)qq) return 0;
    *q = (uint64_t)qq; *r = (uint64_t)(n % v); return 1;
}
B4S_INL int b4s_divi32(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *q, uint64_t *r)
{
    int64_t n = (int64_t)(((hi & 0xffffffffull) << 32) | (lo & 0xffffffffull)), v = (int32_t)d;
    if (!v || (n == INT64_MIN && v == -1)) return 0;
    int64_t qq = n / v;
    if (qq != (int32_t)qq) return 0;
    *q = (uint64_t)qq; *r = (uint64_t)(n % v); return 1;
}
B4S_INL int b4s_divi64(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *q, uint64_t *r)
{
    __int128 n = (__int128)(((unsigned __int128)hi << 64) | lo);
    int64_t v = (int64_t)d;
    if (!v) return 0;
    if (v == -1) {   /* the quotient -n must fit int64_t; checked without negating (n may be INT128_MIN) */
        if (n < -(__int128)INT64_MAX || n > (__int128)INT64_MAX + 1) return 0;
        *q = (uint64_t)(-n); *r = 0; return 1;
    }
    __int128 qq = n / v;
    if (qq != (int64_t)qq) return 0;
    *q = (uint64_t)qq; *r = (uint64_t)(n % v); return 1;
}

/* ---------------------------------------------------------------------------------------------------- */
/* string instructions: plain (non-atomic) element accesses, exact overlap behaviour                     */
B4S_INL uint64_t b4s_ldstr(uint64_t a, unsigned n)
{
    switch (n) {
    case 1: { uint8_t v; B4S_LDU(v, a, 1); return v; }
    case 2: { uint16_t v; B4S_LDU(v, a, 2); return v; }
    case 4: { uint32_t v; B4S_LDU(v, a, 4); return v; }
    default: { uint64_t v; B4S_LDU(v, a, 8); return v; }
    }
}
B4S_INL void b4s_ststr(uint64_t a, uint64_t v, unsigned n)
{
    switch (n) {
    case 1: { uint8_t x = (uint8_t)v; B4S_STU(a, x, 1); break; }
    case 2: { uint16_t x = (uint16_t)v; B4S_STU(a, x, 2); break; }
    case 4: { uint32_t x = (uint32_t)v; B4S_STU(a, x, 4); break; }
    default: { B4S_STU(a, v, 8); break; }
    }
}
B4S_INL void b4s_movs(uint64_t *rsi, uint64_t *rdi, unsigned n, int df)
{
    b4s_ststr(*rdi, b4s_ldstr(*rsi, n), n);
    int64_t st = df ? -(int64_t)n : (int64_t)n;
    *rsi += st; *rdi += st;
}
B4S_INL void b4s_rep_movs(uint64_t *rsi, uint64_t *rdi, uint64_t *rcx, unsigned n, int df)
{
    uint64_t cnt = *rcx;
    if (!cnt) return;
    if (!df && cnt <= (1ull << 40) && *rsi + cnt * n >= *rsi && *rdi + cnt * n >= *rdi) {
        uint64_t s = *rsi, d = *rdi, bytes = cnt * n;   /* no wrap: cnt * n and both ranges fit */
        if (d - s >= bytes) {   /* the destination does not start inside (src, src+bytes): same as memmove */
            memmove(B4S_PTR(void, d), B4S_PTR(const void, s), bytes);
        } else {
            for (uint64_t i = 0; i < cnt; i++) b4s_ststr(d + i * n, b4s_ldstr(s + i * n, n), n);
        }
        *rsi = s + bytes; *rdi = d + bytes;
    } else {   /* backwards, or a count the fast path cannot take: element by element (faults like the CPU) */
        for (uint64_t i = 0; i < cnt; i++) { b4s_movs(rsi, rdi, n, df); *rcx = cnt - i - 1; }
    }
    *rcx = 0;
}
B4S_INL void b4s_stos(uint64_t *rdi, uint64_t v, unsigned n, int df)
{
    b4s_ststr(*rdi, v, n);
    *rdi += df ? -(int64_t)n : (int64_t)n;
}
B4S_INL void b4s_rep_stos(uint64_t *rdi, uint64_t *rcx, uint64_t v, unsigned n, int df)
{
    uint64_t cnt = *rcx;
    if (!cnt) return;
    if (!df && n == 1 && cnt <= (1ull << 40) && *rdi + cnt >= *rdi) {
        memset(B4S_PTR(void, *rdi), (int)(uint8_t)v, cnt);
        *rdi += cnt;
    } else {
        for (uint64_t i = 0; i < cnt; i++) { b4s_stos(rdi, v, n, df); *rcx = cnt - i - 1; }
    }
    *rcx = 0;
}

/* ---------------------------------------------------------------------------------------------------- */
/* float arithmetic with x86 NaN results. C compilers may swap the operands of a commutative operation and
 * ARM prefers a signaling NaN operand and makes a positive default NaN, while SSE returns the first source
 * operand if it is a NaN (quieted), else the second (quieted), else the default NaN 0xFFC00000 (negative).
 * B4S_X86_NAN=0 drops the check (faster, NaN bits then follow the host). */
#ifndef B4S_X86_NAN
#define B4S_X86_NAN 1
#endif
__attribute__((noinline, cold)) static float b4s_nan32(float a, float b)
{
    uint32_t x, y, r;
    memcpy(&x, &a, 4);
    memcpy(&y, &b, 4);
    if ((x & 0x7fffffffu) > 0x7f800000u) r = x | 0x00400000u;
    else if ((y & 0x7fffffffu) > 0x7f800000u) r = y | 0x00400000u;
    else r = 0xffc00000u;
    float f;
    memcpy(&f, &r, 4);
    return f;
}
__attribute__((noinline, cold)) static double b4s_nan64(double a, double b)
{
    uint64_t x, y, r;
    memcpy(&x, &a, 8);
    memcpy(&y, &b, 8);
    if ((x & 0x7fffffffffffffffull) > 0x7ff0000000000000ull) r = x | 0x0008000000000000ull;
    else if ((y & 0x7fffffffffffffffull) > 0x7ff0000000000000ull) r = y | 0x0008000000000000ull;
    else r = 0xfff8000000000000ull;
    double f;
    memcpy(&f, &r, 8);
    return f;
}
#define B4S_FOP(name, T, NANF, OP)     B4S_INL T name(T a, T b) { T r = a OP b; return (B4S_X86_NAN && __builtin_expect(r != r, 0)) ? NANF(a, b) : r; }
B4S_FOP(b4s_fadd32, float, b4s_nan32, +)
B4S_FOP(b4s_fsub32, float, b4s_nan32, -)
B4S_FOP(b4s_fmul32, float, b4s_nan32, *)
B4S_FOP(b4s_fdiv32, float, b4s_nan32, /)
B4S_FOP(b4s_fadd64, double, b4s_nan64, +)
B4S_FOP(b4s_fsub64, double, b4s_nan64, -)
B4S_FOP(b4s_fmul64, double, b4s_nan64, *)
B4S_FOP(b4s_fdiv64, double, b4s_nan64, /)
B4S_INL float b4s_fsqrt32(float a)
{
    float r = __builtin_sqrtf(a);
    return (B4S_X86_NAN && __builtin_expect(r != r, 0)) ? b4s_nan32(a, a) : r;
}
B4S_INL double b4s_fsqrt64(double a)
{
    double r = __builtin_sqrt(a);
    return (B4S_X86_NAN && __builtin_expect(r != r, 0)) ? b4s_nan64(a, a) : r;
}

/* Aligned vector moves (vmovaps/vmovapd/vmovdqa...) fault on a misaligned address: the generated code
 * escapes to the runtime there (FEX raises the fault). Define as 1 to drop the check. */
#ifndef B4S_ALIGNED
#define B4S_ALIGNED(addr, n) ((((uint64_t)(addr)) & ((n) - 1)) == 0)
#endif

/* ---------------------------------------------------------------------------------------------------- */
/* vector registers                                                                                      */
B4S_INL B4SVec b4s_v_zero(void) { B4SVec r; memset(&r, 0, sizeof r); return r; }
B4S_INL B4SVec b4s_v128(B4SVec a) { a.u64[2] = 0; a.u64[3] = 0; return a; }      /* VEX.128 write */
B4S_INL B4SVec b4s_v_u32(uint32_t v) { B4SVec r = b4s_v_zero(); r.u32[0] = v; return r; }
B4S_INL B4SVec b4s_v_u64(uint64_t v) { B4SVec r = b4s_v_zero(); r.u64[0] = v; return r; }
B4S_INL B4SVec b4s_v_2u64(uint64_t lo, uint64_t hi) { B4SVec r = b4s_v_zero(); r.u64[0] = lo; r.u64[1] = hi; return r; }
/* scalar ops: lane 0 replaced, lanes 1..3 from the first source, bytes 16..31 cleared */
B4S_INL B4SVec b4s_ss(B4SVec a, float v) { a.f32[0] = v; a.u64[2] = 0; a.u64[3] = 0; return a; }
B4S_INL B4SVec b4s_sd(B4SVec a, double v) { a.f64[0] = v; a.u64[2] = 0; a.u64[3] = 0; return a; }
B4S_INL B4SVec b4s_ss_u32(B4SVec a, uint32_t v) { a.u32[0] = v; a.u64[2] = 0; a.u64[3] = 0; return a; }
B4S_INL B4SVec b4s_sd_u64(B4SVec a, uint64_t v) { a.u64[0] = v; a.u64[2] = 0; a.u64[3] = 0; return a; }

/* unaligned memory access for vector registers (relaxed ordering, contract B4S_LDU/B4S_STU) */
B4S_INL uint32_t b4s_ldu32(uint64_t a) { uint32_t v; B4S_LDU(v, a, 4); return v; }
B4S_INL uint64_t b4s_ldu64(uint64_t a) { uint64_t v; B4S_LDU(v, a, 8); return v; }
B4S_INL uint16_t b4s_ldu16(uint64_t a) { uint16_t v; B4S_LDU(v, a, 2); return v; }
B4S_INL uint8_t b4s_ldu8(uint64_t a) { uint8_t v; B4S_LDU(v, a, 1); return v; }
B4S_INL float b4s_ldf32(uint64_t a) { float v; B4S_LDU(v, a, 4); return v; }
B4S_INL double b4s_ldf64(uint64_t a) { double v; B4S_LDU(v, a, 8); return v; }
B4S_INL B4SVec b4s_ldv128(uint64_t a) { B4SVec v = b4s_v_zero(); B4S_LDU(v, a, 16); return v; }
B4S_INL B4SVec b4s_ldv256(uint64_t a) { B4SVec v; B4S_LDU(v, a, 32); return v; }
B4S_INL void b4s_stu8(uint64_t a, uint8_t v) { B4S_STU(a, v, 1); }
B4S_INL void b4s_stu16(uint64_t a, uint16_t v) { B4S_STU(a, v, 2); }
B4S_INL void b4s_stu32(uint64_t a, uint32_t v) { B4S_STU(a, v, 4); }
B4S_INL void b4s_stu64(uint64_t a, uint64_t v) { B4S_STU(a, v, 8); }
B4S_INL void b4s_stv128(uint64_t a, B4SVec v) { B4S_STU(a, v, 16); }
B4S_INL void b4s_stv256(uint64_t a, B4SVec v) { B4S_STU(a, v, 32); }

/* packed float arithmetic, n lanes (4/8 floats, 2/4 doubles); lanes >= n are zero (VEX.128) */
#define B4S_PS2(name, EXPR) \
    B4S_INL B4SVec name(B4SVec a, B4SVec b, int n) { \
        B4SVec r = b4s_v_zero(); \
        for (int i = 0; i < n; i++) { float x = a.f32[i], y = b.f32[i]; r.f32[i] = (EXPR); } \
        return r; }
#define B4S_PD2(name, EXPR) \
    B4S_INL B4SVec name(B4SVec a, B4SVec b, int n) { \
        B4SVec r = b4s_v_zero(); \
        for (int i = 0; i < n; i++) { double x = a.f64[i], y = b.f64[i]; r.f64[i] = (EXPR); } \
        return r; }
B4S_PS2(b4s_addps, b4s_fadd32(x, y))
B4S_PS2(b4s_subps, b4s_fsub32(x, y))
B4S_PS2(b4s_mulps, b4s_fmul32(x, y))
B4S_PS2(b4s_divps, b4s_fdiv32(x, y))
B4S_PS2(b4s_minps, x < y ? x : y)   /* x86: the second operand when unordered or both zero */
B4S_PS2(b4s_maxps, x > y ? x : y)
B4S_PD2(b4s_addpd, b4s_fadd64(x, y))
B4S_PD2(b4s_subpd, b4s_fsub64(x, y))
B4S_PD2(b4s_mulpd, b4s_fmul64(x, y))
B4S_PD2(b4s_divpd, b4s_fdiv64(x, y))
B4S_PD2(b4s_minpd, x < y ? x : y)
B4S_PD2(b4s_maxpd, x > y ? x : y)

B4S_INL B4SVec b4s_haddps(B4SVec a, B4SVec b, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 4) {
        /* SDM: DEST[31:0] := SRC1[63:32] + SRC1[31:0] (the odd lane is the first operand) */
        r.f32[h] = b4s_fadd32(a.f32[h + 1], a.f32[h]); r.f32[h + 1] = b4s_fadd32(a.f32[h + 3], a.f32[h + 2]);
        r.f32[h + 2] = b4s_fadd32(b.f32[h + 1], b.f32[h]); r.f32[h + 3] = b4s_fadd32(b.f32[h + 3], b.f32[h + 2]);
    }
    return r;
}
B4S_INL B4SVec b4s_haddpd(B4SVec a, B4SVec b, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 2) {   /* SDM: DEST[63:0] := SRC1[127:64] + SRC1[63:0] */
        r.f64[h] = b4s_fadd64(a.f64[h + 1], a.f64[h]);
        r.f64[h + 1] = b4s_fadd64(b.f64[h + 1], b.f64[h]);
    }
    return r;
}
B4S_INL B4SVec b4s_sqrtps(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.f32[i] = b4s_fsqrt32(a.f32[i]);
    return r;
}
B4S_INL B4SVec b4s_sqrtpd(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.f64[i] = b4s_fsqrt64(a.f64[i]);
    return r;
}

/* bitwise, n = number of 64-bit words (2 or 4) */
B4S_INL B4SVec b4s_vand(B4SVec a, B4SVec b, int n) { B4SVec r = b4s_v_zero(); for (int i = 0; i < n; i++) r.u64[i] = a.u64[i] & b.u64[i]; return r; }
B4S_INL B4SVec b4s_vandn(B4SVec a, B4SVec b, int n) { B4SVec r = b4s_v_zero(); for (int i = 0; i < n; i++) r.u64[i] = ~a.u64[i] & b.u64[i]; return r; }
B4S_INL B4SVec b4s_vor(B4SVec a, B4SVec b, int n) { B4SVec r = b4s_v_zero(); for (int i = 0; i < n; i++) r.u64[i] = a.u64[i] | b.u64[i]; return r; }
B4S_INL B4SVec b4s_vxor(B4SVec a, B4SVec b, int n) { B4SVec r = b4s_v_zero(); for (int i = 0; i < n; i++) r.u64[i] = a.u64[i] ^ b.u64[i]; return r; }

/* integer lanes (128-bit, AVX1) */
#define B4S_PI2(name, F, T, N, EXPR) \
    B4S_INL B4SVec name(B4SVec a, B4SVec b) { \
        B4SVec r = b4s_v_zero(); \
        for (int i = 0; i < N; i++) { T x = a.F[i], y = b.F[i]; r.F[i] = (T)(EXPR); } \
        return r; }
B4S_PI2(b4s_paddb, u8, uint8_t, 16, (uint32_t)x + y)
B4S_PI2(b4s_paddw, u16, uint16_t, 8, (uint32_t)x + y)
B4S_PI2(b4s_paddd, u32, uint32_t, 4, x + y)
B4S_PI2(b4s_paddq, u64, uint64_t, 2, x + y)
B4S_PI2(b4s_psubb, u8, uint8_t, 16, (uint32_t)x - y)
B4S_PI2(b4s_psubw, u16, uint16_t, 8, (uint32_t)x - y)
B4S_PI2(b4s_psubd, u32, uint32_t, 4, x - y)
B4S_PI2(b4s_psubq, u64, uint64_t, 2, x - y)
B4S_PI2(b4s_pmulld, u32, uint32_t, 4, x * y)
B4S_PI2(b4s_pmullw, u16, uint16_t, 8, (uint32_t)x * y)
B4S_PI2(b4s_pcmpeqb, u8, uint8_t, 16, 0u - (x == y))
B4S_PI2(b4s_pcmpeqw, u16, uint16_t, 8, 0u - (x == y))
B4S_PI2(b4s_pcmpeqd, u32, uint32_t, 4, 0u - (x == y))
B4S_PI2(b4s_pcmpeqq, u64, uint64_t, 2, 0ull - (x == y))
B4S_PI2(b4s_pcmpgtb, i8, int8_t, 16, -(x > y))
B4S_PI2(b4s_pcmpgtw, i16, int16_t, 8, -(x > y))
B4S_PI2(b4s_pcmpgtd, i32, int32_t, 4, -(x > y))
B4S_PI2(b4s_pcmpgtq, i64, int64_t, 2, -(int64_t)(x > y))
B4S_PI2(b4s_pmaxub, u8, uint8_t, 16, x > y ? x : y)
B4S_PI2(b4s_pminub, u8, uint8_t, 16, x < y ? x : y)
B4S_PI2(b4s_pmaxsb, i8, int8_t, 16, x > y ? x : y)
B4S_PI2(b4s_pminsb, i8, int8_t, 16, x < y ? x : y)
B4S_PI2(b4s_pmaxuw, u16, uint16_t, 8, x > y ? x : y)
B4S_PI2(b4s_pminuw, u16, uint16_t, 8, x < y ? x : y)
B4S_PI2(b4s_pmaxsw, i16, int16_t, 8, x > y ? x : y)
B4S_PI2(b4s_pminsw, i16, int16_t, 8, x < y ? x : y)
B4S_PI2(b4s_pmaxud, u32, uint32_t, 4, x > y ? x : y)
B4S_PI2(b4s_pminud, u32, uint32_t, 4, x < y ? x : y)
B4S_PI2(b4s_pmaxsd, i32, int32_t, 4, x > y ? x : y)
B4S_PI2(b4s_pminsd, i32, int32_t, 4, x < y ? x : y)
B4S_PI2(b4s_pavgb, u8, uint8_t, 16, ((uint32_t)x + y + 1) >> 1)
B4S_PI2(b4s_pavgw, u16, uint16_t, 8, ((uint32_t)x + y + 1) >> 1)

B4S_INL B4SVec b4s_pmuludq(B4SVec a, B4SVec b)
{
    B4SVec r = b4s_v_zero();
    r.u64[0] = (uint64_t)a.u32[0] * b.u32[0];
    r.u64[1] = (uint64_t)a.u32[2] * b.u32[2];
    return r;
}
B4S_INL B4SVec b4s_phaddd(B4SVec a, B4SVec b)
{
    B4SVec r = b4s_v_zero();
    r.u32[0] = a.u32[0] + a.u32[1]; r.u32[1] = a.u32[2] + a.u32[3];
    r.u32[2] = b.u32[0] + b.u32[1]; r.u32[3] = b.u32[2] + b.u32[3];
    return r;
}
B4S_INL B4SVec b4s_phaddw(B4SVec a, B4SVec b)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < 4; i++) {
        r.u16[i] = (uint16_t)((uint32_t)a.u16[2 * i] + a.u16[2 * i + 1]);
        r.u16[4 + i] = (uint16_t)((uint32_t)b.u16[2 * i] + b.u16[2 * i + 1]);
    }
    return r;
}

/* shifts by a count (imm or the low 64 bits of an xmm); counts >= the lane width give 0 (sra: sign) */
#define B4S_PSH(name, F, T, N, BITS, EXPR) \
    B4S_INL B4SVec name(B4SVec a, uint64_t cnt) { \
        B4SVec r = b4s_v_zero(); \
        for (int i = 0; i < N; i++) { T x = a.F[i]; r.F[i] = (T)(EXPR); } \
        return r; }
B4S_PSH(b4s_psllw, u16, uint16_t, 8, 16, cnt > 15 ? 0 : (uint32_t)x << cnt)
B4S_PSH(b4s_pslld, u32, uint32_t, 4, 32, cnt > 31 ? 0 : x << cnt)
B4S_PSH(b4s_psllq, u64, uint64_t, 2, 64, cnt > 63 ? 0 : x << cnt)
B4S_PSH(b4s_psrlw, u16, uint16_t, 8, 16, cnt > 15 ? 0 : x >> cnt)
B4S_PSH(b4s_psrld, u32, uint32_t, 4, 32, cnt > 31 ? 0 : x >> cnt)
B4S_PSH(b4s_psrlq, u64, uint64_t, 2, 64, cnt > 63 ? 0 : x >> cnt)
B4S_PSH(b4s_psraw, i16, int16_t, 8, 16, x >> (cnt > 15 ? 15 : cnt))
B4S_PSH(b4s_psrad, i32, int32_t, 4, 32, x >> (cnt > 31 ? 31 : cnt))

B4S_INL B4SVec b4s_pslldq(B4SVec a, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    if (imm > 15) return r;
    for (int i = (int)imm; i < 16; i++) r.u8[i] = a.u8[i - imm];
    return r;
}
B4S_INL B4SVec b4s_psrldq(B4SVec a, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    if (imm > 15) return r;
    for (int i = 0; i + (int)imm < 16; i++) r.u8[i] = a.u8[i + imm];
    return r;
}

/* shuffles */
B4S_INL B4SVec b4s_pshufd(B4SVec a, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < 4; i++) r.u32[i] = a.u32[(imm >> (2 * i)) & 3];
    return r;
}
B4S_INL B4SVec b4s_permilpd(B4SVec a, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u64[i] = a.u64[(i & ~1) + ((imm >> i) & 1)];
    return r;
}
B4S_INL B4SVec b4s_permilps(B4SVec a, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 4)
        for (int i = 0; i < 4; i++) r.u32[h + i] = a.u32[h + ((imm >> (2 * i)) & 3)];
    return r;
}
B4S_INL B4SVec b4s_pshufhw(B4SVec a, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    r.u64[0] = a.u64[0];
    for (int i = 0; i < 4; i++) r.u16[4 + i] = a.u16[4 + ((imm >> (2 * i)) & 3)];
    return r;
}
B4S_INL B4SVec b4s_pshuflw(B4SVec a, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    r.u64[1] = a.u64[1];
    for (int i = 0; i < 4; i++) r.u16[i] = a.u16[(imm >> (2 * i)) & 3];
    return r;
}
B4S_INL B4SVec b4s_shufps(B4SVec a, B4SVec b, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 4) {
        r.u32[h + 0] = a.u32[h + (imm & 3)];
        r.u32[h + 1] = a.u32[h + ((imm >> 2) & 3)];
        r.u32[h + 2] = b.u32[h + ((imm >> 4) & 3)];
        r.u32[h + 3] = b.u32[h + ((imm >> 6) & 3)];
    }
    return r;
}
B4S_INL B4SVec b4s_shufpd(B4SVec a, B4SVec b, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0, k = 0; h < n; h += 2, k += 2) {
        r.u64[h] = a.u64[h + ((imm >> k) & 1)];
        r.u64[h + 1] = b.u64[h + ((imm >> (k + 1)) & 1)];
    }
    return r;
}
B4S_INL B4SVec b4s_unpcklps(B4SVec a, B4SVec b, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 4) {
        r.u32[h] = a.u32[h]; r.u32[h + 1] = b.u32[h]; r.u32[h + 2] = a.u32[h + 1]; r.u32[h + 3] = b.u32[h + 1];
    }
    return r;
}
B4S_INL B4SVec b4s_unpckhps(B4SVec a, B4SVec b, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 4) {
        r.u32[h] = a.u32[h + 2]; r.u32[h + 1] = b.u32[h + 2]; r.u32[h + 2] = a.u32[h + 3]; r.u32[h + 3] = b.u32[h + 3];
    }
    return r;
}
B4S_INL B4SVec b4s_unpcklpd(B4SVec a, B4SVec b, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 2) { r.u64[h] = a.u64[h]; r.u64[h + 1] = b.u64[h]; }
    return r;
}
B4S_INL B4SVec b4s_unpckhpd(B4SVec a, B4SVec b, int n)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < n; h += 2) { r.u64[h] = a.u64[h + 1]; r.u64[h + 1] = b.u64[h + 1]; }
    return r;
}
/* integer interleave of the low (hi=0) or high (hi=1) half, element size sz bytes (128-bit) */
B4S_INL B4SVec b4s_punpck(B4SVec a, B4SVec b, int sz, int hi)
{
    B4SVec r = b4s_v_zero();
    int n = 8 / sz, base = hi ? 8 : 0;
    for (int i = 0; i < n; i++) {
        memcpy(&r.u8[2 * i * sz], &a.u8[base + i * sz], sz);
        memcpy(&r.u8[(2 * i + 1) * sz], &b.u8[base + i * sz], sz);
    }
    return r;
}
B4S_INL B4SVec b4s_insertps(B4SVec a, uint32_t v, unsigned imm)
{
    B4SVec r = a;
    r.u32[(imm >> 4) & 3] = v;
    for (int i = 0; i < 4; i++)
        if (imm & (1u << i)) r.u32[i] = 0;
    r.u64[2] = 0; r.u64[3] = 0;
    return r;
}
B4S_INL B4SVec b4s_blendps(B4SVec a, B4SVec b, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = (imm >> i) & 1 ? b.u32[i] : a.u32[i];
    return r;
}
B4S_INL B4SVec b4s_blendpd(B4SVec a, B4SVec b, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u64[i] = (imm >> i) & 1 ? b.u64[i] : a.u64[i];
    return r;
}
B4S_INL B4SVec b4s_pblendw(B4SVec a, B4SVec b, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < 8; i++) r.u16[i] = (imm >> i) & 1 ? b.u16[i] : a.u16[i];
    return r;
}
B4S_INL B4SVec b4s_blendvps(B4SVec a, B4SVec b, B4SVec m, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = (m.u32[i] >> 31) ? b.u32[i] : a.u32[i];
    return r;
}
B4S_INL B4SVec b4s_blendvpd(B4SVec a, B4SVec b, B4SVec m, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u64[i] = (m.u64[i] >> 63) ? b.u64[i] : a.u64[i];
    return r;
}
B4S_INL B4SVec b4s_pblendvb(B4SVec a, B4SVec b, B4SVec m)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < 16; i++) r.u8[i] = (m.u8[i] >> 7) ? b.u8[i] : a.u8[i];
    return r;
}
B4S_INL B4SVec b4s_pshufb(B4SVec a, B4SVec b)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < 16; i++) r.u8[i] = (b.u8[i] & 0x80) ? 0 : a.u8[b.u8[i] & 15];
    return r;
}
/* vpalignr d, a, b, imm: (a:b) >> (8*imm), low 16 bytes */
B4S_INL B4SVec b4s_palignr(B4SVec a, B4SVec b, unsigned imm)
{
    uint8_t t[32];
    memcpy(t, b.u8, 16);
    memcpy(t + 16, a.u8, 16);
    B4SVec r = b4s_v_zero();
    for (unsigned i = 0; i < 16; i++) r.u8[i] = i + imm < 32 ? t[i + imm] : 0;
    return r;
}
B4S_INL B4SVec b4s_movshdup(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i += 2) { r.u32[i] = a.u32[i + 1]; r.u32[i + 1] = a.u32[i + 1]; }
    return r;
}
B4S_INL B4SVec b4s_movsldup(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i += 2) { r.u32[i] = a.u32[i]; r.u32[i + 1] = a.u32[i]; }
    return r;
}
B4S_INL B4SVec b4s_movddup(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i += 2) { r.u64[i] = a.u64[i]; r.u64[i + 1] = a.u64[i]; }
    return r;
}
B4S_INL B4SVec b4s_bcast32(uint32_t v, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = v;
    return r;
}
B4S_INL B4SVec b4s_bcast64(uint64_t v, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u64[i] = v;
    return r;
}
B4S_INL B4SVec b4s_insert128(B4SVec a, B4SVec b, unsigned imm)
{
    B4SVec r = a;
    int k = (imm & 1) * 2;
    r.u64[k] = b.u64[0]; r.u64[k + 1] = b.u64[1];
    return r;
}
B4S_INL B4SVec b4s_extract128(B4SVec a, unsigned imm)
{
    int k = (imm & 1) * 2;
    return b4s_v_2u64(a.u64[k], a.u64[k + 1]);
}
B4S_INL B4SVec b4s_perm2f128(B4SVec a, B4SVec b, unsigned imm)
{
    B4SVec r = b4s_v_zero();
    for (int h = 0; h < 2; h++) {
        unsigned sel = (imm >> (4 * h)) & 0xf;
        if (sel & 8) continue;
        const B4SVec *s = (sel & 2) ? &b : &a;
        int k = (sel & 1) * 2;
        r.u64[2 * h] = s->u64[k]; r.u64[2 * h + 1] = s->u64[k + 1];
    }
    return r;
}
B4S_INL B4SVec b4s_pmovx(B4SVec a, int from, int to, int sign)
{
    B4SVec r = b4s_v_zero();
    int n = 16 / to;
    for (int i = 0; i < n; i++) {
        int64_t v;
        if (from == 1) v = sign ? (int64_t)a.i8[i] : (int64_t)a.u8[i];
        else if (from == 2) v = sign ? (int64_t)a.i16[i] : (int64_t)a.u16[i];
        else v = sign ? (int64_t)a.i32[i] : (int64_t)a.u32[i];
        if (to == 2) r.u16[i] = (uint16_t)v;
        else if (to == 4) r.u32[i] = (uint32_t)v;
        else r.u64[i] = (uint64_t)v;
    }
    return r;
}
B4S_INL uint32_t b4s_movmskps(B4SVec a, int n)
{
    uint32_t m = 0;
    for (int i = 0; i < n; i++) m |= (a.u32[i] >> 31) << i;
    return m;
}
B4S_INL uint32_t b4s_movmskpd(B4SVec a, int n)
{
    uint32_t m = 0;
    for (int i = 0; i < n; i++) m |= (uint32_t)(a.u64[i] >> 63) << i;
    return m;
}
B4S_INL uint32_t b4s_pmovmskb(B4SVec a)
{
    uint32_t m = 0;
    for (int i = 0; i < 16; i++) m |= (uint32_t)(a.u8[i] >> 7) << i;
    return m;
}

/* ---------------------------------------------------------------------------------------------------- */
/* float compares and conversions                                                                        */
/* cmpps/cmpss predicate (imm 0..31; bit 4 only changes exception signaling) */
B4S_INL int b4s_fpred(double a, double b, unsigned p)
{
    switch (p & 15) {
    case 0: return a == b;
    case 1: return a < b;
    case 2: return a <= b;
    case 3: return __builtin_isunordered(a, b);
    case 4: return !(a == b);
    case 5: return !(a < b);
    case 6: return !(a <= b);
    case 7: return !__builtin_isunordered(a, b);
    case 8: return a == b || __builtin_isunordered(a, b);
    case 9: return !(a >= b);
    case 10: return !(a > b);
    case 11: return 0;
    case 12: return a < b || a > b;
    case 13: return a >= b;
    case 14: return a > b;
    default: return 1;
    }
}
B4S_INL B4SVec b4s_cmpps(B4SVec a, B4SVec b, unsigned p, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = b4s_fpred(a.f32[i], b.f32[i], p) ? 0xffffffffu : 0;
    return r;
}
B4S_INL B4SVec b4s_cmppd(B4SVec a, B4SVec b, unsigned p, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u64[i] = b4s_fpred(a.f64[i], b.f64[i], p) ? ~0ull : 0;
    return r;
}

/* float -> int with x86 results: NaN and out-of-range give the "integer indefinite" 0x80000000(...) */
B4S_INL uint32_t b4s_cvtt_f32_i32(float f)
{
    return (f > -2147483904.0f && f < 2147483648.0f) ? (uint32_t)(int32_t)f : 0x80000000u;
}
B4S_INL uint64_t b4s_cvtt_f32_i64(float f)
{
    return (f >= -9223372036854775808.0f && f < 9223372036854775808.0f) ? (uint64_t)(int64_t)f
                                                                         : 0x8000000000000000ull;
}
B4S_INL uint32_t b4s_cvtt_f64_i32(double f)
{
    return (f > -2147483649.0 && f < 2147483648.0) ? (uint32_t)(int32_t)f : 0x80000000u;
}
B4S_INL uint64_t b4s_cvtt_f64_i64(double f)
{
    return (f >= -9223372036854775808.0 && f < 9223372036854775808.0) ? (uint64_t)(int64_t)f
                                                                      : 0x8000000000000000ull;
}
/* rounding conversions: MXCSR.RC is round-to-nearest-even (the game never changes it) */
B4S_INL uint32_t b4s_cvt_f32_i32(float f) { return b4s_cvtt_f32_i32(__builtin_rintf(f)); }
B4S_INL uint64_t b4s_cvt_f32_i64(float f) { return b4s_cvtt_f32_i64(__builtin_rintf(f)); }
B4S_INL uint32_t b4s_cvt_f64_i32(double f) { return b4s_cvtt_f64_i32(__builtin_rint(f)); }
B4S_INL uint64_t b4s_cvt_f64_i64(double f) { return b4s_cvtt_f64_i64(__builtin_rint(f)); }

B4S_INL B4SVec b4s_cvtdq2ps(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.f32[i] = (float)a.i32[i];
    return r;
}
B4S_INL B4SVec b4s_cvttps2dq(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = b4s_cvtt_f32_i32(a.f32[i]);
    return r;
}
B4S_INL B4SVec b4s_cvtps2dq(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = b4s_cvt_f32_i32(a.f32[i]);
    return r;
}
/* n source doubles -> n floats in the low lanes, the rest zero */
B4S_INL B4SVec b4s_cvtpd2ps(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.f32[i] = (float)a.f64[i];
    return r;
}
B4S_INL B4SVec b4s_cvtps2pd(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = n - 1; i >= 0; i--) r.f64[i] = (double)a.f32[i];
    return r;
}
B4S_INL B4SVec b4s_cvtdq2pd(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = n - 1; i >= 0; i--) r.f64[i] = (double)a.i32[i];
    return r;
}
B4S_INL B4SVec b4s_cvttpd2dq(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = b4s_cvtt_f64_i32(a.f64[i]);
    return r;
}
B4S_INL B4SVec b4s_cvtpd2dq(B4SVec a, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.u32[i] = b4s_cvt_f64_i32(a.f64[i]);
    return r;
}

/* roundss/roundps imm: bits 1:0 mode (nearest even, down, up, truncate), bit 2: use MXCSR (nearest) */
B4S_INL float b4s_roundf(float f, unsigned imm)
{
    if (imm & 4) return __builtin_rintf(f);
    switch (imm & 3) {
    case 0: return __builtin_rintf(f);
    case 1: return __builtin_floorf(f);
    case 2: return __builtin_ceilf(f);
    default: return __builtin_truncf(f);
    }
}
B4S_INL double b4s_roundd(double f, unsigned imm)
{
    if (imm & 4) return __builtin_rint(f);
    switch (imm & 3) {
    case 0: return __builtin_rint(f);
    case 1: return __builtin_floor(f);
    case 2: return __builtin_ceil(f);
    default: return __builtin_trunc(f);
    }
}
B4S_INL B4SVec b4s_roundps(B4SVec a, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.f32[i] = b4s_roundf(a.f32[i], imm);
    return r;
}
B4S_INL B4SVec b4s_roundpd(B4SVec a, unsigned imm, int n)
{
    B4SVec r = b4s_v_zero();
    for (int i = 0; i < n; i++) r.f64[i] = b4s_roundd(a.f64[i], imm);
    return r;
}

#define B4S_X87FN static __attribute__((unused, noinline, cold))

/* ---------------------------------------------------------------------------------------------------- */
/* x87 FPU: exact 80-bit soft float (rare libc long-double paths; correct, not fast).
 * State (proposal for the contract, ABI 2): B4SX87 in the context; until then one per-thread copy
 * (b4s_x87_tls, defined in the generated table.c). Physical registers R0..R7 hold 80-bit values in bytes
 * 0..9 (mantissa with explicit integer bit, then sign|exponent); st(i) = R[(TOP + i) & 7]; ftw bit i = R[i]
 * holds a value. Arithmetic is integer-only (128-bit significands): every result is rounded once to the
 * precision control (24/53/64 bits) and rounding control of the FCW, with x87 rules for NaN propagation,
 * special values, denormals (tininess after rounding), C1 (rounded up) and the exception flags (masked
 * responses; an unmasked exception only sets ES/B, it does not trap). Not modelled: FIP/FDP/FOP (fnstenv
 * stores 0 there), the transcendental instructions (not in the game). */
#ifndef B4S_X87_DEFINED
#define B4S_X87_DEFINED
#if !defined(B4S_RECOMP_ABI) || B4S_RECOMP_ABI < 2
typedef struct B4SX87 {
    uint8_t r[8][16];
    uint16_t fcw, fsw;
    uint8_t ftw;
    uint8_t pad[11];
} B4SX87;
extern __thread B4SX87 b4s_x87_tls;
#define B4S_X87_STATE(c) ((void)(c), &b4s_x87_tls)
#else
#define B4S_X87_STATE(c) (&(c)->x87)
#endif
#endif

enum { B4S_X87_IE = 0x1, B4S_X87_DE = 0x2, B4S_X87_ZE = 0x4, B4S_X87_OE = 0x8, B4S_X87_UE = 0x10,
       B4S_X87_PE = 0x20, B4S_X87_SF = 0x40, B4S_X87_ES = 0x80, B4S_X87_C0 = 0x100, B4S_X87_C1 = 0x200,
       B4S_X87_C2 = 0x400, B4S_X87_C3 = 0x4000, B4S_X87_B = 0x8000 };

typedef struct B4SF80 { uint64_t m; uint16_t se; } B4SF80;
typedef unsigned __int128 b4s_u128;
#define B4S_X87_INDEF ((B4SF80){0xC000000000000000ull, 0xFFFF})

static inline B4SF80 b4s_x87_rd(const B4SX87 *x, int phys)
{
    B4SF80 v;
    memcpy(&v.m, x->r[phys & 7], 8);
    memcpy(&v.se, x->r[phys & 7] + 8, 2);
    return v;
}
static inline void b4s_x87_wr(B4SX87 *x, int phys, B4SF80 v)
{
    memcpy(x->r[phys & 7], &v.m, 8);
    memcpy(x->r[phys & 7] + 8, &v.se, 2);
}
static inline int b4s_x87_top(const B4SX87 *x) { return (x->fsw >> 11) & 7; }
static inline void b4s_x87_settop(B4SX87 *x, int t) { x->fsw = (uint16_t)((x->fsw & ~0x3800) | ((t & 7) << 11)); }
static inline int b4s_x87_phys(const B4SX87 *x, int i) { return (b4s_x87_top(x) + i) & 7; }
static inline int b4s_x87_valid(const B4SX87 *x, int i) { return (x->ftw >> b4s_x87_phys(x, i)) & 1; }
B4S_X87FN void b4s_x87_raise(B4SX87 *x, unsigned f)
{
    x->fsw |= (uint16_t)f;
    if (x->fsw & ~x->fcw & 0x3f) x->fsw |= B4S_X87_ES | B4S_X87_B;
}
static inline void b4s_x87_c1(B4SX87 *x, int v) { x->fsw = (uint16_t)((x->fsw & ~B4S_X87_C1) | (v ? B4S_X87_C1 : 0)); }

/* read st(i); an empty register is a stack underflow (masked: the default NaN) */
B4S_X87FN B4SF80 b4s_x87_get(B4SX87 *x, int i, int *uf)
{
    if (!b4s_x87_valid(x, i)) {
        b4s_x87_raise(x, B4S_X87_IE | B4S_X87_SF);
        b4s_x87_c1(x, 0);
        if (uf) *uf = 1;
        return B4S_X87_INDEF;
    }
    return b4s_x87_rd(x, b4s_x87_phys(x, i));
}
B4S_X87FN void b4s_x87_put(B4SX87 *x, int i, B4SF80 v)
{
    int p = b4s_x87_phys(x, i);
    b4s_x87_wr(x, p, v);
    x->ftw |= (uint8_t)(1u << p);
}
B4S_X87FN void b4s_x87_push(B4SX87 *x, B4SF80 v)
{
    int t = (b4s_x87_top(x) - 1) & 7;
    if ((x->ftw >> t) & 1) {   /* stack overflow: masked response pushes the default NaN */
        b4s_x87_raise(x, B4S_X87_IE | B4S_X87_SF);
        b4s_x87_c1(x, 1);
        v = B4S_X87_INDEF;
    }
    b4s_x87_settop(x, t);
    b4s_x87_wr(x, t, v);
    x->ftw |= (uint8_t)(1u << t);
}
B4S_X87FN void b4s_x87_pop(B4SX87 *x)
{
    int t = b4s_x87_top(x);
    x->ftw &= (uint8_t)~(1u << t);
    b4s_x87_settop(x, t + 1);
}

/* unpacked value: cls 0 zero, 1 finite (m bit 63 set, value m * 2^(e - 63)), 2 inf, 3 qnan, 4 snan,
 * 5 unsupported encoding (pseudo-NaN/-inf, unnormal: invalid operand) */
typedef struct { int cls, sign, den; int32_t e; uint64_t m; } B4SX87U;
B4S_X87FN B4SX87U b4s_x87_unpack(B4SF80 v)
{
    B4SX87U u = {0, v.se >> 15, 0, 0, v.m};
    int be = v.se & 0x7fff;
    if (be == 0x7fff) {
        if (!(v.m >> 63)) u.cls = 5;
        else if (!(v.m << 1)) u.cls = 2;
        else u.cls = (v.m >> 62) & 1 ? 3 : 4;
    } else if (be == 0) {
        if (!v.m) {
            u.cls = 0;
        } else {   /* denormal or pseudo-denormal: value m * 2^(1 - 16383 - 63) */
            int s = __builtin_clzll(v.m);
            u.cls = 1;
            u.den = 1;
            u.m = v.m << s;
            u.e = 1 - 16383 - s;
        }
    } else {
        if (!(v.m >> 63)) u.cls = 5;
        else { u.cls = 1; u.e = be - 16383; }
    }
    return u;
}
static inline int b4s_x87_isnan(B4SX87U u) { return u.cls == 3 || u.cls == 4; }
static inline B4SF80 b4s_x87_quiet(B4SF80 v) { v.m |= 1ull << 62; return v; }

/* x87 NaN propagation of a binary operation (at least one operand a NaN; SoftFloat's 8086 rules) */
B4S_X87FN B4SF80 b4s_x87_nan2(B4SX87 *x, B4SF80 a, B4SX87U ua, B4SF80 b, B4SX87U ub)
{
    int sa = ua.cls == 4, sb = ub.cls == 4, na = b4s_x87_isnan(ua), nb = b4s_x87_isnan(ub);
    if (sa || sb) b4s_x87_raise(x, B4S_X87_IE);
    if (sa) {
        if (sb) goto larger;
        return b4s_x87_quiet(nb ? b : a);
    }
    if (na) {
        if (sb || !nb) return b4s_x87_quiet(a);
    larger:
        if ((a.se & 0x7fff) != (b.se & 0x7fff)) return b4s_x87_quiet((a.se & 0x7fff) < (b.se & 0x7fff) ? b : a);
        if (a.m != b.m) return b4s_x87_quiet(a.m < b.m ? b : a);
        return b4s_x87_quiet(a.se < b.se ? a : b);
    }
    return b4s_x87_quiet(b);
}

/* rounding: exact value = sig * 2^(e - 127) (sig bit 127 set) plus a sticky bit. Precision p bits,
 * exponent range [emin, emax] of the leading bit, rounding control rc. Result: m (left-aligned 64 bits,
 * leading bit lower for subnormal results, e = emin), or an infinity (*inf = 1). Flags into *f, C1 = up. */
typedef struct { int sign, inf; int32_t e; uint64_t m; } B4SX87R;
B4S_X87FN B4SX87R b4s_x87_round(int sign, int32_t e, b4s_u128 sig, int sticky, int p, int32_t emin, int32_t emax,
                             int rc, unsigned *f, int *up_out)
{
    B4SX87R r = {sign, 0, e, 0};
    int tiny = e < emin;
    int32_t extra = tiny ? emin - e : 0;
    int32_t shift = 128 - p + extra;          /* bits below the kept ones */
    b4s_u128 kept, rem, half;
    if (shift >= 129) {
        kept = 0; rem = 0; half = 0; sticky |= sig != 0;   /* everything is below the half-ulp bit */
    } else if (shift == 128) {
        kept = 0; half = (b4s_u128)1 << 127; rem = sig;
    } else {
        kept = sig >> shift;
        rem = sig & (((b4s_u128)1 << shift) - 1);
        half = (b4s_u128)1 << (shift - 1);
    }
    int inexact = rem != 0 || sticky;
    int up = 0;
    switch (rc) {
    case 0: up = rem > half || (rem == half && (sticky || (kept & 1))); if (shift >= 129) up = 0; break;
    case 1: up = inexact && sign; break;
    case 2: up = inexact && !sign; break;
    default: up = 0; break;
    }
    if (tiny && inexact) {   /* tininess after rounding: does rounding with unbounded exponent reach 2^emin? */
        int still_tiny = 1;
        if (e == emin - 1) {
            b4s_u128 k2 = sig >> (128 - p), r2 = sig & (((b4s_u128)1 << (128 - p)) - 1), h2 = (b4s_u128)1 << (127 - p);
            int up2 = rc == 0 ? (r2 > h2 || (r2 == h2 && (sticky || (k2 & 1))))
                    : rc == 1 ? sign : rc == 2 ? !sign : 0;
            if (k2 + up2 == ((b4s_u128)1 << p)) still_tiny = 0;
        }
        if (still_tiny) *f |= B4S_X87_UE;
    }
    if (inexact) *f |= B4S_X87_PE;
    kept += up;
    if (!tiny && kept == ((b4s_u128)1 << p)) { kept >>= 1; e += 1; }
    r.e = tiny ? emin : e;
    r.m = (uint64_t)(kept << (64 - p));
    *up_out = up;
    if (!tiny && r.e > emax) {   /* overflow */
        *f |= B4S_X87_OE | B4S_X87_PE;
        int to_inf = rc == 0 || (rc == 1 && sign) || (rc == 2 && !sign);
        if (to_inf) { r.inf = 1; *up_out = 1; }
        else { r.e = emax; r.m = (uint64_t)((((b4s_u128)1 << p) - 1) << (64 - p)); *up_out = 0; }
    }
    return r;
}
B4S_X87FN B4SF80 b4s_x87_pack80(B4SX87R r)
{
    B4SF80 v;
    if (r.inf) { v.m = 1ull << 63; v.se = (uint16_t)((r.sign << 15) | 0x7fff); return v; }
    if (!r.m) { v.m = 0; v.se = (uint16_t)(r.sign << 15); return v; }
    v.m = r.m;
    v.se = (uint16_t)((r.sign << 15) | ((r.m >> 63) ? (r.e + 16383) : 0));
    return v;
}
B4S_X87FN int b4s_x87_prec(const B4SX87 *x)
{
    int pc = (x->fcw >> 8) & 3;
    return pc == 0 ? 24 : pc == 2 ? 53 : 64;
}
static inline int b4s_x87_rc(const B4SX87 *x) { return (x->fcw >> 10) & 3; }

/* round an exact result to p bits (0: the FCW precision) in the 80-bit exponent range */
B4S_X87FN B4SF80 b4s_x87_result_p(B4SX87 *x, int sign, int32_t e, b4s_u128 sig, int sticky, int p)
{
    unsigned f = 0;
    int up = 0;
    if (!sig) {
        b4s_x87_c1(x, 0);
        return (B4SF80){0, (uint16_t)(sign << 15)};
    }
    int s = sig >> 64 ? __builtin_clzll((uint64_t)(sig >> 64)) : 64 + __builtin_clzll((uint64_t)sig);
    sig <<= s;
    e -= s;
    B4SX87R r = b4s_x87_round(sign, e, sig, sticky, p ? p : b4s_x87_prec(x), -16382, 16383, b4s_x87_rc(x), &f, &up);
    b4s_x87_raise(x, f);
    b4s_x87_c1(x, up);
    return b4s_x87_pack80(r);
}
static inline B4SF80 b4s_x87_result(B4SX87 *x, int sign, int32_t e, b4s_u128 sig, int sticky)
{
    return b4s_x87_result_p(x, sign, e, sig, sticky, 0);
}

static inline b4s_u128 b4s_shr_jam(b4s_u128 v, int32_t d)
{
    if (d <= 0) return v;
    if (d >= 128) return v != 0;
    return (v >> d) | ((v & (((b4s_u128)1 << d) - 1)) != 0);
}

/* ---- arithmetic: op 0 add, 1 mul, 2 sub (a - b), 3 div (a / b) ---- */
B4S_X87FN B4SF80 b4s_x87_arith(B4SX87 *x, int op, B4SF80 a, B4SF80 b)
{
    B4SX87U ua = b4s_x87_unpack(a), ub = b4s_x87_unpack(b);
    if (ua.cls == 5 || ub.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
    if (b4s_x87_isnan(ua) || b4s_x87_isnan(ub)) { b4s_x87_c1(x, 0); return b4s_x87_nan2(x, a, ua, b, ub); }
    if ((ua.den || ub.den) && !(op == 3 && ub.cls == 0)) b4s_x87_raise(x, B4S_X87_DE);
    int rc = b4s_x87_rc(x);
    if (op == 2) { ub.sign ^= 1; op = 0; }
    if (op == 0) {
        if (ua.cls == 2 || ub.cls == 2) {
            if (ua.cls == 2 && ub.cls == 2 && ua.sign != ub.sign) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
            b4s_x87_c1(x, 0);
            return (B4SF80){1ull << 63, (uint16_t)(((ua.cls == 2 ? ua.sign : ub.sign) << 15) | 0x7fff)};
        }
        if (ua.cls == 0 && ub.cls == 0) {
            int s = ua.sign == ub.sign ? ua.sign : rc == 1;
            b4s_x87_c1(x, 0);
            return (B4SF80){0, (uint16_t)(s << 15)};
        }
        if (ub.cls == 0) return b4s_x87_result(x, ua.sign, ua.e, (b4s_u128)ua.m << 64, 0);
        if (ua.cls == 0) return b4s_x87_result(x, ub.sign, ub.e, (b4s_u128)ub.m << 64, 0);
        if (ua.e < ub.e || (ua.e == ub.e && ua.m < ub.m)) { B4SX87U t = ua; ua = ub; ub = t; }
        b4s_u128 A = (b4s_u128)ua.m << 63, B = b4s_shr_jam((b4s_u128)ub.m << 63, ua.e - ub.e);
        b4s_u128 S;
        if (ua.sign == ub.sign) S = A + B;
        else {
            S = A - B;
            if (!S) { b4s_x87_c1(x, 0); return (B4SF80){0, (uint16_t)((rc == 1) << 15)}; }
        }
        /* value = S * 2^(ua.e - 126) = S * 2^((ua.e + 1) - 127) */
        return b4s_x87_result(x, ua.sign, ua.e + 1, S, 0);
    }
    int sign = ua.sign ^ ub.sign;
    if (op == 1) {
        if ((ua.cls == 2 && ub.cls == 0) || (ua.cls == 0 && ub.cls == 2)) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
        b4s_x87_c1(x, 0);
        if (ua.cls == 2 || ub.cls == 2) return (B4SF80){1ull << 63, (uint16_t)((sign << 15) | 0x7fff)};
        if (ua.cls == 0 || ub.cls == 0) return (B4SF80){0, (uint16_t)(sign << 15)};
        b4s_u128 P = (b4s_u128)ua.m * ub.m;   /* value = P * 2^(ea + eb - 126) */
        return b4s_x87_result(x, sign, ua.e + ub.e + 1, P, 0);
    }
    /* divide */
    if ((ua.cls == 2 && ub.cls == 2) || (ua.cls == 0 && ub.cls == 0)) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
    b4s_x87_c1(x, 0);
    if (ua.cls == 2 || ub.cls == 0) {
        if (ub.cls == 0 && ua.cls != 2) b4s_x87_raise(x, B4S_X87_ZE);
        return (B4SF80){1ull << 63, (uint16_t)((sign << 15) | 0x7fff)};
    }
    if (ua.cls == 0 || ub.cls == 2) return (B4SF80){0, (uint16_t)(sign << 15)};
    b4s_u128 n1 = (b4s_u128)ua.m << 64;
    b4s_u128 q1 = n1 / ub.m, r1 = n1 % ub.m;
    b4s_u128 n2 = r1 << 64;
    b4s_u128 q2 = n2 / ub.m, r2 = n2 % ub.m;
    if (q1 >> 64) {   /* a.m >= b.m: Q = q1 * 2^64 + q2 has 129 bits */
        b4s_u128 sig = (q1 << 63) | (q2 >> 1);
        return b4s_x87_result(x, sign, ua.e - ub.e, sig, (int)(q2 & 1) | (r2 != 0));
    }
    return b4s_x87_result(x, sign, ua.e - ub.e - 1, (q1 << 64) | q2, r2 != 0);
}

B4S_X87FN uint64_t b4s_isqrt128(b4s_u128 v, b4s_u128 *rem)
{
    b4s_u128 r = 0, b = (b4s_u128)1 << 126;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    *rem = v;
    return (uint64_t)r;
}
B4S_X87FN B4SF80 b4s_x87_sqrt(B4SX87 *x, B4SF80 a)
{
    B4SX87U u = b4s_x87_unpack(a);
    if (u.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
    if (b4s_x87_isnan(u)) { if (u.cls == 4) b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return b4s_x87_quiet(a); }
    if (u.cls == 0) { b4s_x87_c1(x, 0); return a; }
    if (u.sign) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
    if (u.cls == 2) { b4s_x87_c1(x, 0); return a; }
    if (u.den) b4s_x87_raise(x, B4S_X87_DE);
    b4s_u128 v = (u.e & 1) ? (b4s_u128)u.m << 64 : (b4s_u128)u.m << 63, rem;
    int32_t e = (u.e & 1) ? (u.e - 1) / 2 : u.e / 2;   /* exact divisions: (e - 1) or e is even */
    uint64_t r = b4s_isqrt128(v, &rem);
    b4s_u128 sig = ((b4s_u128)r << 64) | (rem > r ? (b4s_u128)1 << 63 : 0) | (rem != 0);
    return b4s_x87_result(x, 0, e, sig, 0);
}

/* fscale: st0 * 2^trunc(st1) */
B4S_X87FN B4SF80 b4s_x87_scale(B4SX87 *x, B4SF80 a, B4SF80 b)
{
    B4SX87U ua = b4s_x87_unpack(a), ub = b4s_x87_unpack(b);
    if (ua.cls == 5 || ub.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_c1(x, 0); return B4S_X87_INDEF; }
    if (b4s_x87_isnan(ua) || b4s_x87_isnan(ub)) { b4s_x87_c1(x, 0); return b4s_x87_nan2(x, a, ua, b, ub); }
    if (ua.den || ub.den) b4s_x87_raise(x, B4S_X87_DE);
    b4s_x87_c1(x, 0);
    if (ub.cls == 2) {
        if ((ua.cls == 0 && !ub.sign) || (ua.cls == 2 && ub.sign)) { b4s_x87_raise(x, B4S_X87_IE); return B4S_X87_INDEF; }
        if (ua.cls == 0 || ua.cls == 2) return a;
        if (!ub.sign) return (B4SF80){1ull << 63, (uint16_t)((ua.sign << 15) | 0x7fff)};
        return (B4SF80){0, (uint16_t)(ua.sign << 15)};
    }
    if (ua.cls == 0 || ua.cls == 2) return a;
    int64_t n = 0;
    if (ub.cls == 1 && ub.e >= 0) n = ub.e >= 20 ? (1 << 20) : (int64_t)(ub.m >> (63 - ub.e));
    if (ub.sign) n = -n;
    return b4s_x87_result_p(x, ua.sign, (int32_t)(ua.e + n), (b4s_u128)ua.m << 64, 0, 64);   /* not PC-rounded */
}

/* fprem (ieee = 0: truncated quotient) / fprem1 (ieee = 1: nearest): st0 = remainder of st0 / st1 */
B4S_X87FN B4SF80 b4s_x87_prem(B4SX87 *x, B4SF80 a, B4SF80 b, int ieee)
{
    B4SX87U ua = b4s_x87_unpack(a), ub = b4s_x87_unpack(b);
    x->fsw &= (uint16_t)~(B4S_X87_C0 | B4S_X87_C1 | B4S_X87_C2 | B4S_X87_C3);
    if (ua.cls == 5 || ub.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); return B4S_X87_INDEF; }
    if (b4s_x87_isnan(ua) || b4s_x87_isnan(ub)) return b4s_x87_nan2(x, a, ua, b, ub);
    if (ua.cls == 2 || ub.cls == 0) { b4s_x87_raise(x, B4S_X87_IE); return B4S_X87_INDEF; }
    if (ua.den || ub.den) b4s_x87_raise(x, B4S_X87_DE);
    if (ua.cls == 0) return a;
    if (ub.cls == 2) return b4s_x87_result_p(x, ua.sign, ua.e, (b4s_u128)ua.m << 64, 0, 64);   /* re-encoded */
    int32_t d = ua.e - ub.e;
    uint64_t q = 0;
    int sign = ua.sign;
    b4s_u128 rmag;
    int32_t re;   /* result = rmag * 2^(re - 63) */
    if (d >= 64) {   /* partial remainder: N = 32 + (D mod 32), so D - N is a multiple of 32 (Intel) */
        const int N = 32 + (d & 31);
        b4s_u128 X = (b4s_u128)ua.m << N;
        rmag = X % ub.m;
        re = ua.e - N;
        x->fsw |= B4S_X87_C2;
        return b4s_x87_result_p(x, sign, re, rmag << 64, 0, 64);
    }
    if (d < 0) {
        if (ieee && d == -1 && ua.m > ub.m) {   /* |a| > |b| / 2: quotient 1 */
            rmag = (b4s_u128)2 * ub.m - ua.m;
            re = ua.e;
            sign ^= 1;
            q = 1;
        } else {   /* quotient 0: the dividend, re-encoded (a pseudo-denormal comes back normalized) */
            return b4s_x87_result_p(x, ua.sign, ua.e, (b4s_u128)ua.m << 64, 0, 64);
        }
    } else {
        b4s_u128 X = (b4s_u128)ua.m << d;
        q = (uint64_t)(X / ub.m);
        rmag = X % ub.m;
        re = ub.e;
        if (ieee && (2 * rmag > ub.m || (2 * rmag == ub.m && (q & 1)))) {
            rmag = ub.m - rmag;
            sign ^= 1;
            q++;
        }
    }
    if (q & 4) x->fsw |= B4S_X87_C0;
    if (q & 2) x->fsw |= B4S_X87_C3;
    if (q & 1) x->fsw |= B4S_X87_C1;
    uint16_t c1 = x->fsw & B4S_X87_C1;
    B4SF80 res = b4s_x87_result_p(x, sign, re, rmag << 64, 0, 64);
    if (!rmag) res.se = (uint16_t)(ua.sign << 15);   /* zero remainder: the sign of the dividend */
    x->fsw = (uint16_t)((x->fsw & ~B4S_X87_C1) | c1);
    return res;
}

/* ---- conversions ---- */
B4S_X87FN B4SF80 b4s_x87_from_f32(B4SX87 *x, uint32_t v, int quiet)
{
    int s = v >> 31, be = (v >> 23) & 0xff;
    uint32_t fr = v & 0x7fffff;
    if (be == 0xff) {
        if (!fr) return (B4SF80){1ull << 63, (uint16_t)((s << 15) | 0x7fff)};
        B4SF80 n = {(1ull << 63) | ((uint64_t)fr << 40), (uint16_t)((s << 15) | 0x7fff)};
        if (quiet && !(fr >> 22)) { b4s_x87_raise(x, B4S_X87_IE); n.m |= 1ull << 62; }
        return n;
    }
    if (!be) {
        if (!fr) return (B4SF80){0, (uint16_t)(s << 15)};
        b4s_x87_raise(x, B4S_X87_DE);
        int k = 31 - __builtin_clz(fr);   /* value fr * 2^-149, leading bit k */
        return (B4SF80){(uint64_t)fr << (63 - k), (uint16_t)((s << 15) | (16383 + k - 149))};
    }
    return (B4SF80){(1ull << 63) | ((uint64_t)fr << 40), (uint16_t)((s << 15) | (be - 127 + 16383))};
}
B4S_X87FN B4SF80 b4s_x87_from_f64(B4SX87 *x, uint64_t v, int quiet)
{
    int s = (int)(v >> 63), be = (int)((v >> 52) & 0x7ff);
    uint64_t fr = v & 0xfffffffffffffull;
    if (be == 0x7ff) {
        if (!fr) return (B4SF80){1ull << 63, (uint16_t)((s << 15) | 0x7fff)};
        B4SF80 n = {(1ull << 63) | (fr << 11), (uint16_t)((s << 15) | 0x7fff)};
        if (quiet && !(fr >> 51)) { b4s_x87_raise(x, B4S_X87_IE); n.m |= 1ull << 62; }
        return n;
    }
    if (!be) {
        if (!fr) return (B4SF80){0, (uint16_t)(s << 15)};
        b4s_x87_raise(x, B4S_X87_DE);
        int k = 63 - __builtin_clzll(fr);   /* value fr * 2^-1074, leading bit k */
        return (B4SF80){fr << (63 - k), (uint16_t)((s << 15) | (16383 + k - 1074))};
    }
    return (B4SF80){(1ull << 63) | (fr << 11), (uint16_t)((s << 15) | (be - 1023 + 16383))};
}
B4S_X87FN B4SF80 b4s_x87_from_int(int64_t v)
{
    if (!v) return (B4SF80){0, 0};
    int s = v < 0;
    uint64_t m = s ? 0 - (uint64_t)v : (uint64_t)v;
    int z = __builtin_clzll(m);
    return (B4SF80){m << z, (uint16_t)((s << 15) | (16383 + 63 - z))};
}
/* st0 -> float / double bits (fst m32/m64) */
B4S_X87FN uint64_t b4s_x87_to_fp(B4SX87 *x, B4SF80 a, int dbl)
{
    B4SX87U u = b4s_x87_unpack(a);
    int p = dbl ? 53 : 24, emin = dbl ? -1022 : -126, emax = dbl ? 1023 : 127, fb = dbl ? 52 : 23;
    uint64_t sbit = (uint64_t)u.sign << (dbl ? 63 : 31), expall = dbl ? 0x7ff0000000000000ull : 0x7f800000ull;
    b4s_x87_c1(x, 0);
    if (u.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); return dbl ? 0xfff8000000000000ull : 0xffc00000ull; }
    if (b4s_x87_isnan(u)) {
        if (u.cls == 4) b4s_x87_raise(x, B4S_X87_IE);
        uint64_t fr = ((a.m << 1) >> (64 - fb)) | (1ull << (fb - 1));
        return sbit | expall | fr;
    }
    if (u.cls == 2) return sbit | expall;
    if (u.cls == 0) return sbit;
    unsigned f = 0;
    int up = 0;
    B4SX87R r = b4s_x87_round(u.sign, u.e, (b4s_u128)u.m << 64, 0, p, emin, emax, b4s_x87_rc(x), &f, &up);
    b4s_x87_raise(x, f);
    b4s_x87_c1(x, up);
    if (r.inf) return sbit | expall;
    if (!r.m) return sbit;
    uint64_t frac = r.m >> (64 - p);   /* p bits incl. the leading one when normal */
    if (r.m >> 63) return sbit | ((uint64_t)(r.e - emin + 1) << fb) | (frac & ((1ull << fb) - 1));
    return sbit | frac;   /* subnormal: exponent field 0 */
}
/* st0 -> integer of w bits (fist/fistp: rc of the FCW; fisttp: truncate). Returns the stored bits. */
B4S_X87FN uint64_t b4s_x87_to_int(B4SX87 *x, B4SF80 a, int w, int trunc)
{
    B4SX87U u = b4s_x87_unpack(a);
    uint64_t indef = 1ull << (w - 1);
    b4s_x87_c1(x, 0);
    if (u.cls >= 2) { b4s_x87_raise(x, B4S_X87_IE); return indef; }
    if (u.cls == 0) return 0;
    int rc = trunc ? 3 : b4s_x87_rc(x);
    uint64_t ip;
    b4s_u128 fr;   /* fraction bits, left-aligned in 128 */
    if (u.e >= 64) { b4s_x87_raise(x, B4S_X87_IE); return indef; }
    if (u.e < 0) {   /* |value| < 1: fraction = value * 2^128 (sticky-jammed) */
        ip = 0;
        fr = b4s_shr_jam((b4s_u128)u.m << 64, -u.e - 1);
    } else {
        ip = u.e == 63 ? u.m : u.m >> (63 - u.e);
        fr = u.e == 63 ? 0 : ((b4s_u128)(u.m << (u.e + 1)) << 64);
    }
    b4s_u128 half = (b4s_u128)1 << 127;
    int inexact = fr != 0, up = 0;
    switch (rc) {
    case 0: up = fr > half || (fr == half && (ip & 1)); break;
    case 1: up = inexact && u.sign; break;
    case 2: up = inexact && !u.sign; break;
    default: up = 0; break;
    }
    if (up && ip == ~0ull) { b4s_x87_raise(x, B4S_X87_IE); return indef; }
    ip += up;
    uint64_t lim = 1ull << (w - 1);
    if ((!u.sign && ip >= lim) || (u.sign && ip > lim)) { b4s_x87_raise(x, B4S_X87_IE); return indef; }
    if (inexact) b4s_x87_raise(x, B4S_X87_PE);
    b4s_x87_c1(x, up);
    uint64_t v = u.sign ? 0 - ip : ip;
    return w == 64 ? v : v & ((1ull << w) - 1);
}

/* ---- compares ---- */
/* returns -1 less, 0 equal, 1 greater, 2 unordered; raises IE for SNaN (or any NaN when sig) */
B4S_X87FN int b4s_x87_cmp(B4SX87 *x, B4SF80 a, B4SF80 b, int sig)
{
    B4SX87U ua = b4s_x87_unpack(a), ub = b4s_x87_unpack(b);
    if (ua.cls == 5 || ub.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); return 2; }
    if (b4s_x87_isnan(ua) || b4s_x87_isnan(ub)) {
        if (sig || ua.cls == 4 || ub.cls == 4) b4s_x87_raise(x, B4S_X87_IE);
        return 2;
    }
    if (ua.den || ub.den) b4s_x87_raise(x, B4S_X87_DE);
    if (ua.cls == 0 && ub.cls == 0) return 0;
    if (ua.cls == 0) return ub.sign ? 1 : -1;
    if (ub.cls == 0) return ua.sign ? -1 : 1;
    if (ua.sign != ub.sign) return ua.sign ? -1 : 1;
    int mag;
    if (ua.cls == 2 || ub.cls == 2) mag = (ua.cls == 2) - (ub.cls == 2);
    else if (ua.e != ub.e) mag = ua.e < ub.e ? -1 : 1;
    else mag = ua.m < ub.m ? -1 : ua.m > ub.m ? 1 : 0;
    return ua.sign ? -mag : mag;
}

/* ---- instructions (st(i) = register i of the stack) ---- */
B4S_X87FN void b4s_x87_fld(B4SX87 *x, B4SF80 v) { b4s_x87_c1(x, 0); b4s_x87_push(x, v); }
B4S_INL void b4s_x87_fld_m32(B4SX87 *x, uint64_t ea) { B4SF80 v = b4s_x87_from_f32(x, b4s_ldu32(ea), 1); b4s_x87_fld(x, v); }
B4S_INL void b4s_x87_fld_m64(B4SX87 *x, uint64_t ea) { B4SF80 v = b4s_x87_from_f64(x, b4s_ldu64(ea), 1); b4s_x87_fld(x, v); }
B4S_INL void b4s_x87_fld_m80(B4SX87 *x, uint64_t ea)
{
    B4SF80 v;
    B4S_LDU(v.m, ea, 8);
    B4S_LDU(v.se, ea + 8, 2);
    b4s_x87_fld(x, v);
}
B4S_INL void b4s_x87_fild(B4SX87 *x, uint64_t ea, int w)
{
    int64_t v = w == 16 ? (int64_t)(int16_t)b4s_ldu16(ea) : w == 32 ? (int64_t)(int32_t)b4s_ldu32(ea) : (int64_t)b4s_ldu64(ea);
    b4s_x87_fld(x, b4s_x87_from_int(v));
}
B4S_X87FN void b4s_x87_fld_st(B4SX87 *x, int i) { int uf = 0; B4SF80 v = b4s_x87_get(x, i, &uf); b4s_x87_fld(x, v); }
B4S_X87FN void b4s_x87_fldc(B4SX87 *x, int k)   /* 0: +0.0, 1: +1.0 */
{
    b4s_x87_fld(x, k ? (B4SF80){1ull << 63, 0x3fff} : (B4SF80){0, 0});
}
B4S_X87FN void b4s_x87_fst_m(B4SX87 *x, uint64_t ea, int kind, int pop)   /* kind 32/64: float, 80: raw */
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    if (kind == 80) {
        b4s_x87_c1(x, 0);
        B4S_STU(ea, a.m, 8);
        B4S_STU(ea + 8, a.se, 2);
    } else if (kind == 64) {
        uint64_t v = uf ? 0xfff8000000000000ull : b4s_x87_to_fp(x, a, 1);
        b4s_stu64(ea, v);
    } else {
        uint32_t v = uf ? 0xffc00000u : (uint32_t)b4s_x87_to_fp(x, a, 0);
        b4s_stu32(ea, v);
    }
    if (pop) b4s_x87_pop(x);
}
B4S_X87FN void b4s_x87_fist(B4SX87 *x, uint64_t ea, int w, int trunc, int pop)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    uint64_t v = uf ? 1ull << (w - 1) : b4s_x87_to_int(x, a, w, trunc);
    if (w == 16) b4s_stu16(ea, (uint16_t)v);
    else if (w == 32) b4s_stu32(ea, (uint32_t)v);
    else b4s_stu64(ea, v);
    if (pop) b4s_x87_pop(x);
}
B4S_X87FN void b4s_x87_fst_st(B4SX87 *x, int i, int pop)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    b4s_x87_c1(x, 0);
    b4s_x87_put(x, i, a);
    if (pop) b4s_x87_pop(x);
}
B4S_X87FN void b4s_x87_fxch(B4SX87 *x, int i)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf), b = b4s_x87_get(x, i, &uf);
    b4s_x87_put(x, 0, b);
    b4s_x87_put(x, i, a);
    b4s_x87_c1(x, 0);
}
/* st(d) = st(d) op st(s) (rev: st(s) op st(d)); op 0 add 1 mul 2 sub 3 div */
B4S_X87FN void b4s_x87_op_st(B4SX87 *x, int op, int rev, int d, int s, int pop)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, d, &uf), b = b4s_x87_get(x, s, &uf);
    B4SF80 r = uf ? B4S_X87_INDEF : rev ? b4s_x87_arith(x, op, b, a) : b4s_x87_arith(x, op, a, b);
    b4s_x87_put(x, d, r);
    if (pop) b4s_x87_pop(x);
}
/* st0 = st0 op mem (rev: mem op st0); kind 32/64: float, 16/32/64 int: kind + 100 */
B4S_X87FN void b4s_x87_op_m(B4SX87 *x, int op, int rev, uint64_t ea, int kind)
{
    B4SF80 m = kind == 32 ? b4s_x87_from_f32(x, b4s_ldu32(ea), 0) : kind == 64 ? b4s_x87_from_f64(x, b4s_ldu64(ea), 0)
             : kind == 116 ? b4s_x87_from_int((int16_t)b4s_ldu16(ea)) : kind == 132 ? b4s_x87_from_int((int32_t)b4s_ldu32(ea))
             : b4s_x87_from_int((int64_t)b4s_ldu64(ea));
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    B4SF80 r = uf ? B4S_X87_INDEF : rev ? b4s_x87_arith(x, op, m, a) : b4s_x87_arith(x, op, a, m);
    b4s_x87_put(x, 0, r);
}
B4S_X87FN void b4s_x87_unop(B4SX87 *x, int k)   /* 0 fchs, 1 fabs, 2 fsqrt */
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    if (!uf) {
        if (k == 0) { a.se ^= 0x8000; b4s_x87_c1(x, 0); }
        else if (k == 1) { a.se &= 0x7fff; b4s_x87_c1(x, 0); }
        else a = b4s_x87_sqrt(x, a);
    }
    b4s_x87_put(x, 0, a);
}
B4S_X87FN void b4s_x87_fscale(B4SX87 *x)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf), b = b4s_x87_get(x, 1, &uf);
    b4s_x87_put(x, 0, uf ? B4S_X87_INDEF : b4s_x87_scale(x, a, b));
}
B4S_X87FN void b4s_x87_fprem(B4SX87 *x, int ieee)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf), b = b4s_x87_get(x, 1, &uf);
    b4s_x87_put(x, 0, uf ? B4S_X87_INDEF : b4s_x87_prem(x, a, b, ieee));
}
/* frndint: st0 rounded to an integer by the FCW rounding control (precision control does not apply) */
B4S_X87FN void b4s_x87_frndint(B4SX87 *x)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    if (uf) { b4s_x87_put(x, 0, a); return; }
    B4SX87U u = b4s_x87_unpack(a);
    b4s_x87_c1(x, 0);
    if (u.cls == 5) { b4s_x87_raise(x, B4S_X87_IE); b4s_x87_put(x, 0, B4S_X87_INDEF); return; }
    if (b4s_x87_isnan(u)) { if (u.cls == 4) b4s_x87_raise(x, B4S_X87_IE); b4s_x87_put(x, 0, b4s_x87_quiet(a)); return; }
    if (u.cls != 1) return;   /* zero, infinity: unchanged */
    if (u.den) b4s_x87_raise(x, B4S_X87_DE);
    if (u.e >= 63) { b4s_x87_put(x, 0, b4s_x87_result_p(x, u.sign, u.e, (b4s_u128)u.m << 64, 0, 64)); return; }
    uint64_t ip;
    b4s_u128 fr;
    if (u.e < 0) { ip = 0; fr = b4s_shr_jam((b4s_u128)u.m << 64, -u.e - 1); }
    else { ip = u.m >> (63 - u.e); fr = (b4s_u128)(u.m << (u.e + 1)) << 64; }
    b4s_u128 half = (b4s_u128)1 << 127;
    int inexact = fr != 0, up = 0, rc = b4s_x87_rc(x);
    switch (rc) {
    case 0: up = fr > half || (fr == half && (ip & 1)); break;
    case 1: up = inexact && u.sign; break;
    case 2: up = inexact && !u.sign; break;
    default: up = 0; break;
    }
    ip += up;
    B4SF80 r;
    if (!ip) r = (B4SF80){0, (uint16_t)(u.sign << 15)};
    else { int z = __builtin_clzll(ip); r = (B4SF80){ip << z, (uint16_t)((u.sign << 15) | (16383 + 63 - z))}; }
    if (inexact) b4s_x87_raise(x, B4S_X87_PE);
    b4s_x87_c1(x, up);
    b4s_x87_put(x, 0, r);
}
/* fxtract: st0 = significand (exponent 0x3fff), then push... st1 = the unbiased exponent */
B4S_X87FN void b4s_x87_fxtract(B4SX87 *x)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    B4SF80 sig, ex;
    B4SX87U u = b4s_x87_unpack(a);
    b4s_x87_c1(x, 0);
    if (uf || u.cls == 5) {
        if (!uf) b4s_x87_raise(x, B4S_X87_IE);
        sig = ex = B4S_X87_INDEF;
    } else if (b4s_x87_isnan(u)) {
        if (u.cls == 4) b4s_x87_raise(x, B4S_X87_IE);
        sig = ex = b4s_x87_quiet(a);
    } else if (u.cls == 2) {
        sig = a;
        ex = (B4SF80){1ull << 63, 0x7fff};
    } else if (u.cls == 0) {
        b4s_x87_raise(x, B4S_X87_ZE);
        sig = a;
        ex = (B4SF80){1ull << 63, 0xffff};
    } else {
        if (u.den) b4s_x87_raise(x, B4S_X87_DE);
        sig = (B4SF80){u.m, (uint16_t)((u.sign << 15) | 0x3fff)};
        ex = b4s_x87_from_int(u.e);
    }
    b4s_x87_put(x, 0, ex);
    b4s_x87_push(x, sig);
}
/* fcomi/fucomi (+p): returns ZF|PF|CF in RFLAGS bit positions */
B4S_X87FN unsigned b4s_x87_fcomi(B4SX87 *x, int i, int sig, int pop)
{
    int uf = 0;
    B4SF80 a = b4s_x87_get(x, 0, &uf), b = b4s_x87_get(x, i, &uf);
    int c = uf ? 2 : b4s_x87_cmp(x, a, b, sig);
    if (!uf) b4s_x87_c1(x, 0);
    if (pop) b4s_x87_pop(x);
    return c == 2 ? 0x45 : c == 0 ? 0x40 : c < 0 ? 0x01 : 0;
}
/* fcom/fucom/ftst (+p/pp): C3 C2 C0 */
B4S_X87FN void b4s_x87_fcom(B4SX87 *x, B4SF80 b, int buf, int sig, int pops)
{
    int uf = buf;
    B4SF80 a = b4s_x87_get(x, 0, &uf);
    int c = uf ? 2 : b4s_x87_cmp(x, a, b, sig);
    x->fsw &= (uint16_t)~(B4S_X87_C0 | B4S_X87_C1 | B4S_X87_C2 | B4S_X87_C3);
    if (c == 2) x->fsw |= B4S_X87_C0 | B4S_X87_C2 | B4S_X87_C3;
    else if (c == 0) x->fsw |= B4S_X87_C3;
    else if (c < 0) x->fsw |= B4S_X87_C0;
    while (pops-- > 0) b4s_x87_pop(x);
}
B4S_X87FN void b4s_x87_fcom_st(B4SX87 *x, int i, int sig, int pops)
{
    int uf = 0;
    B4SF80 b = b4s_x87_get(x, i, &uf);
    b4s_x87_fcom(x, b, uf, sig, pops);
}
B4S_X87FN void b4s_x87_fcmov(B4SX87 *x, int i)
{
    int uf = 0;
    B4SF80 b = b4s_x87_get(x, i, &uf);
    b4s_x87_c1(x, 0);
    b4s_x87_put(x, 0, b);
}
B4S_X87FN uint16_t b4s_x87_fnstsw(const B4SX87 *x) { return x->fsw; }
B4S_X87FN void b4s_x87_fnclex(B4SX87 *x) { x->fsw &= (uint16_t)~0x80ffu; }
B4S_X87FN void b4s_x87_fninit(B4SX87 *x) { x->fcw = 0x037f; x->fsw = 0; x->ftw = 0; }
B4S_X87FN void b4s_x87_fldcw(B4SX87 *x, uint64_t ea)
{
    x->fcw = (b4s_ldu16(ea) & 0x1f3f) | 0x40;   /* reserved: bit 6 reads as 1, bits 7 and 13..15 as 0 */
    if (x->fsw & ~x->fcw & 0x3f) x->fsw |= B4S_X87_ES | B4S_X87_B;
    else x->fsw &= (uint16_t)~(B4S_X87_ES | B4S_X87_B);
}
/* full tag of R[p]: 0 valid, 1 zero, 2 special, 3 empty */
B4S_X87FN unsigned b4s_x87_tag(const B4SX87 *x, int p)
{
    if (!((x->ftw >> p) & 1)) return 3;
    B4SF80 v = b4s_x87_rd(x, p);
    int be = v.se & 0x7fff;
    if (be == 0x7fff || (be == 0 && v.m) || (be && !(v.m >> 63))) return 2;
    return be == 0 && !v.m ? 1 : 0;
}
/* fnstenv/fldenv, 28-byte 32-bit format; fnstenv then masks all exceptions */
B4S_X87FN void b4s_x87_fnstenv(B4SX87 *x, uint64_t ea)
{
    uint32_t env[7] = {0xffff0000u | x->fcw, 0xffff0000u | x->fsw, 0xffff0000u, 0, 0, 0, 0xffff0000u};
    for (int p = 0; p < 8; p++) env[2] |= b4s_x87_tag(x, p) << (2 * p);
    B4S_STU(ea, env, 28);
    x->fcw |= 0x3f;
    x->fsw &= (uint16_t)~(B4S_X87_ES | B4S_X87_B);
}
B4S_X87FN void b4s_x87_fldenv(B4SX87 *x, uint64_t ea)
{
    uint32_t env[7];
    B4S_LDU(env, ea, 28);
    x->fcw = (uint16_t)((env[0] & 0x1f3f) | 0x40);
    x->fsw = (uint16_t)env[1] & (uint16_t)~(B4S_X87_ES | B4S_X87_B);   /* the summary bits follow flags and masks */
    if (x->fsw & ~x->fcw & 0x3f) x->fsw |= B4S_X87_ES | B4S_X87_B;
    x->ftw = 0;
    for (int p = 0; p < 8; p++)
        if (((env[2] >> (2 * p)) & 3) != 3) x->ftw |= (uint8_t)(1u << p);
}

/* Segment selectors (mov r/m, sreg) and fxsave as this runtime's FEX produces them, so the generated code
 * writes what FEX would (libc getcontext 0x1593cd0 saves both; its escapes made FEX record the escape's
 * return marker as the context's rip, ABI 3). FEX (third_party/FEX, OpcodeDispatcher) reads the thread's
 * cs_idx/ss_idx/ds_idx/es_idx, which b4s/cpu_fex.cpp sets to cs = DEFAULT_USER_CS << 3 = 0x30 and leaves 0,
 * and gives 0 for fs/gs in 64-bit mode. B4S_FXSAVE_HOST=1 (the x86 difftest host, through the out dir's
 * cflags.txt) gives a Linux x86-64 process's values instead (cs 0x33, ss 0x2b). */
#if defined(B4S_FXSAVE_HOST) && B4S_FXSAVE_HOST
#define B4S_SEL_CS 0x33
#define B4S_SEL_SS 0x2b
#else
#define B4S_SEL_CS 0x30
#define B4S_SEL_SS 0
#endif
#define B4S_SEL_DS 0
#define B4S_SEL_ES 0
#define B4S_SEL_FS 0
#define B4S_SEL_GS 0

/* fxsave / fxsave64 (OpDispatchBuilder::FXSaveOp): FCW, FSW (with TOP and C0..C3), the abridged FTW,
 * FIP (FEX's x87 FIP, which it records only with JITFeatures ENABLEX87FIP: 0; 4 bytes without REX.W, 8
 * with), ST0..ST7 in logical order in 16-byte slots (bytes 10..15 zero: FEX stores its zero-extended
 * 128-bit register), MXCSR & 0xFFC0 and MXCSR_MASK 0xFFC0 (FEX keeps FZ, RC, the masks and DAZ),
 * XMM0..XMM15. FEX leaves byte 5, FOP, FCS, FDP, FDS and bytes 416..511 as they were. B4S_FXSAVE_HOST: as
 * an x86 CPU writes it with FOP/FIP/FDP clear (after FNINIT, no x87 instruction since): bytes 5..23 zero,
 * MXCSR as is, MXCSR_MASK 0xFFFF. */
/* not B4S_X87FN: no cold (optsize) for code that copies B4SVec (see B4S_COLD_MODE) */
static __attribute__((unused, noinline)) void b4s_fxsave(const B4SX87 *x, uint32_t mxcsr, const B4SVec *xmm,
                                                          uint64_t ea, int rexw)
{
    uint8_t head[32];
    memset(head, 0, sizeof(head));
    memcpy(head + 0, &x->fcw, 2);
    memcpy(head + 2, &x->fsw, 2);
    head[4] = x->ftw;
#if defined(B4S_FXSAVE_HOST) && B4S_FXSAVE_HOST
    (void)rexw;
    uint32_t mx[2] = {mxcsr, 0xffffu};
    memcpy(head + 24, mx, 8);
    B4S_STU(ea, head, 32);
#else
    const uint64_t fip = 0;
    B4S_STU(ea, head, 5);                 /* FCW, FSW, FTW */
    B4S_STU(ea + 8, fip, rexw ? 8 : 4);   /* FIP */
    uint32_t mx[2] = {mxcsr & 0xffc0u, 0xffc0u};
    B4S_STU(ea + 24, mx, 8);
#endif
    const int top = (x->fsw >> 11) & 7;
    for (int i = 0; i < 8; i++) {
        uint8_t slot[16];
        memset(slot, 0, sizeof(slot));
        memcpy(slot, x->r[(top + i) & 7], 10);
        B4S_STU(ea + 32 + 16 * (uint64_t)i, slot, 16);
    }
    for (int i = 0; i < 16; i++) B4S_STU(ea + 160 + 16 * (uint64_t)i, xmm[i].u8, 16);
}

#endif
