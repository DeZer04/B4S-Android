/* B4S static recompilation: differential test harness (tools/recomp/difftest/README.md).
 *
 * Runs a guest function natively (the image's x86-64 code, on an x86-64 Linux host) and its generated C
 * (g_<hex>, from the lifter's b4s_recomp_table) on the same inputs and compares everything afterwards: all
 * GPRs, CF PF ZF SF OF DF (AF and flags the function leaves undefined are reported as soft differences),
 * ymm0-15, MXCSR control bits, the x87 state (contract ABI 2: fcw, fsw, abridged tags and the tagged
 * registers, from FXSAVE), memory (the image's writable segments, the scratch arena, the guest stack) and
 * the sequence of import calls with their arguments.
 *
 *   - The linked boot image (BBPROBE5, as runtime/b4s/loader.c reads it) is mapped at 0x800000000 with its
 *     relocations. Natively linked libc imports point into the image; the other function imports point into
 *     a PROT_NONE trap page (one 16-byte slot each); each data import gets a page of fixed pseudo-random
 *     bytes (--data-import-na: trap pages, the case is "not applicable").
 *   - Import calls are emulated identically on both sides (rax = rdx = 0, xmm0 = xmm1 = 0, the callee pops
 *     the return address) and logged with rdi rsi rdx rcx r8 r9 rsp xmm0-3; the logs must match.
 *     --import-na: a test reaching an import is "not applicable" instead.
 *   - Inputs per (function, seed) are deterministic: GPRs from edge cases, random values, a per-seed value
 *     pool (also sprinkled into memory, so equality branches get taken) and pointers into a 64 MiB arena that
 *     is filled lazily, page by page on first touch (random bytes, arena pointers, small ints, floats, pool
 *     values; the same page always gets the same bytes within a seed); xmm/ymm with float edge cases (NaN,
 *     inf, denormals, 2^31...); random CF PF AF ZF SF OF. Globals the function addresses rip-relatively
 *     (g= in the list) get arena pointers or random values in some seeds. A native fault near an input
 *     register's value retries the seed with that register turned into an arena pointer.
 *   - Native run: dt_tramp.S. Generated run: B4SRecompCtx with the same registers and the same return
 *     address at [rsp] (the harness's landing pad), then g_<hex>(ctx).
 *   - b4s_recomp_call (test version): import traps as above; anything else runs natively (as the runtime's
 *     FEX fallback would) with the pushed return address swapped for the landing pad. b4s_recomp_escape:
 *     recorded; by default the rest runs natively from that address (it returns through the landing pad).
 *   - Faults: both runs faulting with the same signal (and the same address for SIGSEGV/SIGBUS) make the
 *     case "not applicable"; any other difference is a failure. Each function runs in its own fork()ed
 *     child, so a generated function that corrupts the process shows up as "crash".
 *
 * Bridge mode (-DDT_BRIDGE, dt_bridge.cpp, run.sh DT_BRIDGE=1): runtime/b4s/recomp_bridge.cpp provides
 * b4s_recomp_call / b4s_recomp_escape and the generated side is entered through the bridge's FEX entry
 * path, so the bridge's call paths are tested against native execution too.
 *
 * Output: one JSON line per function (summarize.py turns them into the text report).
 */
#define _GNU_SOURCE
#include "b4s_recomp.h"
#ifdef DT_BRIDGE
#include "recomp_bridge.h"
#endif

#include <dlfcn.h>
#include <errno.h>
#include <immintrin.h>
#include <inttypes.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define PAGE ((uint64_t)4096)
#define ROUND_PAGE(x) (((x) + PAGE - 1) & ~(PAGE - 1))
#define IMAGE_BASE ((uint64_t)B4S_RECOMP_IMAGE_BASE)
#define FTRAP_BASE ((uint64_t)0x700000000) /* function import i: FTRAP_BASE + 16 i (PROT_NONE) */
#define DTRAP_BASE ((uint64_t)0x710000000) /* data import k-th referenced: DTRAP_BASE + PAGE k + addend */
#define ARENA_BASE ((uint64_t)0x600000000)
#define ARENA_BYTES ((uint64_t)64 << 20)   /* PROT_NONE until touched, then filled page by page */
#define ARENA_PAGES (ARENA_BYTES / PAGE)
#define ANCHORS 4
#define ANCHOR(i) (ARENA_BASE + (2 * (uint64_t)(i) + 1) * (ARENA_BYTES / 8)) /* pointers cluster here */
#define MAX_TOUCHED 4096                  /* pages per run (16 MiB) */
#define STACK_BASE ((uint64_t)0x500000000)
#define STACK_SIZE ((uint64_t)0x20000)
#define STACK_DATA (STACK_BASE + PAGE) /* guard page below and above */
#define STACK_TOP (STACK_DATA + STACK_SIZE)
#define RSP_IN (STACK_TOP - 0x1000 - 8) /* [rsp] = return address, rsp + 8 16-byte aligned; 4 KiB of "caller frame" above */
#define FLAGS_IN 0x8D5u                  /* CF PF AF ZF SF OF */
#define FLAGS_CMP (B4S_CF | B4S_PF | B4S_ZF | B4S_SF | B4S_OF | B4S_DF)
#define MXCSR_CONTROL 0xFFC0u
#define MAX_IMPORT_CALLS 64
#define MAX_GLOBALS 32

/* ---- native state (layout shared with dt_tramp.S) ---- */
typedef struct DtState {
    uint64_t gpr[16];
    uint64_t rflags;
    uint32_t mxcsr, pad;
    uint64_t pad2[2];
    B4SVec ymm[16] __attribute__((aligned(32)));
    B4SX87 x87; /* not touched by dt_tramp.S: it goes through dt_fx_in / dt_fx_out (FXRSTOR / FXSAVE) */
} DtState;
_Static_assert(offsetof(DtState, rflags) == 128, "DtState layout");
_Static_assert(offsetof(DtState, mxcsr) == 136, "DtState layout");
_Static_assert(offsetof(DtState, ymm) == 160, "DtState layout");

DtState dt_in __attribute__((aligned(64)));
DtState dt_out __attribute__((aligned(64)));
uint8_t dt_fx_in[512] __attribute__((aligned(64)));  /* FXRSTOR image: x87 state from dt_in.x87 */
uint8_t dt_fx_out[512] __attribute__((aligned(64))); /* FXSAVE after the guest code returned */
uint64_t dt_target, dt_host_rsp;
void dt_native_call(void);
static void native_call(void); /* dt_native_call with the x87 state converted (below) */
extern char dt_native_landing[];

