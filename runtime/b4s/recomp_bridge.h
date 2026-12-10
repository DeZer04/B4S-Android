/* B4S static recompilation, the runtime side: loads a recompiled module (B4S_RECOMP=<.so>) and connects
 * it with FEX, so recompiled functions run natively and everything else keeps running under FEX.
 * Implemented in b4s/recomp_bridge.cpp (+ recomp_bridge.S); design and phone test plan in
 * docs/research/recomp-bridge.md; the generated code's contract is runtime/recomp/include/b4s_recomp.h.
 * Nothing here does anything while B4S_RECOMP is unset. */
#ifndef B4S_RECOMP_BRIDGE_H
#define B4S_RECOMP_BRIDGE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct B4SRecompCtx;
struct B4SRecompEntry;

/* The trampoline of recompiled function k traps with `syscall`, eax = B4S_RECOMP_ENTRY_TAG | k
 * (cpu_fex.cpp HandleSyscall hands those to b4s_recomp_enter_from_fex). */
#define B4S_RECOMP_ENTRY_TAG 0x40000000u
#define B4S_RECOMP_ENTRY_MASK 0x00FFFFFFu

/* Loads B4S_RECOMP and patches the entries of the recompiled functions. cpu_fex.cpp calls it once, from
 * the first b4s_guest_call, after the loader has relocated and patched the image and before any guest
 * code has run (so FEX has compiled nothing that the patches would make stale). */
void b4s_recomp_bridge_init(void);

/* Is pc inside the loaded module's code? (cpu_fex.cpp OnSigbus: unaligned acquire/release accesses in
 * native code are emulated like FEX's own.) Async-signal-safe. */
int b4s_recomp_owns_pc(uintptr_t pc);
/* OnSigbus emulated one such access at pc (counted for the 10 s report: each costs a signal, where FEX's
 * JIT backpatches the instruction once). Async-signal-safe. */
void b4s_recomp_note_unaligned(uintptr_t pc);

/* The image offset of the recompiled function the calling thread runs natively (the activation last
 * entered from FEX), 0 while it runs guest code under FEX or none: for B4S_JIT_PROFILE. */
extern __thread uint64_t b4s_recomp_native_fn;

/* Proposed contract addition (not yet in b4s_recomp.h): an optional module export
 * `const B4SRecompSrcInfo b4s_recomp_src[]`, parallel to b4s_recomp_table (without its terminator): each
 * function's size in bytes (from its FDE) and the FNV-1a 32 hash of the bytes it was lifted from. With it
 * the bridge skips functions the loaded image differs in (the loader's own patches: label waits, frame
 * step limit, 30 fps mode, --patches) and functions too small for the 5-byte entry patch. */
#ifndef B4S_RECOMP_SRC_INFO_DEFINED
#define B4S_RECOMP_SRC_INFO_DEFINED
typedef struct B4SRecompSrcInfo {
    uint32_t size;
    uint32_t fnv1a;
} B4SRecompSrcInfo;
#endif

/* Proposed contract addition, agreed with the lifter (2026-12-02): an optional module export
 * `const B4SRecompVariant b4s_recomp_variants[]` (sorted by image offset, several entries per offset
 * allowed, terminated by {0}): lifts of a function's bytes as a boot patch file (or another patch) leaves
 * them. Per offset the bridge takes the first candidate whose hash matches the loaded image: the original
 * (b4s_recomp_table + b4s_recomp_src, whose size must cover every byte a variant changes), then the
 * variants in table order; none matching = the function runs under FEX. Generated code reaches an offset
 * with variants only through b4s_recomp_call, so it gets the chosen one. */
#ifndef B4S_RECOMP_VARIANT_DEFINED
#define B4S_RECOMP_VARIANT_DEFINED
typedef struct B4SRecompVariant {
    uint64_t image_offset;
    uint32_t size;  /* bytes hashed from the entry */
    uint32_t fnv1a; /* FNV-1a 32 of them with this variant's patch applied */
    void (*fn)(struct B4SRecompCtx *c);
    const char *label; /* diagnostics: the patch file(s) */
} B4SRecompVariant;
#endif

/* Module glue (tools/recomp/build_module.sh): the module defines b4s_recomp_call / b4s_recomp_escape as
 * forwarders and exports b4s_recomp_module_bind, which the bridge calls after dlopen with its own entry
 * points. An app's libmain.so is not in the global symbol scope of the libraries it dlopens, so the
 * module cannot link against the runtime's symbols directly. */
typedef void (*B4SRecompRuntimeFn)(struct B4SRecompCtx *c, uint64_t address);
typedef void (*B4SRecompBindFn)(B4SRecompRuntimeFn call, B4SRecompRuntimeFn escape);

