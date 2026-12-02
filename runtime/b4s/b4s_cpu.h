/* B4S-Android guest CPU: FEXCore runs the game's x86-64 code; this is the C interface the
 * runtime (pcport/) and the loader use. Guest and host share one address space
 * (guest address == host address). See cpu_fex.cpp. */
#ifndef B4S_CPU_H
#define B4S_CPU_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Creates the FEXCore context, the stub area and the SIGBUS/SIGSEGV handlers.
 * Call once, before any other b4s_cpu/b4s_guest function. 0 on success. */
int b4s_cpu_init(void);

/* FS and GS base of the calling thread's guest state (the PS4 TCB). May be called before
 * the thread's first guest call; it is applied when the guest state is created. */
void b4s_cpu_set_tls(void *tcb);

/* Guest stack for the calling thread, used by its outermost guest call. base == NULL
 * allocates one of `size` bytes (freed by b4s_cpu_thread_exit). Without a call, the
 * first guest call on the thread allocates a default 2 MiB stack. */
void b4s_cpu_set_guest_stack(void *base, uint64_t size);

/* Host -> guest: runs the guest function at `fn` (SysV ABI) on the calling thread and
 * returns its rax. Works nested inside HLE calls: it then continues on the guest's
 * current stack and restores the interrupted guest state afterwards. */
uint64_t b4s_guest_call(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
#define B4S_GUEST_CALL0(fn) b4s_guest_call((uint64_t)(uintptr_t)(fn), 0, 0, 0, 0, 0, 0)
#define B4S_GUEST_CALL1(fn, a) b4s_guest_call((uint64_t)(uintptr_t)(fn), (uint64_t)(uintptr_t)(a), 0, 0, 0, 0, 0)
#define B4S_GUEST_CALL2(fn, a, b) \
    b4s_guest_call((uint64_t)(uintptr_t)(fn), (uint64_t)(uintptr_t)(a), (uint64_t)(uintptr_t)(b), 0, 0, 0, 0)
#define B4S_GUEST_CALL3(fn, a, b, c) \
    b4s_guest_call((uint64_t)(uintptr_t)(fn), (uint64_t)(uintptr_t)(a), (uint64_t)(uintptr_t)(b), (uint64_t)(uintptr_t)(c), 0, 0, 0)
#define B4S_GUEST_CALL4(fn, a, b, c, d)                                                                                       \
    b4s_guest_call((uint64_t)(uintptr_t)(fn), (uint64_t)(uintptr_t)(a), (uint64_t)(uintptr_t)(b), (uint64_t)(uintptr_t)(c), \
                   (uint64_t)(uintptr_t)(d), 0, 0)

/* Guest -> host: address of an x86-64 stub in guest memory that calls the native
 * function `fn` with the guest's SysV arguments (rdi, rsi, rdx, rcx, r8, r9, then the
 * guest stack; xmm0-7) mapped onto AAPCS64, and returns x0 in rax and v0 in xmm0.
 * `name` is kept for diagnostics. Returns 0 when the stub table is full. */
uint64_t b4s_host_stub(const void *fn, const char *name);

/* B4S: a stub whose body runs in guest code (no guest->host call): memcpy as rep movsb, memset as
 * rep stosb (a null pointer still calls `fn`), or a constant 0. Returns 0 when the table is full. */
enum { B4S_INLINE_MEMCPY = 1, B4S_INLINE_MEMSET = 2, B4S_INLINE_RETURN0 = 3 };
uint64_t b4s_host_stub_inline(const void *fn, const char *name, int kind);

/* Releases the calling thread's guest state (call when a guest thread ends). */
void b4s_cpu_thread_exit(void);

/* Number of guest->host calls so far (diagnostics). */
uint64_t b4s_cpu_hle_calls(void);

/* Import name of the HLE function the calling thread is running (NULL when none), and the
 * guest address that called its stub (crash reports). */
const char *b4s_cpu_current_hle(uint64_t *guest_call_site);

#ifdef __cplusplus
}
#endif
#endif