static const char *const GPR_NAME[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                         "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
static const int ARG_REG[6] = {B4S_RDI, B4S_RSI, B4S_RDX, B4S_RCX, B4S_R8, B4S_R9};

/* The generated module's table (weak: --twin runs without one). */
extern const B4SRecompEntry b4s_recomp_table[] __attribute__((weak));
extern const unsigned b4s_recomp_abi __attribute__((weak));

static struct {
    int seeds, jobs, verbose, only_seed, escape_native, twin, mxcsr_modes, max_details, fork, import_na, data_import_na;
    int flags_soft, native_ms, gen_ms, child_s, x87, x87_modes;
} cfg = {24, 1, 0, -1, 1, 0, 0, 3, 1, 0, 0, 0, 300, 3000, 300, 1, 0};

static __attribute__((noreturn, format(printf, 1, 2))) void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("difftest: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(2);
}

/* ---- random numbers (xoshiro256**) ---- */
typedef struct { uint64_t s[4]; } Rng;
static inline uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
static uint64_t rnext(Rng *g) {
    uint64_t *s = g->s;
    const uint64_t r = rotl(s[1] * 5, 7) * 9, t = s[1] << 17;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3]; s[2] ^= t; s[3] = rotl(s[3], 45);
    return r;
}
static void rseed(Rng *g, uint64_t x) {
    for (int i = 0; i < 4; ++i) {
        uint64_t z = (x += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        g->s[i] = z ^ (z >> 31);
    }
}
static uint64_t rbelow(Rng *g, uint64_t n) { return rnext(g) % n; }

/* ---- boot image ---- */
typedef struct { uint64_t addr, size, flags; } Seg;
static uint64_t image_size, nseg, import_count;
static Seg segs[64];
static char (*import_names)[128];
static int data_slot_import[256], ndata_slots; /* data import page k -> import index */

static uint64_t rd64(FILE *f) {
    uint64_t v;
    if (fread(&v, 8, 1, f) != 1) die("truncated boot image");
    return v;
}
static void map_fixed(uint64_t addr, uint64_t size, int prot) {
    void *p = mmap((void *)addr, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
    if (p != (void *)addr) die("cannot map %#" PRIx64 "+%#" PRIx64 ": %s", addr, size, strerror(errno));
}
static void load_image(const char *path) {
    FILE *f = fopen(path, "rb");
    char magic[8];
    if (!f || fread(magic, 1, 8, f) != 8 || memcmp(magic, "BBPROBE5", 8)) die("%s is not a BBPROBE5 boot image", path);
    const uint64_t size = rd64(f), entry = rd64(f), ns = rd64(f), nr = rd64(f), ni = rd64(f), caps = rd64(f);
    if (!size || size > 512ull << 20 || entry >= size || !ns || ns > 64 || nr > 1000000 || ni > 100000)
        die("boot image limits exceeded");
    for (int i = 0; i < 5; ++i) rd64(f); /* procparam, main TLS */
    const uint64_t nm = rd64(f);
    if (nm > 16) die("bad module count");
    for (uint64_t i = 0; i < nm * 7; ++i) rd64(f);
    const uint64_t nb = rd64(f);
    if (nb > ni) die("bad binding count");
    uint64_t *binding = calloc(ni + 1, 8);
    for (uint64_t i = 0; i < nb; ++i) {
        const uint64_t index = rd64(f), address = rd64(f);
        rd64(f);
        if (index >= ni) die("bad binding");
        binding[index] = address;
    }
    nseg = ns;
    for (uint64_t i = 0; i < ns; ++i) {
        segs[i].addr = rd64(f); segs[i].size = rd64(f); segs[i].flags = rd64(f);
        if (segs[i].addr > size || segs[i].size > size - segs[i].addr) die("bad segment");
    }
    import_count = ni;
    import_names = calloc(ni + 1, 128);
    if (fread(import_names, 128, ni, f) != ni) die("truncated import names");
    for (uint64_t i = 0; i < ni; ++i) import_names[i][127] = 0;
    uint64_t (*reloc)[4] = malloc((nr + 1) * 32);
    if (fread(reloc, 32, nr, f) != nr) die("truncated relocations");
    map_fixed(IMAGE_BASE, ROUND_PAGE(size), PROT_READ | PROT_WRITE);
    map_fixed(FTRAP_BASE, ROUND_PAGE(ni * 16 + 1), PROT_NONE);
    int *slot_of = malloc((ni + 1) * sizeof *slot_of);
    for (uint64_t i = 0; i <= ni; ++i) slot_of[i] = -1;
    uint8_t *image = (uint8_t *)IMAGE_BASE;
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) die("incorrect memory image size");
    fclose(f);
    image_size = size;
    for (uint64_t i = 0; i < nr; ++i) {
        const uint64_t target = reloc[i][0], kind = reloc[i][1], value = reloc[i][2], addend = reloc[i][3];
        uint64_t v;
        if (target + 8 > size || kind > 2 || (kind && value >= ni)) die("bad relocation %" PRIu64, i);
        if (!kind) v = IMAGE_BASE + value;
        else if ((caps & 1) && binding[value]) v = IMAGE_BASE + binding[value] + addend; /* linked libc in the image */
        else if (kind == 1) v = FTRAP_BASE + 16 * value;
        else {
            if (slot_of[value] < 0) {
                if (ndata_slots == 256) die("too many data imports");
                data_slot_import[ndata_slots] = (int)value;
                slot_of[value] = ndata_slots++;
            }
            v = DTRAP_BASE + PAGE * (uint64_t)slot_of[value] + addend;
        }
        memcpy(image + target, &v, 8);
    }
    free(reloc);
    free(binding);
    free(slot_of);
    /* data imports the runtime would serve (e.g. __stack_chk_guard): fixed pseudo-random contents, or traps */
    map_fixed(DTRAP_BASE, (uint64_t)(ndata_slots + 1) * PAGE, cfg.data_import_na ? PROT_NONE : PROT_READ | PROT_WRITE);
    if (!cfg.data_import_na) {
        uint64_t *q = (uint64_t *)DTRAP_BASE;
        for (uint64_t i = 0; i < (uint64_t)ndata_slots * PAGE / 8; ++i)
            q[i] = (i * 0x9E3779B97F4A7C15ull) ^ (i >> 3) * 0xD1B54A32D192ED03ull;
    }
    if (mprotect(image, ROUND_PAGE(size), PROT_NONE)) die("mprotect");
    for (uint64_t i = 0; i < ns; ++i) {
        const int fl = (int)segs[i].flags;
        const int prot = (fl & 4 ? PROT_READ : 0) | (fl & 2 ? PROT_WRITE : 0) | (fl & 1 ? PROT_EXEC : 0);
        const uint64_t a = segs[i].addr & ~(PAGE - 1);
        if (mprotect(image + a, ROUND_PAGE(segs[i].addr + segs[i].size) - a, prot)) die("mprotect segment");
    }
}

/* A function to test (one --list line). */
typedef struct {
    uint64_t off;
    int leaf;
    unsigned uflags, size; /* size: the FDE's byte count (0: unknown) */
    int nglob;
    uint64_t glob[MAX_GLOBALS];
} Item;

/* ---- capstone (the Python wheel's libcapstone.so, DT_CAPSTONE): only to recognize a native #GP that an
 * aligned SSE/AVX access to a misaligned address raised (movaps & co.; inputs the game never produces) ---- */
typedef struct {
    unsigned id;
    uint64_t address;
    uint16_t size;
    uint8_t bytes[24];
    char mnemonic[32];
    char op_str[160];
    void *detail;
} CsInsn; /* cs_insn of capstone 5 */
static size_t (*cs_disasm_fn)(size_t, const uint8_t *, size_t, uint64_t, size_t, CsInsn **);
static void (*cs_free_fn)(CsInsn *, size_t);
static size_t cs_handle;

static void init_capstone(void) {
    const char *path = getenv("DT_CAPSTONE");
    if (!path || !*path) return;
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    int (*open_fn)(int, int, size_t *) = h ? (int (*)(int, int, size_t *))dlsym(h, "cs_open") : NULL;
    cs_disasm_fn = h ? (size_t (*)(size_t, const uint8_t *, size_t, uint64_t, size_t, CsInsn **))dlsym(h, "cs_disasm") : NULL;
    cs_free_fn = h ? (void (*)(CsInsn *, size_t))dlsym(h, "cs_free") : NULL;
    static const uint8_t probe[] = {0xC5, 0xF8, 0x28, 0x47, 0x10}; /* vmovaps xmm0, [rdi+0x10] */
    CsInsn *insn = NULL;
    if (!open_fn || !cs_disasm_fn || !cs_free_fn || open_fn(3 /* x86 */, 8 /* 64-bit */, &cs_handle) ||
        cs_disasm_fn(cs_handle, probe, sizeof probe, 0, 1, &insn) != 1 || strcmp(insn->mnemonic, "vmovaps")) {
        fprintf(stderr, "difftest: capstone at %s unusable: misaligned accesses count as faults\n", path);
        cs_disasm_fn = NULL;
        return;
    }
    cs_free_fn(insn, 1);
}
static int code_readable(uint64_t a, uint64_t n) {
    for (uint64_t i = 0; i < nseg; ++i)
        if ((segs[i].flags & 5) == 5 && a >= IMAGE_BASE + segs[i].addr && a + n <= IMAGE_BASE + segs[i].addr + segs[i].size)
            return 1;
    return 0;
}
/* Can the instruction at guest rip raise #GP for an operand value alone (so a native #GP there comes from
 * the inputs, not from anything the game does)? 1: it needs 16/32-byte aligned memory (movaps & co.,
 * legacy SSE m128, cmpxchg16b); 2: it rejects reserved bits (ldmxcsr, fxrstor, xrstor). 0: neither. */
static int aligned_access_at(uint64_t rip) {
    if (!cs_disasm_fn) return 0;
    uint64_t n = 15;
    while (n && !code_readable(rip, n)) --n;
    CsInsn *insn = NULL;
    if (!n || cs_disasm_fn(cs_handle, (const uint8_t *)rip, n, rip, 1, &insn) != 1) return 0;
    static const char *const ALIGNED[] = {"movaps", "movapd", "movdqa", "movntps", "movntpd", "movntdq", "movntdqa",
                                          "vmovaps", "vmovapd", "vmovdqa", "vmovntps", "vmovntpd", "vmovntdq",
                                          "vmovntdqa"};
    static const char *const UNALIGNED[] = {"movups", "movupd", "movdqu", "lddqu", "movlps", "movhps", "movlpd",
                                            "movhpd", "movq", "movd", "movss", "movsd"};
    const char *m = insn->mnemonic;
    const int mem = strstr(insn->op_str, "xmmword ptr") || strstr(insn->op_str, "ymmword ptr");
    int r = 0;
    static const char *const RESERVED[] = {"ldmxcsr", "vldmxcsr", "fxrstor", "fxrstor64", "xrstor", "xrstor64"};
    for (size_t i = 0; i < sizeof RESERVED / sizeof *RESERVED; ++i)
        if (!strcmp(m, RESERVED[i])) {
            cs_free_fn(insn, 1);
            return 2;
        }
    if (!strcmp(m, "cmpxchg16b") || !strcmp(m, "lock cmpxchg16b")) {
        cs_free_fn(insn, 1);
        return 1;
    }
    for (size_t i = 0; i < sizeof ALIGNED / sizeof *ALIGNED; ++i)
        if (!strcmp(m, ALIGNED[i])) r = mem;
    if (!r && m[0] != 'v' && strstr(insn->op_str, "xmmword ptr")) { /* legacy SSE m128 operands must be aligned */
        r = 1;
        for (size_t i = 0; i < sizeof UNALIGNED / sizeof *UNALIGNED; ++i)
            if (!strcmp(m, UNALIGNED[i])) r = 0;
    }
    cs_free_fn(insn, 1);
    return r;
}

/* ---- inputs: value generators ---- */
static uint64_t pool[8]; /* per seed: values shared by registers and memory */
/* Per seed (seed / 4 % 5): 0 mixed values, 1 float-heavy memory and xmm (NaN, inf, denormals more often),
 * 2 equality-heavy (registers and memory mostly from a pool of 4 values, so compare-equal paths run),
 * 3 pointer-heavy memory (object graphs: 3/4 of the qwords point into the arena), 4 only pointers (deep
 * object graphs of non-leaf code: every qword of memory points into the arena, 16-byte aligned). */
enum { FLAVOR_MIX, FLAVOR_FLOAT, FLAVOR_EQUAL, FLAVOR_PTR, FLAVOR_PTR_ONLY };
static int flavor;

/* A pointer near an arena anchor (7/8 within +-64 KiB, 1/8 within +-4 MiB), mostly aligned. */
static uint64_t arena_ptr_from(uint64_t r) {
    const uint64_t span = (r >> 61) == 0 ? (8ull << 20) : (128ull << 10);
    uint64_t p = ANCHOR(r & (ANCHORS - 1)) + ((r >> 2) & (span - 1)) - span / 2;
    const unsigned a = (unsigned)(r >> 40) & 15;
    p &= a < 11 ? ~(uint64_t)15 : a < 14 ? ~(uint64_t)7 : a < 15 ? ~(uint64_t)3 : ~(uint64_t)0;
    return p;
}
static const uint64_t EDGE[] = {
    0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 33, 63, 64, 65, 127, 128, 255, 256, 0x7fff, 0x8000, 0xffff, 0x10000,
    0x7fffffff, 0x80000000, 0xffffffff, 0x100000000, 0x7fffffffffffffff, 0x8000000000000000,
    0xffffffffffffffff, 0xfffffffffffffffe, 0xffffffff80000000, 0xffffffff7fffffff, 0x8000000000000001,
    0xffff0000, 0xaaaaaaaaaaaaaaaa, 0x5555555555555555, 0x80, 0xff, 0x7f, 0x8080808080808080};
static uint64_t edge_value(Rng *g) {
    uint64_t v = EDGE[rbelow(g, sizeof EDGE / sizeof *EDGE)];
    switch (rbelow(g, 5)) {
    case 0: if (v <= 0xffffffff) v |= rnext(g) << 32; break; /* garbage upper half for 32-bit operations */
    case 1: v = 0 - v; break;
    default: break;
    }
    return v;
}
static uint64_t mix_value(Rng *g) {
    if (flavor == FLAVOR_EQUAL && rbelow(g, 2)) return pool[rbelow(g, 4)];
    switch (rbelow(g, 11)) {
    case 0: case 1: return rnext(g);
    case 2: return (uint32_t)rnext(g);
    case 3: return (uint64_t)(int64_t)(int32_t)rnext(g);
    case 4: return rbelow(g, 17);
    case 5: return 0 - rbelow(g, 17);
    case 6: case 7: return edge_value(g);
    case 8: return rbelow(g, 0x10000);
    case 9: return pool[rbelow(g, 8)];
    default: return arena_ptr_from(rnext(g));
    }
}
static const uint32_t F32_EDGE[] = {
    0, 0x80000000, 0x3f800000, 0xbf800000, 0x3f000000, 0x7fc00000, 0xffc00000, 0x7fa00000, 0x7f800000,
    0xff800000, 0x00000001, 0x807fffff, 0x7f7fffff, 0x00800000, 0x4f000000, 0xcf000000, 0x5f000000,
    0x4b000000, 0x3effffff, 0x40490fdb, 0x4effffff, 0xdf000000, 0x3fc00000, 0x40200000};
static const uint64_t F64_EDGE[] = {
    0, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x3fe0000000000000, 0x7ff8000000000000,
    0xfff8000000000000, 0x7ff4000000000000, 0x7ff0000000000000, 0xfff0000000000000, 0x0000000000000001,
    0x800fffffffffffff, 0x7fefffffffffffff, 0x0010000000000000, 0x41e0000000000000, 0xc1e0000000000000,
    0x43e0000000000000, 0x4330000000000000, 0x3fdfffffffffffff, 0x400921fb54442d18, 0x41dfffffffc00000};
static const uint32_t F32_NAN[] = {0x7fc00000, 0xffc00000, 0x7fa00000, 0xffbfffff, 0x7fc12345, 0x7f800001};
static const uint64_t F64_NAN[] = {0x7ff8000000000000, 0xfff8000000000000, 0x7ff4000000000000, 0x7ff8000012345678,
                                   0x7ff0000000000001};
static uint32_t f32_bits(Rng *g) {
    float f;
    uint32_t u;
    if (!rbelow(g, flavor == FLAVOR_FLOAT ? 8 : 24)) return F32_NAN[rbelow(g, sizeof F32_NAN / sizeof *F32_NAN)];
    switch (rbelow(g, 8)) {
    case 0: case 1: return F32_EDGE[rbelow(g, sizeof F32_EDGE / sizeof *F32_EDGE)];
    case 2: f = (float)((int)rbelow(g, 21) - 10); break;
    case 3: return (uint32_t)rnext(g);
    case 4: f = (float)((double)((int64_t)rbelow(g, 2000001) - 1000000) * 1e-9); break;
    case 5: f = (float)((double)((int64_t)rbelow(g, 2000001) - 1000000) * 1e3); break;
    default: f = (float)((double)((int64_t)rbelow(g, 2000001) - 1000000) / 1000.0); break;
    }
    memcpy(&u, &f, 4);
    return u;
}
static uint64_t f64_bits(Rng *g) {
    double d;
    uint64_t u;
    if (!rbelow(g, flavor == FLAVOR_FLOAT ? 8 : 24)) return F64_NAN[rbelow(g, sizeof F64_NAN / sizeof *F64_NAN)];
    switch (rbelow(g, 8)) {
    case 0: case 1: return F64_EDGE[rbelow(g, sizeof F64_EDGE / sizeof *F64_EDGE)];
    case 2: d = (double)((int)rbelow(g, 21) - 10); break;
    case 3: return rnext(g);
    case 4: d = (double)((int64_t)rbelow(g, 2000001) - 1000000) * 1e-9; break;
    case 5: d = (double)((int64_t)rbelow(g, 2000001) - 1000000) * 1e3; break;
    default: d = (double)((int64_t)rbelow(g, 2000001) - 1000000) / 1000.0; break;
    }
    memcpy(&u, &d, 8);
    return u;
}
static void fill_mem(Rng *g, uint8_t *p, size_t n) {
    uint64_t *q = (uint64_t *)p;
    for (size_t i = 0; i < n / 8; ++i) {
        const uint64_t r = rnext(g);
        const unsigned sel = (unsigned)(r >> 59); /* 0..31 */
        if (flavor == FLAVOR_PTR_ONLY) {
            q[i] = arena_ptr_from(r) & ~(uint64_t)15;
            continue;
        }
        if (flavor == FLAVOR_FLOAT && (r & 3)) { /* 3/4 floats */
            q[i] = sel < 4 ? f64_bits(g) : sel < 8 ? arena_ptr_from(r) : f32_bits(g) | (uint64_t)f32_bits(g) << 32;
            continue;
        }
        if (flavor == FLAVOR_EQUAL && (r & 1)) { /* 1/2 pool values */
            q[i] = sel < 8 ? (uint32_t)pool[r >> 1 & 3] | (uint64_t)(uint32_t)pool[r >> 3 & 3] << 32 : pool[r >> 1 & 3];
            continue;
        }
        if (sel < 8 || (flavor == FLAVOR_PTR && (r & 3))) q[i] = arena_ptr_from(r); /* 25 % (75 %) pointers */
        else if (sel < 11) q[i] = r & 15;
        else if (sel < 12) q[i] = 0;
        else if (sel < 15) q[i] = f32_bits(g) | (uint64_t)f32_bits(g) << 32;
        else if (sel < 16) q[i] = f64_bits(g);
        else if (sel < 18) q[i] = edge_value(g);
        else if (sel < 19) q[i] = pool[r & 7];
        else if (sel < 20) q[i] = (uint32_t)pool[r & 7] | (uint64_t)(uint32_t)pool[(r >> 3) & 7] << 32;
        else q[i] = rnext(g);
    }
}

/* ---- the arena: pages filled on first touch (signal handler), deterministic per seed and page ---- */
static uint64_t page_seed;
static uint8_t touched_map[ARENA_PAGES / 8], native_map[ARENA_PAGES / 8];
static uint32_t touched[MAX_TOUCHED], ntouched;
static uint32_t native_pages[MAX_TOUCHED], nnative;
static uint8_t *native_after; /* MAX_TOUCHED pages */
static int touched_overflow;

static void fill_page(uint8_t *dst, uint32_t page) {
    Rng g;
    rseed(&g, page_seed ^ (uint64_t)page * 0xD6E8FEB86659FD93ull);
    fill_mem(&g, dst, PAGE);
}
static int arena_touch(uint64_t a) {
    if (a < ARENA_BASE || a >= ARENA_BASE + ARENA_BYTES) return 0;
    const uint32_t p = (uint32_t)((a - ARENA_BASE) / PAGE);
    if (touched_map[p >> 3] & (1u << (p & 7))) return 0; /* already filled: a real fault (e.g. executing it) */
    if (ntouched == MAX_TOUCHED) { touched_overflow = 1; return 0; }
    uint8_t *pg = (uint8_t *)(ARENA_BASE + (uint64_t)p * PAGE);
    if (mprotect(pg, PAGE, PROT_READ | PROT_WRITE)) return 0;
    fill_page(pg, p);
    touched_map[p >> 3] |= (uint8_t)(1u << (p & 7));
    touched[ntouched++] = p;
    return 1;
}
static void arena_reset(void) {
    for (uint32_t i = 0; i < ntouched; ++i) {
        const uint32_t p = touched[i];
        mprotect((void *)(ARENA_BASE + (uint64_t)p * PAGE), PAGE, PROT_NONE);
        touched_map[p >> 3] = 0;
    }
    ntouched = 0;
    touched_overflow = 0;
}

/* ---- memory regions compared after each run (the arena is handled separately) ---- */
typedef struct {
    char name[24];
    uint8_t *addr;
    size_t size;
    uint8_t *snap;     /* contents before each run */
    uint8_t *after;    /* contents after the native run */
    uint8_t *pristine; /* image segments: as loaded */
} Region;
static Region regions[24];
static int nregions, stack_region;

static void add_region(const char *name, uint64_t addr, size_t size, int image) {
    Region *r = &regions[nregions++];
    snprintf(r->name, sizeof r->name, "%s", name);
    r->addr = (uint8_t *)addr;
    r->size = size;
    r->snap = malloc(size);
    r->after = malloc(size);
    r->pristine = image ? malloc(size) : NULL;
    if (!r->snap || !r->after || (image && !r->pristine)) die("out of memory");
    if (image) {
        memcpy(r->snap, r->addr, size);
        memcpy(r->pristine, r->addr, size);
    }
}
static void setup_memory(void) {
    for (uint64_t i = 0; i < nseg; ++i)
        if (segs[i].flags & 2) {
            char name[24];
            snprintf(name, sizeof name, "data%" PRIx64, segs[i].addr);
            const uint64_t a = segs[i].addr & ~(PAGE - 1);
            add_region(name, IMAGE_BASE + a, ROUND_PAGE(segs[i].addr + segs[i].size) - a, 1);
        }
    if (!cfg.data_import_na && ndata_slots) add_region("dimports", DTRAP_BASE, (size_t)ndata_slots * PAGE, 1);
    map_fixed(ARENA_BASE, ARENA_BYTES, PROT_NONE);
    native_after = malloc(MAX_TOUCHED * PAGE);
    if (!native_after) die("out of memory");
    map_fixed(STACK_BASE, STACK_SIZE + 2 * PAGE, PROT_NONE);
    if (mprotect((void *)STACK_DATA, STACK_SIZE, PROT_READ | PROT_WRITE)) die("mprotect stack");
    stack_region = nregions;
    add_region("stack", STACK_DATA, STACK_SIZE, 0);
}
static Region *image_region(uint64_t a, size_t n) {
    for (int i = 0; i < nregions; ++i)
        if (regions[i].pristine && a >= (uint64_t)regions[i].addr && a + n <= (uint64_t)regions[i].addr + regions[i].size)
            return &regions[i];
    return NULL;
}
static void restore_memory(void) {
    for (int i = 0; i < nregions; ++i)
        if (!regions[i].pristine || memcmp(regions[i].addr, regions[i].snap, regions[i].size))
            memcpy(regions[i].addr, regions[i].snap, regions[i].size);
    arena_reset();
}
static const char *where(uint64_t a, char *buf, size_t n) {
    for (int i = 0; i < nregions; ++i)
        if (a >= (uint64_t)regions[i].addr && a < (uint64_t)regions[i].addr + regions[i].size) {
            snprintf(buf, n, "%s+%#" PRIx64, regions[i].name, a - (uint64_t)regions[i].addr);
            return buf;
        }
    if (a >= ARENA_BASE && a < ARENA_BASE + ARENA_BYTES) {
        const int k = (int)((a - ARENA_BASE) / (ARENA_BYTES / 4));
        const int64_t d = (int64_t)(a - ANCHOR(k));
        snprintf(buf, n, "a%d%c%#" PRIx64, k, d < 0 ? '-' : '+', (uint64_t)(d < 0 ? -d : d));
    } else if (a >= IMAGE_BASE && a < IMAGE_BASE + image_size) snprintf(buf, n, "image+%#" PRIx64, a - IMAGE_BASE);
    else if (a >= FTRAP_BASE && a < FTRAP_BASE + 16 * import_count) snprintf(buf, n, "import#%" PRIu64, (a - FTRAP_BASE) / 16);
    else snprintf(buf, n, "%#" PRIx64, a);
    return buf;
}

/* ---- import calls, and calls into arena data (function pointers the inputs made up, e.g. virtual calls):
 * emulated (rax = rdx = 0, xmm0 = xmm1 = 0 in bits 127:0, return) and logged identically by both runs ---- */
typedef struct {
    int index;       /* import index, -1: a call into the arena */
    uint64_t target; /* the trap slot or the arena address */
    uint64_t ret;    /* the return address the emulated callee returns to */
    uint64_t regs[7]; /* rdi rsi rdx rcx r8 r9 rsp at the call */
    uint8_t xmm[4][16];
} ImportCall;
static int emulated_target(uint64_t a) {
    if (a >= FTRAP_BASE && a < FTRAP_BASE + 16 * import_count) return !((a - FTRAP_BASE) & 15);
    return a >= ARENA_BASE && a < ARENA_BASE + ARENA_BYTES;
}
static const char *call_name(const ImportCall *c) { return c->index >= 0 ? import_names[c->index] : "arena-call"; }
static ImportCall ilog[MAX_IMPORT_CALLS], native_ilog[MAX_IMPORT_CALLS];
static int nilog, nnative_ilog;

/* ---- signals: arena pages and import calls are handled in place; other faults end the run ---- */
typedef struct { int sig, code; uint64_t addr, rip; } SigInfo;
static sigjmp_buf *volatile active_jmp;
static volatile SigInfo last_sig;

static int is_import_trap(uint64_t a) { return a >= FTRAP_BASE && a < FTRAP_BASE + 16 * import_count; }

static void on_signal(int sig, siginfo_t *si, void *ucv) {
    ucontext_t *uc = ucv;
    greg_t *gr = uc->uc_mcontext.gregs;
    const uint64_t addr = (uint64_t)si->si_addr;
    if (sig == SIGSEGV && arena_touch(addr)) return;
    sigjmp_buf *j = active_jmp;
    if (sig == SIGSEGV && j && !cfg.import_na && emulated_target(addr) && (uint64_t)gr[REG_RIP] == addr &&
        nilog < MAX_IMPORT_CALLS) {
        ImportCall *c = &ilog[nilog++];
        c->index = is_import_trap(addr) ? (int)((addr - FTRAP_BASE) / 16) : -1;
        c->target = addr;
        const int regs[7] = {REG_RDI, REG_RSI, REG_RDX, REG_RCX, REG_R8, REG_R9, REG_RSP};
        for (int i = 0; i < 7; ++i) c->regs[i] = (uint64_t)gr[regs[i]];
        for (int i = 0; i < 4; ++i) memcpy(c->xmm[i], &uc->uc_mcontext.fpregs->_xmm[i], 16);
        const uint64_t rsp = (uint64_t)gr[REG_RSP];
        uint64_t ret;
        memcpy(&ret, (void *)rsp, 8); /* rsp is valid: the call just pushed there */
        c->ret = ret;
        gr[REG_RIP] = (greg_t)ret;
        gr[REG_RSP] = (greg_t)(rsp + 8);
        gr[REG_RAX] = gr[REG_RDX] = 0;
        memset(&uc->uc_mcontext.fpregs->_xmm[0], 0, 32); /* xmm0, xmm1 (bits 255:128 kept) */
        return;
    }
    if (!j) {
        if (sig == SIGVTALRM) return;
        signal(sig, SIG_DFL); /* outside a run: crash (the parent reports it) */
        raise(sig);
        return;
    }
    last_sig.sig = sig;
    last_sig.code = si->si_code;
    last_sig.addr = addr;
    last_sig.rip = (uint64_t)gr[REG_RIP];
    active_jmp = NULL;
    siglongjmp(*j, 1);
}
static void setup_signals(void) {
    static uint8_t altstack[256 * 1024];
    stack_t ss = {.ss_sp = altstack, .ss_size = sizeof altstack};
    if (sigaltstack(&ss, NULL)) die("sigaltstack");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGVTALRM};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; ++i) sigaction(sigs[i], &sa, NULL);
}
static void arm_timer(int ms) {
    struct itimerval t = {{0, 0}, {ms / 1000, (ms % 1000) * 1000}};
    setitimer(ITIMER_VIRTUAL, &t, NULL);
}
static void disarm_timer(void) {
    struct itimerval t;
    memset(&t, 0, sizeof t);
    setitimer(ITIMER_VIRTUAL, &t, NULL);
}