/* Registers a module's table without dlopen (also the second half of loading a .so): ABI check (1 to 3),
 * variant choice, lookup table, entry patches. src and variants may be NULL; bind may be NULL when the
 * generated code links against b4s_recomp_call directly (tools/recomp/bridge_test on qemu). 0 on success. */
int b4s_recomp_bridge_load_table(const struct B4SRecompEntry *table, unsigned abi, const B4SRecompSrcInfo *src,
                                 const B4SRecompVariant *variants, B4SRecompBindFn bind, const char *what);

/* Host wrappers around recompiled functions (B4S_NDRAW_STATS, b4s/ndraw_stats.cpp, is the first user).
 * Replaces the recompiled function at image_offset by `wrapper` everywhere native code or FEX reaches it:
 * its entry from FEX (the trampoline), b4s_recomp_call, and direct calls between generated functions (the
 * lifter calls a known target as a plain C call, g_<offset>(c), which no table sees: on arm64 the module's
 * `bl`/`b` to it are redirected through a veneer page next to the module; B4S, 2026-12-11: one of the pages
 * reserved right after the module when the bridge loaded it on Android, else one searched for near it).
 * *original gets the function the wrapper calls (the chosen original or variant); the wrapper must pass c on
 * unchanged unless it means to change the guest's state. Call it after the module is loaded and before any
 * guest code runs (cpu_fex.cpp runs b4s_recomp_bridge_init, and then b4s_ndraw_init, from the first guest
 * call). Returns the number of
 * direct call sites redirected (0 on hosts other than arm64), or -1 with a log line and nothing changed:
 * no module, not a recompiled function of it, guest code ran already, or the call sites could not be
 * patched. Without wraps nothing changes (the dispatch cost is the same). */
int b4s_recomp_bridge_wrap(uint64_t image_offset, void (*wrapper)(struct B4SRecompCtx *c),
                           void (**original)(struct B4SRecompCtx *c));

/* b4s/ndraw_stats.cpp: B4S_NDRAW_STATS / B4S_NDRAW_DUMP (docs/research/ndraw-native-feasibility.md, Phase 1);
 * b4s_recomp_bridge_init calls it once at its end, module loaded or not (weak: the bridge tests leave it out). */
void b4s_ndraw_init(void) __attribute__((weak));
/* b4s/diag_22690.cpp: B4S_DIAG_22690 near-miss telemetry, after b4s_ndraw_init (weak, as that one). */
void b4s_diag_init(void) __attribute__((weak));
/* b4s/job_guard.cpp: B4S_JOB_GUARD, guards for the 1.1.0 JobThread crash sites (docs/research/jobcrash-2026-12-10.md),
 * after b4s_diag_init (weak, as those). */
void b4s_job_guard_init(void) __attribute__((weak));

/* Implemented in cpu_fex.cpp (kept out of b4s_cpu.h, which every runtime file includes): HLE imports
 * called from recompiled native code instead of through the stub's syscall.
 * b4s_cpu_hle_stub_info: is `address` the start of an HLE stub (b4s_host_stub, b4s_host_stub_inline)
 * whose import is resolved? Then 1 with its index, host function and name; 0 otherwise.
 * b4s_cpu_hle_begin / b4s_cpu_hle_end bracket such a call with what the syscall path does around it:
 * the call counts (b4s_cpu_hle_calls, B4S_HLE_STATS), the current import for crash reports and
 * B4S_JIT_PROFILE, and the host FPCR while the host function runs. */
typedef struct B4SHleScope {
    const char *outer_hle;
    uint64_t outer_site, guest_fpcr, start;
    uint32_t index, switched;
} B4SHleScope;
int b4s_cpu_hle_stub_info(uint64_t address, uint32_t *index, const void **fn, const char **name);
void b4s_cpu_hle_begin(uint32_t index, uint64_t call_site, B4SHleScope *scope);
void b4s_cpu_hle_end(const B4SHleScope *scope);

/* recomp_bridge.S: calls the AAPCS64 function fn with x0-x7 = gpr, q0-q7 = vec (8 x 16 B) and nstack
 * 8-byte words from stack on the native stack; ret[0] = x0, ret[1] = x1, ret[2..3] = q0, ret[4..5] = q1. */
void b4s_recomp_host_call(const void *fn, const uint64_t gpr[8], const void *vec, const uint64_t *stack, uint64_t nstack,
                          uint64_t ret[6]);

#ifdef __cplusplus
}
namespace FEXCore::Core {
struct CpuStateFrame;
}
/* HandleSyscall, eax = B4S_RECOMP_ENTRY_TAG | k: FEX-run code called recompiled function k. Runs it
 * natively and leaves the frame's state so that FEX continues at the caller's return address. */
void b4s_recomp_enter_from_fex(FEXCore::Core::CpuStateFrame *frame, uint32_t k);
#endif

#endif
