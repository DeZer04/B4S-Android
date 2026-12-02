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
    if (!df) {
        uint64_t s = *rsi, d = *rdi, bytes = cnt * n;
        if (d - s >= bytes) {   /* the destination does not start inside (src, src+bytes): same as memmove */
            memmove(B4S_PTR(void, d), B4S_PTR(const void, s), bytes);
        } else {
            for (uint64_t i = 0; i < cnt; i++) b4s_ststr(d + i * n, b4s_ldstr(s + i * n, n), n);
        }
        *rsi = s + bytes; *rdi = d + bytes;
    } else {
        for (uint64_t i = 0; i < cnt; i++) b4s_movs(rsi, rdi, n, 1);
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
    if (!df && n == 1) {
        memset(B4S_PTR(void, *rdi), (int)(uint8_t)v, cnt);
        *rdi += cnt;
    } else {
        for (uint64_t i = 0; i < cnt; i++) b4s_stos(rdi, v, n, df);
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

#endif