/* ---- one run ---- */
enum { RK_OK, RK_FAULT, RK_TIMEOUT, RK_IMPORT, RK_ESCAPE /* stopped at b4s_recomp_escape */ };
typedef struct {
    int kind;
    SigInfo sig;
    int import, import_data;
    DtState st;
    int calls, escapes, escaped_native, overflow;
    uint64_t first_call, escape_rip;
} Outcome;

static void classify_signal(Outcome *o) {
    o->sig = *(SigInfo *)&last_sig;
    o->overflow = touched_overflow;
    if (o->sig.sig == SIGVTALRM) { o->kind = RK_TIMEOUT; return; }
    const uint64_t a = o->sig.addr;
    if ((o->sig.sig == SIGSEGV || o->sig.sig == SIGBUS) && is_import_trap(a)) {
        o->kind = RK_IMPORT; o->import = (int)((a - FTRAP_BASE) / 16);
    } else if ((o->sig.sig == SIGSEGV || o->sig.sig == SIGBUS) && cfg.data_import_na && a >= DTRAP_BASE &&
               a < DTRAP_BASE + PAGE * (uint64_t)ndata_slots) {
        o->kind = RK_IMPORT; o->import = data_slot_import[(a - DTRAP_BASE) / PAGE]; o->import_data = 1;
    } else {
        o->kind = RK_FAULT;
    }
}
static void sanitize_flags(DtState *s) { s->rflags = (s->rflags & (FLAGS_IN | B4S_DF)) | 0x202; }

static double native_cpu_ms; /* the last native run's CPU time: the generated run may take 30 times as long */
static double cpu_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
static void run_native(uint64_t target, const DtState *in, Outcome *o) {
    sigjmp_buf j;
    const double t0 = cpu_ms();
    memset(o, 0, sizeof *o);
    nilog = 0;
    dt_in = *in;
    sanitize_flags(&dt_in);
    dt_target = target;
    if (!sigsetjmp(j, 1)) {
        active_jmp = &j;
        arm_timer(cfg.native_ms);
        native_call();
        disarm_timer();
        active_jmp = NULL;
        o->kind = RK_OK;
        o->st = dt_out;
    } else {
        disarm_timer();
        _mm_setcsr(0x1F80);
        classify_signal(o);
    }
    native_cpu_ms = cpu_ms() - t0;
}

static B4SRecompCtx gctx __attribute__((aligned(64)));
static sigjmp_buf gen_jmp;
static Outcome *gen_o;
static uint64_t gen_target;
static unsigned module_abi; /* the generated module's b4s_recomp_abi (0: --twin) */

/* The x87 state of DtState (contract layout: physical registers, st(i) = r[(TOP + i) & 7]) to and from an
 * FXSAVE image (fcw at 0, fsw at 2, abridged tags at 4, MXCSR at 24, st(0)..st(7) at 32 + 16 i). */
static void x87_to_fx(const DtState *s, uint8_t *fx) {
    memset(fx, 0, 512);
    memcpy(fx, &s->x87.fcw, 2);
    memcpy(fx + 2, &s->x87.fsw, 2);
    fx[4] = s->x87.ftw;
    const uint32_t mxcsr = s->mxcsr & 0xFFFF;
    memcpy(fx + 24, &mxcsr, 4);
    const unsigned top = (s->x87.fsw >> 11) & 7;
    for (unsigned i = 0; i < 8; ++i) memcpy(fx + 32 + 16 * i, s->x87.r[(top + i) & 7], 10);
}
static void fx_to_x87(const uint8_t *fx, B4SX87 *x) {
    memset(x, 0, sizeof *x);
    memcpy(&x->fcw, fx, 2);
    memcpy(&x->fsw, fx + 2, 2);
    x->ftw = fx[4];
    const unsigned top = (x->fsw >> 11) & 7;
    for (unsigned i = 0; i < 8; ++i)
        if (x->ftw & (1u << ((top + i) & 7))) memcpy(x->r[(top + i) & 7], fx + 32 + 16 * i, 10);
}
/* Every native run: dt_in (with its x87 state) in, dt_out (with the x87 state FXSAVE saw) out. */
static void native_call(void) {
    x87_to_fx(&dt_in, dt_fx_in);
    dt_native_call();
    fx_to_x87(dt_fx_out, &dt_out.x87);
}

static void state_to_ctx(const DtState *s, B4SRecompCtx *c) {
    memcpy(c->gpr, s->gpr, sizeof c->gpr);
    c->rflags = s->rflags;
    c->mxcsr = s->mxcsr;
    memcpy(c->ymm, s->ymm, sizeof c->ymm);
    c->x87 = s->x87;
}
static void ctx_to_state(const B4SRecompCtx *c, DtState *s) {
    memset(s, 0, sizeof *s);
    memcpy(s->gpr, c->gpr, sizeof s->gpr);
    s->rflags = c->rflags;
    s->mxcsr = c->mxcsr;
    memcpy(s->ymm, c->ymm, sizeof s->ymm);
    s->x87 = c->x87;
}
static __attribute__((noreturn)) void gen_abort(int code) {
    disarm_timer();
    active_jmp = NULL;
    siglongjmp(gen_jmp, code);
}

#ifndef DT_BRIDGE
/* Test version of the runtime's b4s_recomp_call: imports as described above; anything else runs natively. */
void b4s_recomp_call(B4SRecompCtx *c, uint64_t target) {
    Outcome *o = gen_o;
    if (!o) die("b4s_recomp_call outside a generated run");
    if (!o->calls++) o->first_call = target;
    if (is_import_trap(target) && (cfg.import_na || nilog == MAX_IMPORT_CALLS || ((target - FTRAP_BASE) & 15))) {
        o->kind = RK_IMPORT;
        o->import = (int)((target - FTRAP_BASE) / 16);
        gen_abort(2);
    }
    if (emulated_target(target) && !cfg.import_na && nilog < MAX_IMPORT_CALLS) {
        ImportCall *ic = &ilog[nilog++];
        ic->index = is_import_trap(target) ? (int)((target - FTRAP_BASE) / 16) : -1;
        ic->target = target;
        memcpy(&ic->ret, (void *)c->gpr[B4S_RSP], 8);
        for (int i = 0; i < 6; ++i) ic->regs[i] = c->gpr[ARG_REG[i]];
        ic->regs[6] = c->gpr[B4S_RSP];
        for (int i = 0; i < 4; ++i) memcpy(ic->xmm[i], c->ymm[i].u8, 16);
        c->gpr[B4S_RAX] = c->gpr[B4S_RDX] = 0;
        memset(c->ymm[0].u8, 0, 16);
        memset(c->ymm[1].u8, 0, 16);
        c->gpr[B4S_RSP] += 8;
        return;
    }
    const uint64_t slot = c->gpr[B4S_RSP], land = (uint64_t)dt_native_landing;
    uint64_t ret;
    memcpy(&ret, (void *)slot, 8); /* a wild rsp faults here like the native call would */
    memcpy((void *)slot, &land, 8);
    ctx_to_state(c, &dt_in);
    sanitize_flags(&dt_in);
    dt_target = target;
    native_call();
    memcpy((void *)slot, &ret, 8);
    state_to_ctx(&dt_out, c);
}
/* Test version of b4s_recomp_escape, or the case stops here (--no-escape-native).
 * ABI 3 (c->escape_rsp set): as the runtime does, run natively from rip until the code returns to the
 * escaping function's caller (the return address at [escape_rsp] is swapped for the landing pad meanwhile),
 * leave c as after that return and return; the generated function then returns at once, and a generated
 * caller goes on in generated code.
 * Before ABI 3: the rest of the whole test runs natively (it returns through the landing pad at the test's
 * own return address); never returns. */
void b4s_recomp_escape(B4SRecompCtx *c, uint64_t rip) {
    Outcome *o = gen_o;
    if (!o) die("b4s_recomp_escape outside a generated run");
    if (!o->escapes++) o->escape_rip = rip;
    if (!cfg.escape_native) gen_abort(3);
    if (module_abi >= 3 && c->escape_rsp) {
        const uint64_t slot = c->escape_rsp, land = (uint64_t)dt_native_landing;
        uint64_t ret;
        memcpy(&ret, (void *)slot, 8);
        memcpy((void *)slot, &land, 8);
        ctx_to_state(c, &dt_in);
        sanitize_flags(&dt_in);
        dt_target = rip;
        native_call();
        memcpy((void *)slot, &ret, 8);
        state_to_ctx(&dt_out, c);
        c->rip = ret;
        o->escaped_native = 1;
        return;
    }
    ctx_to_state(c, &dt_in);
    sanitize_flags(&dt_in);
    dt_target = rip;
    native_call();
    o->st = dt_out;
    o->escaped_native = 1;
    gen_abort(4);
}
#else
/* ---- bridge mode: what dt_bridge.cpp needs from the harness ---- */
uint64_t dt_bridge_enter(uint32_t k, uint64_t gpr[16], uint64_t *rflags, uint32_t *mxcsr, B4SVec ymm[16]);
static uint32_t bridge_k;          /* the tested function's index in b4s_recomp_table */
static int bridge_bad_return;      /* the entry did not return to the landing pad */

/* backend::RunCallback: run guest code natively; [rsp] gets the landing pad (FEX's marker). */
void dt_bridge_run_native(uint64_t gpr[16], uint64_t *rflags, uint32_t *mxcsr, B4SVec ymm[16], uint64_t target) {
    const uint64_t land = (uint64_t)dt_native_landing;
    memcpy((void *)gpr[B4S_RSP], &land, 8);
    memcpy(dt_in.gpr, gpr, sizeof dt_in.gpr);
    dt_in.rflags = *rflags;
    dt_in.mxcsr = *mxcsr;
    memcpy(dt_in.ymm, ymm, sizeof dt_in.ymm);
    memset(&dt_in.x87, 0, sizeof dt_in.x87); /* the bridge has no x87 state yet: fninit's */
    dt_in.x87.fcw = 0x037F;
    sanitize_flags(&dt_in);
    dt_target = target;
    native_call();
    memcpy(gpr, dt_out.gpr, sizeof dt_out.gpr);
    *rflags = (dt_out.rflags & (FLAGS_IN | B4S_DF)) | 2;
    *mxcsr = dt_out.mxcsr;
    memcpy(ymm, dt_out.ymm, sizeof dt_out.ymm);
}
void dt_bridge_import(uint32_t index, const uint64_t gpr[8], const void *vec, uint64_t rsp) {
    if (nilog == MAX_IMPORT_CALLS) return;
    ImportCall *ic = &ilog[nilog++];
    ic->index = (int)index;
    ic->target = FTRAP_BASE + 16 * (uint64_t)index;
    memcpy(&ic->ret, (const void *)rsp, 8);
    for (int i = 0; i < 6; ++i) ic->regs[i] = gpr[i];
    ic->regs[6] = rsp;
    for (int i = 0; i < 4; ++i) memcpy(ic->xmm[i], (const uint8_t *)vec + 16 * i, 16);
}
int dt_bridge_trap_index(uint64_t address) {
    return is_import_trap(address) && !((address - FTRAP_BASE) & 15) ? (int)((address - FTRAP_BASE) / 16) : -1;
}
const char *dt_bridge_import_name(int index) { return import_names[index]; }
/* The bridge's b4s_recomp_escape (its Fatal message, before the abort): end the case as an escape. */
__attribute__((noreturn)) void dt_bridge_escape(uint64_t rip) {
    Outcome *o = gen_o;
    if (!o) abort();
    if (!o->escapes++) o->escape_rip = rip;
    gen_abort(3);
}
uint64_t dt_bridge_image_size(void) { return image_size; }

static void bridge_entry(B4SRecompCtx *c) {
    uint64_t rflags = c->rflags;
    uint32_t mxcsr = c->mxcsr;
    const uint64_t rip = dt_bridge_enter(bridge_k, c->gpr, &rflags, &mxcsr, c->ymm);
    c->rflags = rflags;
    c->mxcsr = mxcsr;
    bridge_bad_return = rip != (uint64_t)dt_native_landing;
}
extern const B4SRecompSrcInfo b4s_recomp_src[] __attribute__((weak));

static int item_cmp(const void *a, const void *b) {
    const uint64_t x = ((const Item *)a)->off, y = ((const Item *)b)->off;
    return x < y ? -1 : x > y;
}
/* Loads the table into the bridge (entry patches and trampolines), then puts the image's code back: the
 * native side runs the original code, the generated side enters through b4s_recomp_test_enter, which only
 * needs the bridge's bookkeeping. Without the module's own b4s_recomp_src, the harness passes one built
 * from the list's sizes (s=) and the image's bytes, as the module would (the bridge's proposal). */
static void bridge_setup(const Item *items, size_t n, const char *image_path) {
    size_t count = 0;
    while (b4s_recomp_table[count].fn) ++count;
    const B4SRecompSrcInfo *src = b4s_recomp_src;
    if (!src) {
        Item *sorted = malloc((n + 1) * sizeof *sorted);
        memcpy(sorted, items, n * sizeof *sorted);
        qsort(sorted, n, sizeof *sorted, item_cmp);
        B4SRecompSrcInfo *own = calloc(count + 1, sizeof *own);
        for (size_t k = 0; k < count; ++k) {
            const Item key = {.off = b4s_recomp_table[k].image_offset};
            const Item *it = bsearch(&key, sorted, n, sizeof *sorted, item_cmp);
            if (!it || it->size < 5 || !code_readable(IMAGE_BASE + it->off, it->size)) continue;
            uint32_t h = 0x811C9DC5u;
            for (unsigned i = 0; i < it->size; ++i) h = (h ^ ((const uint8_t *)(IMAGE_BASE + it->off))[i]) * 0x01000193u;
            own[k].size = it->size;
            own[k].fnv1a = h;
        }
        free(sorted);
        src = own;
    }
    uint8_t *saved[64] = {0};
    for (uint64_t i = 0; i < nseg; ++i)
        if (segs[i].flags & 1) {
            saved[i] = malloc(segs[i].size);
            memcpy(saved[i], (void *)(IMAGE_BASE + segs[i].addr), segs[i].size);
        }
    unsetenv("B4S_RECOMP_FUNCS");
    setenv("B4S_RECOMP_BOOT", image_path, 1);  /* export names for the bridge's messages */
    setenv("B4S_RECOMP_HOST_LIBC", "0", 1);    /* no host-libc routes: see dt_bridge.cpp */
    if (b4s_recomp_bridge_load_table(b4s_recomp_table, b4s_recomp_abi, src, NULL, "difftest"))
        die("the bridge did not take the table");
    for (uint64_t i = 0; i < nseg; ++i)
        if (saved[i]) {
            uint8_t *code = (uint8_t *)(IMAGE_BASE + segs[i].addr);
            if (memcmp(code, saved[i], segs[i].size)) {
                const uint64_t a = (IMAGE_BASE + segs[i].addr) & ~(PAGE - 1);
                const uint64_t len = ROUND_PAGE(IMAGE_BASE + segs[i].addr + segs[i].size) - a;
                if (mprotect((void *)a, len, PROT_READ | PROT_WRITE)) die("mprotect code");
                memcpy(code, saved[i], segs[i].size);
                if (mprotect((void *)a, len, PROT_READ | PROT_EXEC)) die("mprotect code");
            }
            free(saved[i]);
        }
}
#endif
/* --twin: the "generated" side runs the native code too (checks the harness itself). */
static void twin_fn(B4SRecompCtx *c) {
    ctx_to_state(c, &dt_in);
    sanitize_flags(&dt_in);
    dt_target = gen_target;
    native_call();
    state_to_ctx(&dt_out, c);
}

static void run_gen(B4SRecompFn fn, uint64_t target, const DtState *in, Outcome *o) {
    memset(o, 0, sizeof *o);
    memset(&gctx, 0, sizeof gctx);
    nilog = 0;
    state_to_ctx(in, &gctx);
    gctx.rip = target;
    gen_o = o;
    gen_target = target;
    const int r = sigsetjmp(gen_jmp, 1);
    if (!r) {
        active_jmp = &gen_jmp;
        const double limit = native_cpu_ms * 30 > cfg.gen_ms ? native_cpu_ms * 30 : cfg.gen_ms;
        arm_timer((int)limit);
#ifdef DT_BRIDGE
        bridge_bad_return = 0;
        if (fn != twin_fn) fn = bridge_entry;
#endif
        fn(&gctx);
        disarm_timer();
        active_jmp = NULL;
        o->kind = RK_OK;
        ctx_to_state(&gctx, &o->st);
    } else {
        disarm_timer();
        _mm_setcsr(0x1F80);
        if (r == 1) classify_signal(o);
        else if (r == 3) o->kind = RK_ESCAPE;
        else if (r == 4) o->kind = RK_OK; /* o->st holds the state after the native continuation */
        /* r == 2: RK_IMPORT set by b4s_recomp_call */
    }
    gen_o = NULL;
}

/* ---- inputs for one seed ---- */
typedef struct { DtState st; unsigned ptrmask; } Input;
static Rng rin;

static void gen_input(const Item *it, int seed, Input *in) {
    const uint64_t h = it->off * 0x9E3779B97F4A7C15ull ^ (uint64_t)(seed + 1) * 0xD1B54A32D192ED03ull;
    rseed(&rin, h);
    page_seed = rnext(&rin);
    flavor = seed / 4 % 5;
    for (int i = 0; i < 8; ++i) pool[i] = i == 1 ? edge_value(&rin) : i == 2 || i >= 5 ? (uint32_t)rnext(&rin) : rbelow(&rin, 64);
    fill_mem(&rin, regions[stack_region].snap, regions[stack_region].size);
    const uint64_t land = (uint64_t)dt_native_landing;
    memcpy(regions[stack_region].snap + (RSP_IN - STACK_DATA), &land, 8); /* the pushed return address */
    /* globals the function addresses: even seeds give each an arena pointer (3/4) or a random value; odd
     * seeds keep the loaded values except nulls (randomized 3/4 of the time) */
    for (int i = 0; i < it->nglob; ++i) {
        const uint64_t a = IMAGE_BASE + it->glob[i];
        Region *r = image_region(a, 8);
        if (!r) continue;
        uint64_t v;
        memcpy(&v, r->pristine + (a - (uint64_t)r->addr), 8);
        const unsigned k = (unsigned)rbelow(&rin, 4);
        if ((seed & 1) && (v || k == 0)) continue;
        v = k < 3 ? arena_ptr_from(rnext(&rin)) : mix_value(&rin);
        memcpy(r->snap + (a - (uint64_t)r->addr), &v, 8);
    }
    memset(in, 0, sizeof *in);
    for (int r = 0; r < 16; ++r) in->st.gpr[r] = mix_value(&rin);
    for (int a = 0; a < 6; ++a) {
        const int strategy = seed % 4;
        if (strategy == 0 || (strategy == 1 && a == 0) || (strategy == 2 && rbelow(&rin, 2))) {
            in->st.gpr[ARG_REG[a]] = arena_ptr_from(rnext(&rin));
            in->ptrmask |= 1u << ARG_REG[a];
        }
    }
    in->st.gpr[B4S_RSP] = RSP_IN;
    in->ptrmask |= 1u << B4S_RSP;
    in->st.rflags = (rnext(&rin) & FLAGS_IN) | 0x202;
    static const uint32_t MODES[] = {0x9FC0, 0x3F80, 0x5F80, 0x7F80, 0x1FC0, 0x9F80};
    in->st.mxcsr = cfg.mxcsr_modes && seed % 8 == 7 ? MODES[rbelow(&rin, sizeof MODES / sizeof *MODES)] : 0x1F80;
    /* x87: fninit's state (empty stack, control word 0x037F, as the ABI has at a call); --x87-modes: another
     * rounding or precision control in one seed of eight */
    static const uint16_t FCW[] = {0x0F7F, 0x077F, 0x0B7F, 0x027F, 0x007F};
    in->st.x87.fcw = cfg.x87_modes && seed % 8 == 6 ? FCW[rbelow(&rin, sizeof FCW / sizeof *FCW)] : 0x037F;
    for (int i = 0; i < 16; ++i) {
        B4SVec *v = &in->st.ymm[i];
        switch (flavor == FLAVOR_FLOAT ? rbelow(&rin, 2) * 3 : rbelow(&rin, 4)) {
        case 0: for (int l = 0; l < 4; ++l) v->u32[l] = f32_bits(&rin); break;
        case 1: for (int l = 0; l < 2; ++l) v->u64[l] = f64_bits(&rin); break;
        case 2: v->u64[0] = rnext(&rin); v->u64[1] = rnext(&rin); break;
        default:
            v->u32[0] = f32_bits(&rin);
            v->u32[1] = (uint32_t)rnext(&rin);
            v->u64[1] = rbelow(&rin, 2) ? f64_bits(&rin) : rnext(&rin);
            break;
        }
        v->u64[2] = rnext(&rin);
        v->u64[3] = rnext(&rin);
    }
}
static void undo_globals(const Item *it) {
    for (int i = 0; i < it->nglob; ++i) {
        const uint64_t a = IMAGE_BASE + it->glob[i];
        Region *r = image_region(a, 8);
        if (r) memcpy(r->snap + (a - (uint64_t)r->addr), r->pristine + (a - (uint64_t)r->addr), 8);
    }
}
/* A native fault near a non-pointer input register's value: make that register an arena pointer. */
static int adapt_input(Input *in, const Outcome *o) {
    if (o->kind != RK_FAULT || (o->sig.sig != SIGSEGV && o->sig.sig != SIGBUS)) return 0;
    const uint64_t a = o->sig.addr;
    static const int order[15] = {B4S_RDI, B4S_RSI, B4S_RDX, B4S_RCX, B4S_R8, B4S_R9, B4S_RAX, B4S_RBX,
                                  B4S_RBP, B4S_R10, B4S_R11, B4S_R12, B4S_R13, B4S_R14, B4S_R15};
    for (int k = 0; k < 15; ++k) {
        const int r = order[k];
        if (!(in->ptrmask & 1u << r) && a - in->st.gpr[r] + 0x10000 < 0x20000) {
            in->st.gpr[r] = arena_ptr_from(rnext(&rin));
            in->ptrmask |= 1u << r;
            return 1;
        }
    }
    if (!a) /* general protection (non-canonical address): the first non-pointer argument with a non-canonical value */
        for (int k = 0; k < 6; ++k) {
            const int r = ARG_REG[k];
            const uint64_t top = in->st.gpr[r] >> 47;
            if (!(in->ptrmask & 1u << r) && top && top != 0x1ffff) {
                in->st.gpr[r] = arena_ptr_from(rnext(&rin));
                in->ptrmask |= 1u << r;
                return 1;
            }
        }
    return 0;
}

/* ---- JSON text buffer ---- */
typedef struct { char *p; size_t n, cap; } Buf;
static __attribute__((format(printf, 2, 3))) void bprintf(Buf *b, const char *fmt, ...) {
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        const int k = vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
        va_end(ap);
        if (k < 0) return;
        if ((size_t)k < b->cap - b->n) { b->n += (size_t)k; return; }
        b->cap = (b->cap + (size_t)k + 1) * 2;
        b->p = realloc(b->p, b->cap);
        if (!b->p) die("out of memory");
    }
}
static void hex_bytes(char *out, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i) sprintf(out + 2 * i, "%02x", p[i]);
    out[2 * n] = 0;
}

/* ---- one seed ---- */
enum { S_PASS, S_NA, S_FAIL, S_ESCAPE };
typedef struct {
    int status;
    char classes[512]; /* space-separated failure classes, or the n/a reason */
    char soft[128];    /* differences that do not fail the case: af, flags-undef, stack-dead */
    Buf diffs;         /* JSON strings */
    int ndiffs;
    int escaped, imports;
} SeedResult;

static void add_class(char *set, size_t cap, const char *c) {
    const size_t n = strlen(c);
    for (const char *p = set; (p = strstr(p, c)); p += n)
        if ((p == set || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return;
    if (strlen(set) + n + 2 > cap) return;
    if (*set) strcat(set, " ");
    strcat(set, c);
}
static __attribute__((format(printf, 2, 3))) void add_diff(SeedResult *s, const char *fmt, ...) {
    if (s->ndiffs >= 16) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    bprintf(&s->diffs, "%s\"%s\"", s->ndiffs++ ? "," : "", line);
}
static void describe(const Outcome *o, char *buf, size_t n) {
    char w[64];
    switch (o->kind) {
    case RK_OK: snprintf(buf, n, "ok"); break;
    case RK_TIMEOUT: snprintf(buf, n, "timeout"); break;
    case RK_ESCAPE: snprintf(buf, n, "escape@%#" PRIx64, o->escape_rip - IMAGE_BASE); break;
    case RK_IMPORT: snprintf(buf, n, "%s-import %s", o->import_data ? "data" : "func", import_names[o->import]); break;
    default: snprintf(buf, n, "%s addr=%s", strsignal(o->sig.sig), where(o->sig.addr, w, sizeof w)); break;
    }
}
/* The n/a reason for a fault both runs share. */
static const char *fault_kind(const Outcome *o) {
    const uint64_t a = o->sig.addr;
    switch (o->sig.sig) {
    case SIGFPE: return "fault-fpe";
    case SIGTRAP: return "fault-trap";
    case SIGBUS: return "fault-bus";
    case SIGSEGV: break;
    default: return "fault-other";
    }
    if (o->sig.code == SI_KERNEL) return "fault-gp"; /* non-canonical address */
    if (a == o->sig.rip) return a >= ARENA_BASE && a < ARENA_BASE + ARENA_BYTES ? "fault-exec-arena" : "fault-exec";
    if (a < 0x10000) return "fault-null";
    if (a >= IMAGE_BASE && a < IMAGE_BASE + image_size) return "fault-image";
    if (a >= STACK_BASE && a < STACK_BASE + STACK_SIZE + 2 * PAGE) return "fault-stack";
    return "fault-wild";
}
/* A data address no test memory covers: null, unmapped, or non-canonical (#GP: SIGSEGV, or SIGBUS for a
 * stack-segment #SS when the compiled code addresses through rsp/rbp; si_addr 0 for both). */
static int wild_address(const Outcome *o) {
    const uint64_t a = o->sig.addr;
    if (o->sig.code == SI_KERNEL || !a) return 1;
    if (a >= ARENA_BASE && a < ARENA_BASE + ARENA_BYTES) return 0;
    if (a >= STACK_BASE && a < STACK_BASE + STACK_SIZE + 2 * PAGE) return 0;
    if (a >= IMAGE_BASE && a < IMAGE_BASE + image_size) return 0;
    return 1;
}
/* Both runs took SIGSEGV/SIGBUS, at nearby addresses (within 64 KiB: the same bad object) or both at wild
 * addresses: the input is bad either way, only the first faulting access differs (relaxed B4S_LDU/B4S_STU
 * accesses may be reordered by the compiler). */
static int fault_order(const Outcome *a, const Outcome *b) {
    if (a->kind != RK_FAULT || b->kind != RK_FAULT) return 0;
    if ((a->sig.sig != SIGSEGV && a->sig.sig != SIGBUS) || (b->sig.sig != SIGSEGV && b->sig.sig != SIGBUS)) return 0;
    if (wild_address(a) && wild_address(b)) return 1;
    if (!a->sig.addr || !b->sig.addr) return 0;
    const uint64_t d = a->sig.addr > b->sig.addr ? a->sig.addr - b->sig.addr : b->sig.addr - a->sig.addr;
    return d < 0x10000;
}
static int same_fault(const Outcome *a, const Outcome *b) {
    if (a->kind != b->kind) return 0;
    if (a->kind == RK_TIMEOUT) return 1;
    if (a->kind == RK_IMPORT) return a->import == b->import && a->import_data == b->import_data;
    if (a->sig.sig != b->sig.sig) return 0;
    if (a->sig.sig == SIGSEGV || a->sig.sig == SIGBUS) return a->sig.addr == b->sig.addr;
    return 1; /* SIGFPE / SIGILL / SIGTRAP: the faulting instruction's address differs by construction */
}
/* Does the tested function store an x87 environment (fnstenv / fnsave)? Then memory where only the generated
 * side holds zeros is the environment's instruction/data pointer fields, which the contract does not model. */
static int cur_has_fenv;
static int has_fenv_store(uint64_t off, unsigned size) {
    if (!cs_disasm_fn || !size || !code_readable(IMAGE_BASE + off, size)) return 0;
    CsInsn *insn = NULL;
    const size_t n = cs_disasm_fn(cs_handle, (const uint8_t *)(IMAGE_BASE + off), size, IMAGE_BASE + off, 0, &insn);
    int found = 0;
    for (size_t i = 0; i < n && !found; ++i)
        found = !strcmp(insn[i].mnemonic, "fnstenv") || !strcmp(insn[i].mnemonic, "fstenv") ||
                !strcmp(insn[i].mnemonic, "fnsave") || !strcmp(insn[i].mnemonic, "fsave");
    if (n) cs_free_fn(insn, n);
    return found;
}
/* Every differing byte is 0 on the generated side (the unmodelled environment pointer fields). */
static int env_only(const uint8_t *e, const uint8_t *g, size_t n) {
    if (!cur_has_fenv) return 0;
    for (size_t k = 0; k < n; ++k)
        if (e[k] != g[k] && g[k]) return 0;
    return 1;
}
static int f32_nan(uint32_t u) { return (u & 0x7f800000u) == 0x7f800000u && (u & 0x7fffffu); }
static int f64_nan(uint64_t u) {
    return (u & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (u & 0xfffffffffffffull);
}
/* Byte k of e and g differs: is it inside a 4-byte window that is a float NaN on both sides (bit 0), or
 * inside an 8-byte window that is a double NaN on both sides (bit 1)? Any alignment: guest structures
 * need not be aligned to the arena. */
static unsigned nan_word(const uint8_t *e, const uint8_t *g, size_t k, size_t n) {
    unsigned r = 0;
    for (size_t w = k >= 3 ? k - 3 : 0; w <= k && !(r & 1); ++w) {
        uint32_t a, b;
        if (w + 4 > n) break;
        memcpy(&a, e + w, 4);
        memcpy(&b, g + w, 4);
        if (f32_nan(a) && f32_nan(b)) r |= 1;
    }
    for (size_t w = k >= 7 ? k - 7 : 0; w <= k && !(r & 2); ++w) {
        uint64_t a, b;
        if (w + 8 > n) break;
        memcpy(&a, e + w, 8);
        memcpy(&b, g + w, 8);
        if (f64_nan(a) && f64_nan(b)) r |= 2;
    }
    return r;
}
/* Every differing byte of e and g lies in a float or double that is a NaN on both sides. */
static int nan_only(const uint8_t *e, const uint8_t *g, size_t n) {
    for (size_t k = 0; k < n; ++k)
        if (e[k] != g[k] && !nan_word(e, g, k, n)) return 0;
    return 1;
}
static void report_mem(SeedResult *s, const char *cls, const char *name, size_t off, uint64_t addr, size_t count,
                       const uint8_t *exp, const uint8_t *got, size_t avail) {
    char e[40], g[40], w[64];
    const size_t len = avail < 16 ? avail : 16;
    add_class(s->classes, sizeof s->classes, cls);
    hex_bytes(e, exp, len);
    hex_bytes(g, got, len);
    if (name) snprintf(w, sizeof w, "%s+%#zx", name, off);
    else where(addr, w, sizeof w);
    add_diff(s, "mem %s [%#" PRIx64 "]: %zu bytes differ; exp %s got %s", w, addr, count, e, g);
}
static void compare_memory(SeedResult *s) {
    for (int i = 0; i < nregions; ++i) {
        const Region *r = &regions[i];
        if (!memcmp(r->addr, r->after, r->size)) continue;
        size_t count = 0, first_live = SIZE_MAX;
        const size_t live_from = i == stack_region ? (size_t)(RSP_IN - STACK_DATA) : 0;
        for (size_t k = 0; k < r->size; ++k)
            if (r->addr[k] != r->after[k]) {
                if (k >= live_from && first_live == SIZE_MAX) first_live = k;
                ++count;
            }
        if (first_live == SIZE_MAX) { /* only below the entry rsp: the callee's dead frame */
            add_class(s->soft, sizeof s->soft, "stack-dead");
            continue;
        }
        char cls[40];
        if (env_only(r->after + live_from, r->addr + live_from, r->size - live_from)) {
            add_class(s->soft, sizeof s->soft, "x87-env");
            continue;
        }
        if (nan_only(r->after + live_from, r->addr + live_from, r->size - live_from)) snprintf(cls, sizeof cls, "mem-nan");
        else snprintf(cls, sizeof cls, "mem:%s", i == stack_region ? "stack" : r->name);
        report_mem(s, cls, r->name, first_live, (uint64_t)r->addr + first_live, count, r->after + first_live,
                   r->addr + first_live, r->size - first_live);
    }
    /* the arena: pages either run touched; an untouched page holds its fill */
    static uint8_t tmp_e[PAGE], tmp_g[PAGE];
    size_t count = 0;
    uint64_t first = 0;
    uint8_t fe[16], fg[16];
    size_t favail = 0;
    int nan_all = 1, env_all = cur_has_fenv;
    for (int pass = 0; pass < 2; ++pass) {
        const uint32_t n = pass ? ntouched : nnative;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t p = pass ? touched[i] : native_pages[i];
            const int in_native = native_map[p >> 3] & (1u << (p & 7)), in_gen = touched_map[p >> 3] & (1u << (p & 7));
            if (pass && in_native) continue; /* compared in the first pass */
            const uint8_t *e, *g;
            uint8_t *mem = (uint8_t *)(ARENA_BASE + (uint64_t)p * PAGE);
            if (in_native) e = native_after + (size_t)i * PAGE;
            else { fill_page(tmp_e, p); e = tmp_e; }
            if (in_gen) g = mem;
            else { fill_page(tmp_g, p); g = tmp_g; }
            if (!memcmp(e, g, PAGE)) continue;
            for (size_t k = 0; k < PAGE; ++k)
                if (e[k] != g[k]) {
                    const uint64_t a = (uint64_t)mem + k;
                    if (!nan_word(e, g, k, PAGE)) nan_all = 0;
                    if (g[k]) env_all = 0;
                    if (!count || a < first) {
                        first = a;
                        favail = PAGE - k < 16 ? PAGE - k : 16;
                        memcpy(fe, e + k, favail);
                        memcpy(fg, g + k, favail);
                    }
                    ++count;
                }
        }
    }
    if (count && env_all) add_class(s->soft, sizeof s->soft, "x87-env");
    else if (count) report_mem(s, nan_all ? "mem-nan" : "mem:arena", NULL, 0, first, count, fe, fg, favail);
}
static unsigned cur_uflags; /* RFLAGS bits the function may leave undefined (from the list): soft */

static int f80_nan(const uint8_t *r) {
    uint16_t se;
    uint64_t m;
    memcpy(&m, r, 8);
    memcpy(&se, r + 8, 2);
    return (se & 0x7FFF) == 0x7FFF && (m << 1);
}
/* x87 (contract ABI 2): fcw, fsw (exception flags, condition codes, TOP), the abridged tags and every
 * register the original left tagged. */
static void compare_x87(SeedResult *s, const B4SX87 *n, const B4SX87 *g) {
    if (n->fcw != g->fcw) {
        add_class(s->classes, sizeof s->classes, "x87:fcw");
        add_diff(s, "x87 fcw exp %#x got %#x", n->fcw, g->fcw);
    }
    const uint16_t fd = (n->fsw ^ g->fsw) & 0x7FFF; /* bit 15 (B) mirrors ES */
    if (fd & 0x3800) add_class(s->classes, sizeof s->classes, "x87:top");
    if (fd & 0x4700) add_class(s->classes, sizeof s->classes, "x87:cc");
    if (fd & 0x00FF) add_class(s->classes, sizeof s->classes, "x87:fsw-exc");
    if (fd) add_diff(s, "x87 fsw exp %#x got %#x", n->fsw, g->fsw);
    if (n->ftw != g->ftw) {
        add_class(s->classes, sizeof s->classes, "x87:ftw");
        add_diff(s, "x87 ftw exp %#x got %#x", n->ftw, g->ftw);
    }
    const unsigned top = (n->fsw >> 11) & 7;
    for (unsigned i = 0; i < 8; ++i) {
        const unsigned r = (top + i) & 7;
        if (!(n->ftw & (1u << r)) || !memcmp(n->r[r], g->r[r], 10)) continue;
        char e[24], h[24];
        hex_bytes(e, n->r[r], 10);
        hex_bytes(h, g->r[r], 10);
        add_class(s->classes, sizeof s->classes, f80_nan(n->r[r]) && f80_nan(g->r[r]) ? "x87-nan" : "x87:st");
        add_diff(s, "x87 st(%u) (R%u) exp %s got %s (bytes little-endian)", i, r, e, h);
    }
}

static void compare_state(SeedResult *s, const Input *in, const DtState *n, const DtState *g) {
    for (int r = 0; r < 16; ++r)
        if (n->gpr[r] != g->gpr[r]) {
            char c[16];
            snprintf(c, sizeof c, "gpr:%s", GPR_NAME[r]);
            add_class(s->classes, sizeof s->classes, c);
            add_diff(s, "%s exp %#" PRIx64 " got %#" PRIx64 " (in %#" PRIx64 ")", GPR_NAME[r], n->gpr[r], g->gpr[r],
                     in->st.gpr[r]);
        }
    static const struct { uint32_t bit; const char *name; } FL[] = {
        {B4S_CF, "CF"}, {B4S_PF, "PF"}, {B4S_ZF, "ZF"}, {B4S_SF, "SF"}, {B4S_OF, "OF"}, {B4S_DF, "DF"}};
    const uint64_t soft_flags = cfg.flags_soft ? FLAGS_CMP : cur_uflags;
    const uint64_t fd = (n->rflags ^ g->rflags) & FLAGS_CMP & ~soft_flags;
    if ((n->rflags ^ g->rflags) & FLAGS_CMP & soft_flags) add_class(s->soft, sizeof s->soft, "flags-undef");
    for (size_t i = 0; i < sizeof FL / sizeof *FL; ++i)
        if (fd & FL[i].bit) {
            char c[16];
            snprintf(c, sizeof c, "flags:%s", FL[i].name);
            add_class(s->classes, sizeof s->classes, c);
        }
    if (fd) add_diff(s, "rflags exp %#" PRIx64 " got %#" PRIx64 " (in %#" PRIx64 ")", n->rflags & 0xED5, g->rflags & 0xED5,
                     in->st.rflags & 0xED5);
    if ((n->rflags ^ g->rflags) & B4S_AF) add_class(s->soft, sizeof s->soft, "af");
    for (int i = 0; i < 16; ++i) {
        const B4SVec *a = &n->ymm[i], *b = &g->ymm[i], *x = &in->st.ymm[i];
        char e[80], h[80], w[80];
        if (memcmp(a->u8, b->u8, 16)) {
            char c[16];
            if (nan_only(a->u8, b->u8, 16)) snprintf(c, sizeof c, "xmm-nan");
            else snprintf(c, sizeof c, "xmm%d", i);
            add_class(s->classes, sizeof s->classes, c);
            hex_bytes(e, a->u8, 16); hex_bytes(h, b->u8, 16); hex_bytes(w, x->u8, 16);
            add_diff(s, "xmm%d exp %s got %s (in %s; bytes little-endian)", i, e, h, w);
        }
        if (memcmp(a->u8 + 16, b->u8 + 16, 16)) {
            char c[16];
            if (nan_only(a->u8 + 16, b->u8 + 16, 16)) snprintf(c, sizeof c, "xmm-nan");
            else snprintf(c, sizeof c, "ymmhi%d", i);
            add_class(s->classes, sizeof s->classes, c);
            hex_bytes(e, a->u8 + 16, 16); hex_bytes(h, b->u8 + 16, 16); hex_bytes(w, x->u8 + 16, 16);
            add_diff(s, "ymm%d[255:128] exp %s got %s (in %s)", i, e, h, w);
        }
    }
    if ((n->mxcsr ^ g->mxcsr) & MXCSR_CONTROL) {
        add_class(s->classes, sizeof s->classes, "mxcsr");
        add_diff(s, "mxcsr exp %#x got %#x", n->mxcsr, g->mxcsr);
    }
    if (cfg.x87) compare_x87(s, &n->x87, &g->x87);
}
static void compare_imports(SeedResult *s) {
    s->imports = nnative_ilog;
    if (nnative_ilog != nilog) {
        add_class(s->classes, sizeof s->classes, "import-calls");
        add_diff(s, "import calls: native %d, generated %d (first: native %s, generated %s)", nnative_ilog, nilog,
                 nnative_ilog ? call_name(&native_ilog[0]) : "-", nilog ? call_name(&ilog[0]) : "-");
        return;
    }
    static const char *const RN[7] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9", "rsp"};
    for (int i = 0; i < nilog; ++i) {
        const ImportCall *a = &native_ilog[i], *b = &ilog[i];
        if (a->index != b->index || a->target != b->target) {
            add_class(s->classes, sizeof s->classes, "import-calls");
            add_diff(s, "import call %d: native %s %#" PRIx64 ", generated %s %#" PRIx64, i, call_name(a), a->target,
                     call_name(b), b->target);
            return;
        }
        for (int r = 0; r < 7; ++r)
            if (a->regs[r] != b->regs[r]) {
                add_class(s->classes, sizeof s->classes, "import-args");
                add_diff(s, "import call %d (%s) %s exp %#" PRIx64 " got %#" PRIx64, i, call_name(a), RN[r],
                         a->regs[r], b->regs[r]);
            }
        for (int x = 0; x < 4; ++x)
            if (memcmp(a->xmm[x], b->xmm[x], 16)) {
                char e[40], g[40];
                hex_bytes(e, a->xmm[x], 16);
                hex_bytes(g, b->xmm[x], 16);
                add_class(s->classes, sizeof s->classes, "import-args");
                add_diff(s, "import call %d (%s) xmm%d exp %s got %s", i, call_name(a), x, e, g);
            }
    }
}

static void test_seed(const Item *it, B4SRecompFn fn, int seed, SeedResult *s, Input *in) {
    const uint64_t target = IMAGE_BASE + it->off;
    Outcome on, og;
    memset(s, 0, sizeof *s);
    gen_input(it, seed, in);
    for (int attempt = 0;; ++attempt) {
        restore_memory();
        run_native(target, &in->st, &on);
        if (attempt >= 6 || !adapt_input(in, &on)) break;
    }
    for (int i = 0; i < nregions; ++i) memcpy(regions[i].after, regions[i].addr, regions[i].size);
    nnative = ntouched;
    for (uint32_t i = 0; i < ntouched; ++i) {
        const uint32_t p = touched[i];
        native_pages[i] = p;
        native_map[p >> 3] |= (uint8_t)(1u << (p & 7));
        memcpy(native_after + (size_t)i * PAGE, (void *)(ARENA_BASE + (uint64_t)p * PAGE), PAGE);
    }
    nnative_ilog = nilog;
    memcpy(native_ilog, ilog, sizeof(ImportCall) * (size_t)nilog);
    restore_memory();
    run_gen(fn, target, &in->st, &og);
    s->escaped = og.escapes > 0;
    char dn[200], dg[200];
    describe(&on, dn, sizeof dn);
    describe(&og, dg, sizeof dg);
    const int operand_gp = on.kind == RK_FAULT && on.sig.sig == SIGSEGV && on.sig.code == SI_KERNEL &&
                           !same_fault(&on, &og) ? aligned_access_at(on.sig.rip) : 0;
    /* a floating-point exception the inputs unmasked (random fcw / MXCSR loaded by the guest): the game
     * keeps them masked, and the generated code does not model the traps */
    const int fp_unmasked = on.kind == RK_FAULT && on.sig.sig == SIGFPE && on.sig.code >= FPE_FLTDIV &&
                            !same_fault(&on, &og);
    if (on.kind == RK_TIMEOUT || on.kind == RK_IMPORT || on.overflow || operand_gp || fp_unmasked ||
        (on.kind == RK_FAULT && on.sig.sig == SIGILL)) {
        /* cannot be judged: native never finished, reached an import it cannot use, a movaps-like access got a
         * misaligned pointer or an ldmxcsr-like one reserved bits from the inputs, an FP trap the inputs
         * unmasked, or this CPU lacks an instruction */
        s->status = S_NA;
        snprintf(s->classes, sizeof s->classes, "%s",
                 on.kind == RK_TIMEOUT ? "timeout" : on.overflow ? "arena-overflow"
                 : operand_gp == 1 ? "misaligned" : operand_gp == 2 ? "reserved-bits" : fp_unmasked ? "fp-unmasked"
                 : on.kind == RK_IMPORT ? (on.import_data ? "data-import" : "import") : "native-sigill");
        if (on.kind == RK_IMPORT) add_diff(s, "%s", dn);
    } else if (og.kind == RK_ESCAPE && on.kind == RK_FAULT && on.sig.rip == og.escape_rip) {
        /* the generated code escapes exactly where the original faults (idiv by 0, misaligned movaps...) */
        s->status = S_NA;
        snprintf(s->classes, sizeof s->classes, "escape-at-fault");
    } else if (og.kind == RK_ESCAPE && nilog && ilog[nilog - 1].ret == og.escape_rip) {
        /* an emulated call returned where the lifter knows it cannot (__stack_chk_fail and other noreturn
         * callees): the code after it is not part of the function */
        s->status = S_NA;
        snprintf(s->classes, sizeof s->classes, "noreturn-call");
    } else if (og.kind == RK_ESCAPE) {
        s->status = S_ESCAPE;
        snprintf(s->classes, sizeof s->classes, "escape");
        add_diff(s, "escape at image+%#" PRIx64, og.escape_rip - IMAGE_BASE);
    } else if (on.kind == RK_FAULT || og.kind != RK_OK) {
        if (same_fault(&on, &og)) {
            s->status = S_NA;
            snprintf(s->classes, sizeof s->classes, "%s", on.kind == RK_FAULT ? fault_kind(&on) : "fault");
        } else if (fault_order(&on, &og)) {
            s->status = S_NA;
            snprintf(s->classes, sizeof s->classes, "fault-order");
            add_diff(s, "native: %s; generated: %s", dn, dg);
        } else {
            s->status = S_FAIL;
            add_class(s->classes, sizeof s->classes,
                      on.kind == RK_OK ? (og.kind == RK_TIMEOUT ? "gen-timeout" : og.kind == RK_IMPORT ? "gen-import" : "gen-fault")
                      : og.kind == RK_OK ? "native-fault-only" : "fault-differs");
            add_diff(s, "native: %s; generated: %s", dn, dg);
            if (og.kind == RK_FAULT && og.sig.rip) {
                char w[64];
                add_diff(s, "generated fault at host rip %#" PRIx64 " data %s", og.sig.rip, where(og.sig.addr, w, sizeof w));
            }
        }
    } else {
        compare_state(s, in, &on.st, &og.st);
        compare_memory(s);
        compare_imports(s);
#ifdef DT_BRIDGE
        if (bridge_bad_return) add_class(s->classes, sizeof s->classes, "bridge-return");
#endif
        s->status = s->classes[0] ? S_FAIL : S_PASS;
    }
    if (s->status != S_NA && it->leaf && og.calls) {
        add_class(s->classes, sizeof s->classes, "unexpected-call");
        add_diff(s, "leaf called b4s_recomp_call %d times, first target %#" PRIx64, og.calls, og.first_call);
        s->status = S_FAIL;
    }
    if (s->escaped && s->status == S_FAIL) {
        add_class(s->classes, sizeof s->classes, "after-escape");
        add_diff(s, "escaped at image+%#" PRIx64 " (rest ran natively)", og.escape_rip - IMAGE_BASE);
    }
    for (uint32_t i = 0; i < nnative; ++i) native_map[native_pages[i] >> 3] = 0;
    nnative = 0;
    arena_reset();
    undo_globals(it);
}

/* ---- one function: all seeds, one JSON line ---- */
typedef struct { char key[48]; int n; } Count;
static void count_tokens(Count *t, int *nt, int cap, const char *set) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", set);
    for (char *save = NULL, *tok = strtok_r(tmp, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        int i = 0;
        while (i < *nt && strcmp(t[i].key, tok)) ++i;
        if (i == *nt) {
            if (*nt == cap) continue;
            snprintf(t[i].key, sizeof t[i].key, "%s", tok);
            t[i].n = 0;
            ++*nt;
        }
        ++t[i].n;
    }
}
static void print_counts(Buf *b, const char *name, const Count *t, int nt) {
    bprintf(b, ",\"%s\":{", name);
    for (int i = 0; i < nt; ++i) bprintf(b, "%s\"%s\":%d", i ? "," : "", t[i].key, t[i].n);
    bprintf(b, "}");
}
static volatile int *progress_seed;

static void test_function(const Item *it, Buf *out) {
    B4SRecompFn fn = NULL;
    if (cfg.twin) fn = twin_fn;
    else if (b4s_recomp_table)
        for (const B4SRecompEntry *e = b4s_recomp_table; e->fn; ++e)
            if (e->image_offset == it->off) {
                fn = e->fn;
#ifdef DT_BRIDGE
                bridge_k = (uint32_t)(e - b4s_recomp_table);
#endif
                break;
            }
    cur_uflags = it->uflags;
    cur_has_fenv = has_fenv_store(it->off, it->size);
    bprintf(out, "{\"fn\":\"%" PRIx64 "\",\"leaf\":%d,\"uflags\":%u,\"globals\":%d", it->off, it->leaf, it->uflags, it->nglob);
    if (!fn) { bprintf(out, ",\"status\":\"nolift\"}\n"); return; }
#ifdef DT_BRIDGE
    if (!cfg.twin && it->size < 5) { /* the bridge cannot patch its entry: FEX never enters it natively */
        bprintf(out, ",\"status\":\"skip\",\"why\":\"entry not patchable (size %u)\"}\n", it->size);
        return;
    }
#endif
    int npass = 0, nna = 0, nfail = 0, nesc = 0, nescaped = 0, nimports = 0, ndetail = 0, nfc = 0, nnc = 0, nsc = 0;
    Count fc[32], nc[16], sc[8];
    Buf detail = {0};
    SeedResult s;
    Input in;
    const int first = cfg.only_seed >= 0 ? cfg.only_seed : 0, last = cfg.only_seed >= 0 ? cfg.only_seed + 1 : cfg.seeds;
    for (int seed = first; seed < last; ++seed) {
        if (progress_seed) *progress_seed = seed;
        test_seed(it, fn, seed, &s, &in);
        nescaped += s.escaped;
        nimports += s.imports > 0;
        count_tokens(sc, &nsc, 8, s.soft);
        switch (s.status) {
        case S_PASS: ++npass; break;
        case S_NA: ++nna; count_tokens(nc, &nnc, 16, s.classes); break;
        case S_ESCAPE: ++nesc; break;
        default: ++nfail; count_tokens(fc, &nfc, 32, s.classes); break;
        }
        if (cfg.verbose) {
            static const char *const SN[] = {"pass", "n/a", "FAIL", "escape"};
            fprintf(stderr, "%" PRIx64 " seed %d: %s %s%s%s [%.*s]\n", it->off, seed, SN[s.status], s.classes,
                    s.soft[0] ? " soft:" : "", s.soft, (int)s.diffs.n, s.diffs.p ? s.diffs.p : "");
        }
        if ((s.status == S_FAIL || (s.status == S_NA && cfg.verbose)) && ndetail < cfg.max_details) {
            bprintf(&detail, "%s{\"seed\":%d,\"classes\":\"%s\",\"diffs\":[%.*s],\"in\":\"", ndetail++ ? "," : "", seed,
                    s.classes, (int)s.diffs.n, s.diffs.p ? s.diffs.p : "");
            for (int r = 0; r < 16; ++r) bprintf(&detail, "%s=%#" PRIx64 " ", GPR_NAME[r], in.st.gpr[r]);
            bprintf(&detail, "rflags=%#" PRIx64 " mxcsr=%#x ptr=", in.st.rflags & 0xED5, in.st.mxcsr);
            for (int r = 0; r < 16; ++r)
                if (in.ptrmask & 1u << r && r != B4S_RSP) bprintf(&detail, "%s,", GPR_NAME[r]);
            bprintf(&detail, "\"}");
        }
        free(s.diffs.p);
    }
    const char *status = nfail ? "fail" : npass ? (nescaped ? "pass-escape" : "pass") : nesc ? "escape" : "na";
    bprintf(out, ",\"status\":\"%s\",\"pass\":%d,\"na\":%d,\"fail\":%d,\"escape\":%d,\"escaped\":%d,\"import_seeds\":%d",
            status, npass, nna, nfail, nesc, nescaped, nimports);
    print_counts(out, "fail_classes", fc, nfc);
    print_counts(out, "na_reasons", nc, nnc);
    print_counts(out, "soft", sc, nsc);
    bprintf(out, ",\"details\":[%.*s]}\n", (int)detail.n, detail.p ? detail.p : "");
    free(detail.p);
}

/* ---- driver: one fork()ed child per function, results through shared memory slots ---- */
#define SLOT_SIZE (256 * 1024)
typedef struct { volatile int seed; volatile int len; char text[SLOT_SIZE - 8]; } Slot;

static void run_all(const Item *items, size_t n, FILE *out) {
    if (!cfg.fork) {
        for (size_t i = 0; i < n; ++i) {
            Buf b = {0};
            test_function(&items[i], &b);
            fwrite(b.p, 1, b.n, out);
            fflush(out);
            free(b.p);
        }
        return;
    }
    const int jobs = cfg.jobs < 1 ? 1 : cfg.jobs;
    Slot *slots = mmap(NULL, sizeof(Slot) * (size_t)jobs, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (slots == MAP_FAILED) die("mmap slots");
    pid_t *pid = calloc((size_t)jobs, sizeof *pid);
    size_t *which = calloc((size_t)jobs, sizeof *which);
    size_t next = 0, done = 0;
    time_t t0 = time(NULL), last_report = t0;
    while (done < n) {
        while (next < n) {
            int k = 0;
            while (k < jobs && pid[k]) ++k;
            if (k == jobs) break;
            slots[k].seed = -1;
            slots[k].len = 0;
            fflush(out);
            const pid_t p = fork();
            if (p < 0) die("fork: %s", strerror(errno));
            if (!p) {
                alarm((unsigned)cfg.child_s);
                progress_seed = &slots[k].seed;
                Buf b = {0};
                test_function(&items[next], &b);
                const size_t len = b.n < sizeof slots[k].text ? b.n : 0;
                memcpy(slots[k].text, b.p, len);
                slots[k].len = (int)len;
                _exit(len ? 0 : 3);
            }
            pid[k] = p;
            which[k] = next++;
        }
        int st;
        const pid_t p = wait(&st);
        if (p < 0) die("wait: %s", strerror(errno));
        int k = 0;
        while (k < jobs && pid[k] != p) ++k;
        if (k == jobs) continue;
        pid[k] = 0;
        ++done;
        if (WIFEXITED(st) && !WEXITSTATUS(st) && slots[k].len) {
            fwrite(slots[k].text, 1, (size_t)slots[k].len, out);
        } else {
            const int sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
            fprintf(out, "{\"fn\":\"%" PRIx64 "\",\"leaf\":%d,\"status\":\"crash\",\"seed\":%d,\"why\":\"%s\"}\n",
                    items[which[k]].off, items[which[k]].leaf, slots[k].seed,
                    sig == SIGALRM ? "child timeout" : sig ? strsignal(sig) : "exit status");
        }
        if (time(NULL) - last_report >= 60) {
            last_report = time(NULL);
            fprintf(stderr, "difftest: %zu/%zu functions, %lds\n", done, n, (long)(last_report - t0));
        }
    }
    fflush(out);
}

static void usage(void) {
    fputs("usage: difftest --image boot-linked.bin [--list FILE | --fn HEX...] [--seeds N] [--seed S] [--jobs J]\n"
          "                [--out FILE] [--verbose] [--no-fork] [--no-escape-native] [--import-na] [--data-import-na]\n"
          "                [--twin] [--flags-soft] [--no-x87] [--x87-modes]\n"
          "                [--mxcsr-modes] [--native-ms N] [--gen-ms N] [--child-s N] [--details N] [--print-table]\n"
          "  --list: lines \"<hex image offset> [L] [u=<hex>] [s=<size>] [g=<hex>,<hex>...]\" (L: leaf, so any\n"
          "          b4s_recomp_call fails the case; u: RFLAGS bits the function may leave undefined, soft\n"
          "          differences only; s: its size in bytes; g: image offsets of globals it addresses\n"
          "          rip-relatively, randomized in some seeds)\n", stderr);
    exit(2);
}
static Item *grow(Item **items, size_t n, size_t *cap) {
    if (n == *cap) {
        *cap = *cap * 2 + 1024;
        *items = realloc(*items, *cap * sizeof **items);
        if (!*items) die("out of memory");
    }
    memset(&(*items)[n], 0, sizeof **items);
    return &(*items)[n];
}

int main(int argc, char **argv) {
    const char *image = NULL, *list = NULL, *outpath = NULL;
    Item *items = NULL;
    size_t n = 0, cap = 0;
    int print_table = 0;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
#define ARG() (i + 1 < argc ? argv[++i] : (usage(), ""))
        if (!strcmp(a, "--image")) image = ARG();
        else if (!strcmp(a, "--list")) list = ARG();
        else if (!strcmp(a, "--fn")) grow(&items, n, &cap)->off = strtoull(ARG(), NULL, 16), ++n;
        else if (!strcmp(a, "--seeds")) cfg.seeds = atoi(ARG());
        else if (!strcmp(a, "--seed")) cfg.only_seed = atoi(ARG());
        else if (!strcmp(a, "--jobs")) cfg.jobs = atoi(ARG());
        else if (!strcmp(a, "--out")) outpath = ARG();
        else if (!strcmp(a, "--verbose")) cfg.verbose = 1;
        else if (!strcmp(a, "--no-fork")) cfg.fork = 0;
        else if (!strcmp(a, "--no-escape-native")) cfg.escape_native = 0;
        else if (!strcmp(a, "--import-na")) cfg.import_na = 1;
        else if (!strcmp(a, "--data-import-na")) cfg.data_import_na = 1;
        else if (!strcmp(a, "--flags-soft")) cfg.flags_soft = 1;
        else if (!strcmp(a, "--no-x87")) cfg.x87 = 0;
        else if (!strcmp(a, "--x87-modes")) cfg.x87_modes = 1;
        else if (!strcmp(a, "--twin")) cfg.twin = 1;
        else if (!strcmp(a, "--mxcsr-modes")) cfg.mxcsr_modes = 1;
        else if (!strcmp(a, "--native-ms")) cfg.native_ms = atoi(ARG());
        else if (!strcmp(a, "--gen-ms")) cfg.gen_ms = atoi(ARG());
        else if (!strcmp(a, "--child-s")) cfg.child_s = atoi(ARG());
        else if (!strcmp(a, "--details")) cfg.max_details = atoi(ARG());
        else if (!strcmp(a, "--print-table")) print_table = 1;
        else usage();
#undef ARG
    }
    if (print_table) {
        if (!b4s_recomp_table) die("no b4s_recomp_table linked");
        for (const B4SRecompEntry *e = b4s_recomp_table; e->fn; ++e) printf("%" PRIx64 "\n", e->image_offset);
        return 0;
    }
    if (!image) usage();
    if (!cfg.twin && !b4s_recomp_table) die("no b4s_recomp_table linked (use --twin to check the harness alone)");
    if (!cfg.twin && &b4s_recomp_abi && (b4s_recomp_abi < 1 || b4s_recomp_abi > B4S_RECOMP_ABI))
        die("generated code has ABI %u, harness %u", b4s_recomp_abi, B4S_RECOMP_ABI);
    /* x87 state is part of the context from ABI 2 on (ABI 1 code leaves it alone); the bridge has none yet */
    module_abi = !cfg.twin && &b4s_recomp_abi ? b4s_recomp_abi : 0;
    if (!cfg.twin && &b4s_recomp_abi && b4s_recomp_abi < 2) cfg.x87 = 0;
#ifdef DT_BRIDGE
    cfg.x87 = 0;
#endif
    if (list) {
        FILE *f = fopen(list, "r");
        if (!f) die("cannot open %s", list);
        static char line[4096];
        while (fgets(line, sizeof line, f)) {
            char *end;
            const uint64_t off = strtoull(line, &end, 16);
            if (end == line || line[0] == '#') continue;
            Item *it = grow(&items, n++, &cap);
            it->off = off;
            for (char *save = NULL, *tok = strtok_r(end, " \t\r\n", &save); tok; tok = strtok_r(NULL, " \t\r\n", &save)) {
                if (!strcmp(tok, "L")) it->leaf = 1;
                else if (!strncmp(tok, "u=", 2)) it->uflags = (unsigned)strtoul(tok + 2, NULL, 16);
                else if (!strncmp(tok, "s=", 2)) it->size = (unsigned)strtoul(tok + 2, NULL, 10);
                else if (!strncmp(tok, "g=", 2))
                    for (char *p = tok + 2; *p && it->nglob < MAX_GLOBALS;) {
                        it->glob[it->nglob++] = strtoull(p, &p, 16);
                        if (*p == ',') ++p;
                        else break;
                    }
            }
        }
        fclose(f);
    }
    if (!n) {
        if (!b4s_recomp_table) die("nothing to test");
        for (const B4SRecompEntry *e = b4s_recomp_table; e->fn; ++e) grow(&items, n++, &cap)->off = e->image_offset;
    }
    load_image(image);
    setup_memory();
    setup_signals();
    init_capstone();
#ifdef DT_BRIDGE
    if (!cfg.twin) bridge_setup(items, n, image);
#endif
    _mm_setcsr(0x1F80);
    for (size_t i = 0; i < n; ++i)
        if (items[i].off >= image_size) die("function %#" PRIx64 " outside the image", items[i].off);
    FILE *out = outpath ? fopen(outpath, "w") : stdout;
    if (!out) die("cannot write %s", outpath);
    run_all(items, n, out);
    if (out != stdout) fclose(out);
    return 0;
}
