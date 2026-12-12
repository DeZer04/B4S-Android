/* B4S-Android loader: boots the linked boot image (BBPROBE5, from tools/bbprobe/build_boot.py
 * or the PC port's launcher) with FEXCore as the guest CPU.
 *
 * Derived from the PC port's src/probe.c, which runs the game's x86-64 code natively. Here:
 *  - the guest window [32, 128) GiB is reserved before anything else maps there;
 *  - function imports the runtime serves get an x86 stub that traps into FEX's syscall
 *    handler (b4s_host_stub); data imports and native module bindings work as on PC;
 *  - module initializers and the entry point run through b4s_guest_call on a guest stack;
 *  - there is no ISA rewrite and no TCB patching (FEX implements the instructions and FS).
 *
 * Usage: b4s_headless boot-linked.bin --app0 <game> [--user dir] [--import-names file]
 *        [--content-profile file] [--dlc-dir dir] [--patches file] [--list-imports] [--timeout seconds] */
#ifndef _GNU_SOURCE /* the app build defines it on the command line */
#define _GNU_SOURCE
#endif
#include "b4s_cpu.h"
#include "dedupfs.h"
#include "pkgfs.h"
#include "gpu/bbgpu.h"
#include "runtime.h"

#include <android/log.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;

static size_t page_size = 4096;
static unsigned char *image;
static uint64_t image_size;
static char (*names)[128];
static uint64_t import_count;
static LinkedModule modules[16];
static uint64_t module_count;

/* B4S, 2026-12-12: _exit, not exit: the app's other threads (SDL's, the runtime's) are running by then, and exit's
 * static destructors destroyed mutexes they still lock (an Infinix X6885 whose .pkg copy failed the dedup check:
 * four "FORTIFY: pthread_mutex_lock called on a destroyed mutex" after this line). stdout and stderr are unbuffered
 * in the app (b4s/app_android.c); the exit status stays 1. */
static __attribute__((noreturn)) void fail(const char *message) {
    LOG_ERROR("loader", "%s", message);
    fprintf(stderr, "ERROR: %s\n", message);
    fflush(NULL);
    _exit(1);
}
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
static void *allocate(size_t size) {
    void *low = runtime_low_map(size, PROT_READ | PROT_WRITE); /* below 1 TiB, inside our window */
    if (!low) fail("cannot map guest memory in the low window");
    return low;
}
/* Guest code is only ever read (by FEX), so execute permission maps to read. */
static void protect(void *p, size_t size, unsigned flags) {
    const int prot = ((flags & 4) || (flags & 1) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE | PROT_READ : 0);
    if (mprotect(p, size, prot)) fail("mprotect failed");
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
/* B4S, 2026-12-01: imports whose stub runs the body in guest code (b4s_host_stub_inline): libc
 * memcpy and memset, sceGnmIsUserPaEnabled (always false). B4S_INLINE_STUBS=0 turns it off. Also off
 * with BB_GUEST_IN_PLACE=1 (unless BB_WRITE_TRACKING=1): that mode has no page protection, and the
 * host memcpy/memset tell the GPU side of their writes (pcport/runtime.c guest_memcpy). */
static int inline_stub_kind(const char *name) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *env = getenv("B4S_INLINE_STUBS"), *in_place = getenv("BB_GUEST_IN_PLACE"),
                   *tracking = getenv("BB_WRITE_TRACKING");
        const int watch_mode = in_place && in_place[0] == '1' && !(tracking && tracking[0] == '1');
        enabled = !(env && env[0] == '0') && !watch_mode;
        printf("B4S: inline import stubs %s (B4S_INLINE_STUBS)\n", enabled ? "on" : "off");
    }
    if (!enabled) return 0;
    if (runtime_nid_equals(name, "Q3VBxCXhUHs#libc")) return B4S_INLINE_MEMCPY;
    if (runtime_nid_equals(name, "8zTFvBIAIN8#libc")) return B4S_INLINE_MEMSET;
    if (runtime_nid_equals(name, "jg33rEKLfVs#libSceGnmDriver")) return B4S_INLINE_RETURN0;
    return 0;
}
/* param.sfo lookup: string or integer value of key, 0 when absent (as in probe.c). */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    static unsigned char data[65536];
    size_t n = fread(data, 1, sizeof(data), f);
    fclose(f);
    if (n < 20 || memcmp(data, "\0PSF", 4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys, data + 8, 4); memcpy(&values, data + 12, 4); memcpy(&count, data + 16, 4);
    for (uint32_t i = 0; i < count && 20 + i * 16 + 16 <= n; ++i) {
        const unsigned char *e = data + 20 + i * 16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset, e, 2); memcpy(&format, e + 2, 2); memcpy(&length, e + 4, 4); memcpy(&offset, e + 12, 4);
        if (keys + key_offset >= n || values + offset + length > n || strcmp((const char *)data + keys + key_offset, key)) continue;
        if (format == 0x0404 && number && length >= 4) { memcpy(number, data + values + offset, 4); return 1; }
        if (text && text_size) {
            size_t copy = length < text_size - 1 ? length : text_size - 1;
            memcpy(text, data + values + offset, copy); text[copy] = 0;
        }
        return 1;
    }
    return 0;
}

/* --unlock-fps: the PC port's in-memory bypass of MT Framework's 60 FPS limiter (probe.c
 * apply_in_memory_60fps_patch, same signature and bytes). Used to measure CPU headroom. */
static int unlock_60fps(unsigned char *img, size_t img_size) {
    static const unsigned char anchor[8] = {0xc5, 0xe2, 0x5c, 0xd0, 0xc5, 0xf2, 0x59, 0xca};
    for (size_t i = 0; i + 65 <= img_size; ++i) {
        if (memcmp(img + i, anchor, 8) || img[i + 8] != 0xc5 || img[i + 9] != 0xf8 || img[i + 10] != 0x2e || img[i + 11] != 0x0d)
            continue;
        img[i + 16] = 0xeb;
        img[i + 17] = 0x20;
        int32_t disp = 0;
        memcpy(&disp, img + i + 61, sizeof disp);
        disp += 1;
        img[i + 59] = 0xe9;
        memcpy(img + i + 60, &disp, sizeof disp);
        img[i + 64] = 0x90;
        printf("[PATCH] 60 FPS limiter bypassed at image offset 0x%zx\n", i);
        return 1;
    }
    return 0;
}

/* The game's frame timer (MT Framework sMain: mFps +0x30, mMaxFps +0x34, mDeltaTime +0x60,
 * mDeltaTimeBorder +0x64, mDeltaTimeLimite +0x68) measures each frame in frames of mFps and clamps
 * that step to mDeltaTimeLimite, which the game sets to 2.0 whenever it picks its frame rate (60, or
 * 29.97 in some scenes; v1.02 image offset 0x560a1: mov dword [rax+0x68], 2.0; then
 * mov dword [rax+0x64], 100.0). Below 30 fps in a 60 fps scene each frame then moves the game less
 * than the real time it took: slow motion (21 fps plays at 70 % speed, 13 fps at 43 %).
 * B4S_DELTA_LIMIT=<frames> raises the clamp (default 6 since 2026-12-06: real speed down to 10 fps, 5 in
 * 30 fps scenes; the owner's battles on the Poco X6 dipped to 10-14 fps in heavy scenes and slowed under 4;
 * 2 keeps the game's value). The engine's own default is 16 (the sMain constructor). */
static void raise_delta_limit(unsigned char *img, size_t img_size) {
    static const unsigned char site[14] = {0xc7, 0x40, 0x68, 0x00, 0x00, 0x00, 0x40,  /* [rax+0x68] = 2.0 */
                                           0xc7, 0x40, 0x64, 0x00, 0x00, 0xc8, 0x42}; /* [rax+0x64] = 100.0 */
    const char *env = getenv("B4S_DELTA_LIMIT");
    long frames = env ? strtol(env, NULL, 10) : 6;
    if (frames <= 2) return;
    if (frames > 16) frames = 16;
    for (size_t i = 0; i + sizeof site <= img_size; ++i) {
        if (memcmp(img + i, site, sizeof site)) continue;
        const float limit = (float)frames;
        memcpy(img + i + 3, &limit, sizeof limit);
        printf("B4S: frame step limit %ld frames (the game's is 2) at image offset 0x%zx\n", frames, i);
        return;
    }
    puts("B4S: frame step limit site not found; the game keeps its 2-frame limit");
}

/* The game picks its frame rate per scene (0x56060: mode 5 and some screens ask for 60, the
 * others for 30, which it turns into mFps = mMaxFps = 29.97; battle runs in the 30 mode). With
 * B4S_FPS30=1 every request takes the 30 branch: the jne/jp after `vucomiss xmm0, 30.0` (image
 * 0x56083) become NOPs, so menus and title run at the game's own 30 fps too, its timer in
 * 1/29.97 s steps and its limiter pacing the frames (the setting the app's "30 fps" option sets). */
static void force_30fps_mode(unsigned char *img, size_t img_size) {
    static const unsigned char site[18] = {0x75, 0x12, 0x7a, 0x10,                         /* jne; jp */
                                           0x48, 0xb9, 0x8f, 0xc2, 0xef, 0x41, 0x8f, 0xc2, /* rcx = 29.97, 29.97 */
                                           0xef, 0x41, 0x48, 0x89, 0x48, 0x30};          /* [rax+0x30] = rcx */
    const char *env = getenv("B4S_FPS30");
    if (!env || env[0] != '1') return;
    for (size_t i = 0; i + sizeof site <= img_size; ++i) {
        if (memcmp(img + i, site, sizeof site)) continue;
        static const unsigned char nops[4] = {0x66, 0x90, 0x66, 0x90};
        memcpy(img + i, nops, sizeof nops);
        printf("B4S: the game's 30 fps mode everywhere (B4S_FPS30) at image offset 0x%zx\n", i);
        /* B4S, 2026-12-09 (custom FPS lock, docs/research/fps-lock-2026-12-09.md): the launcher keeps the cap at 30 with
         * this mode; only env.txt can put a lower one under it. Its step is variable too (sMain +0x38 stays clear,
         * docs/research/slow-motion.md), so the speed holds while frames stay over 29.97 / B4S_DELTA_LIMIT fps (5 at the
         * default 6); the perf line's "game speed" shows whether it did. */
        const char *cap = getenv("B4S_FRAME_CAP");
        const long fps = cap ? strtol(cap, NULL, 10) : 0;
        if (fps > 0 && fps < 30)
            printf("B4S: NOTE B4S_FPS30 with a frame cap of %ld fps (under 30, from env.txt): each update hands out %.2f "
                   "frames of 1/29.97 s; check \"game speed\" in the perf lines for slow motion\n",
                   fps, 29.97 / (double)fps);
        return;
    }
    puts("B4S: the game's frame rate setter was not found; B4S_FPS30 has no effect");
}

/* The game's frame timer object (MT Framework sMain), for the perf log's game speed
 * (b4s/perf_android.c): the frame-rate setter above (0x56060) loads the instance pointer with
 * lea rax, [rip+disp]; mov rax, [rax]. The pointer's address in the loaded image, 0 if not found. */
uintptr_t b4s_smain_slot;
static void find_frame_timer(unsigned char *img, size_t img_size) {
    static const unsigned char site[20] = {0x80, 0xbf, 0x50, 0x02, 0x00, 0x00, 0x00, /* cmp byte [rdi+0x250], 0 */
                                           0x74, 0x4d, 0xc5, 0xfa, 0x10, 0x87, 0x54, 0x02, 0x00, 0x00,
                                           0x48, 0x8d, 0x05};                         /* lea rax, [rip+disp] */
    for (size_t i = 0; i + 27 <= img_size; ++i) {
        if (memcmp(img + i, site, sizeof site) || img[i + 24] != 0x48 || img[i + 25] != 0x8b || img[i + 26] != 0x00)
            continue;
        int32_t disp;
        memcpy(&disp, img + i + 20, sizeof disp);
        const int64_t at = (int64_t)i + 24 + disp;
        if (at < 0 || (uint64_t)at + 8 > img_size) break;
        b4s_smain_slot = (uintptr_t)(img + at);
        printf("B4S: frame timer (sMain) pointer at image offset 0x%llx\n", (unsigned long long)at);
        return;
    }
    puts("B4S: frame timer (sMain) not found; the perf log shows no game speed");
}

/* B4S, 2026-12-02 (docs/research/label-wait-sleep.md): the main thread waits for the GPU to finish
 * the previous frame by spinning on the frame label, 67 % of its CPU in battle. 0xdbec30 (from the
 * present 0xdbfdf0), with rax = [sRender+0x11008c8] (the label the frame's EOP writes) and
 * ecx = [sRender+0x11008d0] (the frame number expected):
 *     mov dword [rbp-0x24], 0 ; jmp L ; nop ; I: inc dword [rbp-0x24] ; L: mov edx, [rax] ;
 *     cmp edx, ecx ; jne I
 * The same loop is in the sRender destructor (0xdbe3cc), in 0xdbe9eb and in the leaf 0xdbed20 (its
 * counter in the red zone, [rsp-4], and a ret right after). Each becomes a call of b4s_label_wait
 * (b4s/label_wait.c: a short spin, then a futex sleep the renderer's EOP write wakes) through an HLE
 * stub, continuing at the loop's exit:
 *     mov rdi, rax ; mov esi, ecx ; mov edx, ecx ; movabs rax, <stub> ; call rax ; nop...
 * (jmp rax in the leaf: the stub's ret returns to its caller, as the leaf's ret would). After each
 * exit rax and rcx are loaded again and rsi, rdi, r8-r11, the flags, xmm0 and the counter are not
 * read (edx keeps the loop's value, the label). Found by the loop's bytes and the two sRender field
 * offsets before it. The pacing loop in 0xdbfdf0 (a frame-time deadline, it may give up) stays.
 * B4S_LABEL_SLEEP=0 keeps the game's spins. */
uint64_t b4s_label_wait_stub(void); /* b4s/label_wait.c */
static uint32_t read32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void sleep_on_gpu_labels(unsigned char *img, size_t img_size) {
    const char *env = getenv("B4S_LABEL_SLEEP");
    if (env && env[0] == '0') { puts("B4S: GPU label waits spin (B4S_LABEL_SLEEP=0)"); return; }
    uint64_t stub = 0;
    unsigned patched = 0;
    char where[160] = "";
    size_t used = 0;
    for (size_t i = 64; i + 7 <= img_size; ++i) {
        /* the loop's end: mov edx, [rax] ; cmp edx, ecx ; jne <inc> */
        if (img[i] != 0x8b || img[i + 1] != 0x10 || img[i + 2] != 0x39 || img[i + 3] != 0xca || img[i + 4] != 0x75) continue;
        const size_t end = i + 6, inc = end + (int8_t)img[i + 5];
        /* right before the load: inc dword [rbp+d8] (ff 45 d8), or [rsp+d8] (ff 44 24 d8) in a leaf */
        int leaf;
        if (inc + 3 == i && img[inc] == 0xff && img[inc + 1] == 0x45) leaf = 0;
        else if (inc + 4 == i && img[inc] == 0xff && img[inc + 1] == 0x44 && img[inc + 2] == 0x24) leaf = 1;
        else continue;
        /* before that: the counter's reset, mov dword [rbp+d8], 0 (c7 45 d8 0) or [rsp+d8] (c7 44 24 d8 0),
         * and jmp short to the load, then padding */
        const unsigned char reset[8] = {0xc7, leaf ? 0x44 : 0x45, leaf ? 0x24 : img[i - 1], leaf ? img[i - 1] : 0, 0, 0, 0, 0};
        const size_t reset_size = leaf ? 8 : 7;
        size_t start = 0;
        for (size_t s = inc - reset_size - 2; s + 40 > inc && s >= 16; --s) {
            if (!memcmp(img + s, reset, reset_size) && img[s + reset_size] == 0xeb &&
                s + reset_size + 2 + (int8_t)img[s + reset_size + 1] == i) {
                start = s;
                break;
            }
        }
        /* the frame label: mov rax, [base+0x11008c8] ; mov ecx, [base+0x11008d0] (6 or 8 bytes) */
        if (!start || read32(img + start - 4) != 0x011008d0 ||
            (read32(img + start - 10) != 0x011008c8 && read32(img + start - 12) != 0x011008c8)) continue;
        if (leaf && img[end] != 0xc3) {
            printf("B4S: GPU label spin at image offset 0x%zx left alone (no ret after it)\n", start);
            continue;
        }
        if (end - start < 17) continue;
        if (!stub && !(stub = b4s_label_wait_stub())) {
            puts("B4S: no HLE stub left for the GPU label wait; the game's spins stay");
            return;
        }
        unsigned char *p = img + start;
        *p++ = 0x48; *p++ = 0x89; *p++ = 0xc7;                    /* mov rdi, rax */
        *p++ = 0x89; *p++ = 0xce;                                 /* mov esi, ecx */
        if (end - start >= 19) { *p++ = 0x89; *p++ = 0xca; }      /* mov edx, ecx: edx as the loop leaves it */
        *p++ = 0x48; *p++ = 0xb8; memcpy(p, &stub, 8); p += 8;    /* movabs rax, stub */
        *p++ = 0xff; *p++ = leaf ? 0xe0 : 0xd0;                   /* jmp rax / call rax */
        memset(p, 0x90, (size_t)(img + end - p));                 /* nop up to the exit */
        ++patched;
        if (used < sizeof where) used += (size_t)snprintf(where + used, sizeof where - used, " 0x%zx", start);
        i = end - 1;
    }
    if (patched) printf("B4S: GPU label waits sleep (%u sites patched) at image offsets%s\n", patched, where);
    else puts("B4S: GPU label spins not found; B4S_LABEL_SLEEP has no effect");
}

/* The loaded image, for the runtime's diagnostics (as in probe.c). */
uintptr_t runtime_probe_image(uint64_t *size) {
    if (size) *size = image_size;
    return (uintptr_t)image;
}

static void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }

/* One _Unwind_Backtrace frame: "    module+0xoffset" lines appended to the report buffer. */
static _Unwind_Reason_Code backtrace_frame(struct _Unwind_Context *context, void *arg) {
    struct { int n; char *out; size_t left; } *bt = arg;
    const uintptr_t pc = _Unwind_GetIP(context);
    if (!pc || bt->n++ >= 24 || bt->left < 96) return _URC_END_OF_STACK;
    Dl_info where;
    const char *module = "?";
    uintptr_t base = 0;
    if (dladdr((void *)pc, &where) && where.dli_fname) {
        module = strrchr(where.dli_fname, '/') ? strrchr(where.dli_fname, '/') + 1 : where.dli_fname;
        base = (uintptr_t)where.dli_fbase;
    }
    const int n = snprintf(bt->out, bt->left, "    #%02d %s+0x%lx\n", bt->n - 1, module, (unsigned long)(pc - base));
    if (n > 0 && (size_t)n < bt->left) { bt->out += n; bt->left -= (size_t)n; }
    return _URC_NO_REASON;
}

/* Faults FEX's own handlers don't claim (they chain here): speculative guest reads recover,
 * anything else is reported with the host PC and the faulting address. */
static void fault(int sig, siginfo_t *info, void *context) {
    /* GPU page tracking (write-protected guest pages) is resolved first, as in probe.c. */
    if (sig == SIGSEGV && bbgpu_handle_fault(context, info->si_addr)) return;
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    ucontext_t *uc = context;
    const uintptr_t pc = (uintptr_t)uc->uc_mcontext.pc;
    char line[512], thread[32] = "?";
    pthread_getname_np(pthread_self(), thread, sizeof thread);
    Dl_info where;
    if (dladdr((void *)pc, &where) && where.dli_fname)
        snprintf(line, sizeof line, "FATAL signal %d in thread %s: %s+0x%lx (%s), address %p\n", sig, thread, where.dli_fname,
                 (unsigned long)(pc - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?", info->si_addr);
    else
        snprintf(line, sizeof line, "FATAL signal %d in thread %s: pc %p (JIT code?), address %p\n", sig, thread, (void *)pc,
                 info->si_addr);
    ssize_t w = write(2, line, strlen(line)); (void)w;
    __android_log_write(ANDROID_LOG_FATAL, "B4S/loader", line);
    /* The caller (x30): the backtrace cannot unwind from a call through a null pointer. */
    const uintptr_t lr = (uintptr_t)uc->uc_mcontext.regs[30];
    if (dladdr((void *)lr, &where) && where.dli_fname)
        snprintf(line, sizeof line, "  lr %s+0x%lx (%s)\n", where.dli_fname, (unsigned long)(lr - (uintptr_t)where.dli_fbase),
                 where.dli_sname ? where.dli_sname : "?");
    else
        snprintf(line, sizeof line, "  lr %p\n", (void *)lr);
    w = write(2, line, strlen(line));
    uint64_t call_site = 0;
    const char *hle = b4s_cpu_current_hle(&call_site);
    if (hle) {
        snprintf(line, sizeof line, "  inside HLE %s, called from guest 0x%llx (image offset 0x%llx)\n", hle,
                 (unsigned long long)call_site, (unsigned long long)(call_site - (uintptr_t)image));
        w = write(2, line, strlen(line));
    }
    /* Host frames as module+offset; symbolize with the unstripped binary on the PC. */
    static char trace[2048];
    struct { int n; char *out; size_t left; } bt = {0, trace, sizeof trace};
    trace[0] = 0;
    _Unwind_Backtrace(backtrace_frame, &bt);
    w = write(2, "  host backtrace:\n", 18);
    w = write(2, trace, strlen(trace)); (void)w;
    _exit(128 + sig);
}

/* The in-game menu's "restart" (to apply patches): the PC loader re-executes the launch command;
 * here the process ends and the app starts it again. */
volatile int runtime_restarting;
void runtime_restart(void) {
    runtime_restarting = 1;
    fputs("Runtime: restart requested; exiting\n", stderr);
    fflush(NULL);
    _exit(0);
}

/* B4S, 2026-12-06 (docs/research/crash-evm014.md): the --patches writes as (image offset, length), for
 * the recompiled module's bridge (b4s/recomp_bridge.cpp LeaveCaveJumpersToFex). A patched function that
 * jumps into patch code outside itself (a code cave, such as the font canary's at 0x1063e20, which jumps
 * back into 0xc328e0's loop) cannot run as recompiled code: the bridge leaves it to FEX. A loader patch
 * that adds a cave of its own records its writes here too. */
static uint64_t patch_writes[1024][2];
static size_t patch_write_count;
static void note_patch_write(uint64_t offset, uint64_t length) {
    if (patch_write_count == sizeof patch_writes / sizeof patch_writes[0]) fail("more than 1024 patch writes");
    patch_writes[patch_write_count][0] = offset;
    patch_writes[patch_write_count][1] = length;
    ++patch_write_count;
}
size_t runtime_patch_writes(const uint64_t (**writes)[2]) {
    *writes = (const uint64_t (*)[2])patch_writes;
    return patch_write_count;
}

/* --patches: G3PATCH2/BBPATCH2 (krixsan's launcher/basara4_patches.py, tools/bbprobe/make_patches.py):
 * the patches' image base, then byte writes at image offsets, applied after relocation, as probe.c
 * does. A write may replace a whole base-relative pointer slot: the patch holds the address at the
 * patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f = fopen(path, "rb");
    char magic[8];
    if (!f || fread(magic, 1, 8, f) != 8 || (memcmp(magic, "BBPATCH2", 8) && memcmp(magic, "G3PATCH2", 8)))
        fail("invalid patch file");
    const uint64_t base = read64(f), count = read64(f);
    uint64_t bytes = 0;
    unsigned char data[4096];
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t offset = read64(f), length = read64(f);
        if (!length || length > sizeof data || !mapped(segments, ns, offset, length) || fread(data, 1, length, f) != length)
            fail("bad patch entry");
        uint64_t slots[sizeof data / 8];
        size_t nslots = 0;
        for (uint64_t r = 0; r < nr; ++r) {
            if (!(relocs[r].target < offset + length && offset < relocs[r].target + 8)) continue;
            const uint64_t target = relocs[r].target;
            uint64_t value;
            if (relocs[r].kind || target < offset || target + 8 > offset + length) fail("patch overlaps a relocation");
            memcpy(&value, data + (target - offset), 8);
            if (value < base || !mapped(segments, ns, value - base, 1)) fail("patch writes a pointer outside the image");
            slots[nslots++] = target;
        }
        memcpy(image + offset, data, length);
        note_patch_write(offset, length);
        for (size_t k = 0; k < nslots; ++k) {
            uint64_t value;
            memcpy(&value, image + slots[k], 8);
            value = (uint64_t)(uintptr_t)image + (value - base);
            memcpy(image + slots[k], &value, 8);
        }
        bytes += length;
    }
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes from %s\n", count, bytes, path);
}

/* B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): patches-cheats.bin (tools/bbprobe/make_cheats.py), which the
 * launcher lays over the preset's file when its "Cheat" switch is on, puts jumps into code caves (the zero run
 * 0x1063e58..0x1064220) at five sites of v1.02. Each cave reads its own flag byte at CHEAT_FLAGS (+0 1 Hit Kill, +1 the
 * BASARA gauge, +2 the Sengoku Drive gauge) and runs only the replaced instructions while it is 0. The bytes lie after
 * the eboot's data segment end (0x153de50) on its last page: protect() maps that page read/write with the segment, no
 * code of the game runs there (FEX sees no code change when they flip), and the game never reaches past its segment.
 * Here, when all five hooks are in the image: B4S_CHEATS (onehit,basara,drive; the launcher's choices) sets them. The
 * in-game menu (gpu/shim/bbport_overlay.cpp) reads and flips them through b4s_cheat_flags; NULL without the file.
 * B4S, 2026-12-09 (docs/research/cheats.md "Trigger"): the BASARA and Drive bytes take a mode, 0 off, 1 Unlimited,
 * 2 Trigger (the gauge drains as the game does and fills on an event: a kill for BASARA; a hit given or taken for
 * Sengoku Drive). The trigger cave (make_cheats.py trigger_cave, which this file's drive gauge cave jumps to) keeps per
 * player slot what it saw at the last step in CHEAT_TRIGGER_STATE, on the same page; a 0 life maximum there makes it
 * take fresh values without an event, so b4s_cheat_set writes 0 there before it switches a cheat to Trigger.
 * B4S_CHEATS: basara_trigger and drive_trigger pick mode 2 (with a patches-cheats.bin older than the trigger: 1).
 * B4S, 2026-12-11 (docs/research/cheat-invincible-2026-12-11.md): +3 Kebal (invincible): hits and drains do not lower a
 * human player's life (a cave behind a seventh hook, in the units' virtual SetLife 0x19fdc0, and the AddLife cave); the
 * game's direct SetLife calls (scripts, rules) still do. Every cave that acts on a unit (1 Hit Kill, Kebal, BASARA
 * Unlimited) acts only while the game's "mission running" byte (sGameCtrl +0x81) is set. CHEAT_LIFE_KEPT counts the lives
 * Kebal kept (perf_android.c logs it). A file without that hook keeps the flag at 0. The five hooks counted below are
 * those of the first file, so an older file still loads. */
#define CHEAT_FLAGS 0x153df00u
#define CHEAT_COUNT 4
#define CHEAT_INVINCIBLE 3
#define CHEAT_LIFE_KEPT 0x153df90u     /* one dword: the lives Kebal kept */
#define CHEAT_TRIGGER_STATE 0x153dfa0u /* 2 slots of 16 bytes: life maximum, kills, combo hits, life */
#define CHEAT_TRIGGER_SLOT 16u
#define CHEAT_DRIVE_CAVE 0x1063ff0u    /* the drive gauge cave; its first instruction: cmp byte [rip+flags+2], mode */
#define CHEAT_TRIGGER_CAVE 0x1063e58u  /* the trigger cave; its first: movzx ecx, word [rip+flags+1] */
#define CHEAT_KEBAL_HOOK 0x19fdccu    /* Kebal's file: the units' virtual SetLife jumps to a cave that starts with
                                        mov r8b, [rip+flags+3] */
static unsigned char *cheat_flags;
static int cheat_trigger, cheat_invincible;
unsigned char *b4s_cheat_flags(void) { return cheat_flags; }
/* 1 when this session's patches-cheats.bin has the trigger cave (modes 0..2 for BASARA and Drive), else 0. */
int b4s_cheat_trigger(void) { return cheat_trigger; }
/* B4S, 2026-12-11: 1 when this session's patches-cheats.bin has Kebal (flag +3), else 0. */
int b4s_cheat_invincible(void) { return cheat_invincible; }
/* Sets cheat `which` (0 onehit, 1 basara, 2 drive, 3 invincible) to `mode`, clamped to what it has; returns the mode in
 * force. */
int b4s_cheat_set(int which, int mode) {
    if (!cheat_flags || which < 0 || which >= CHEAT_COUNT) return -1;
    const int top = which == CHEAT_INVINCIBLE ? cheat_invincible : which == 0 ? 1 : cheat_trigger ? 2 : 1;
    if (mode < 0) mode = 0;
    if (mode > top) mode = top;
    if (mode == 2) /* re-arm: both slots take fresh values at their next step, so nothing older fires */
        for (unsigned s = 0; s < 2; ++s)
            __atomic_store_n((uint32_t *)(image + CHEAT_TRIGGER_STATE + s * CHEAT_TRIGGER_SLOT), 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&cheat_flags[which], (unsigned char)mode, __ATOMIC_RELEASE);
    return mode;
}
/* The rip-relative target of the `len`-byte instruction at image offset `at` whose disp32 is at `at` + `disp`. */
static uint64_t cheat_rip_target(uint64_t at, unsigned disp, unsigned len) {
    int32_t rel;
    memcpy(&rel, image + at + disp, 4);
    return (uint64_t)((int64_t)at + len + rel);
}
static void setup_cheats(Segment *segments, uint64_t ns) {
    static const uint64_t hooks[] = {0x1b2280, 0x1b2ae0, 0x1b2b70, 0x74d81, 0x750fd};
    static const char *names[CHEAT_COUNT] = {"onehit", "basara", "drive", "invincible"};
    unsigned found = 0;
    for (size_t k = 0; k < sizeof hooks / sizeof hooks[0]; ++k) {
        if (hooks[k] + 5 > image_size || image[hooks[k]] != 0xe9) continue;
        int32_t rel;
        memcpy(&rel, image + hooks[k] + 1, 4);
        const int64_t to = (int64_t)hooks[k] + 5 + rel;
        if (to >= 0x1063e58 && to < 0x1064220) ++found;
    }
    if (!found) return;
    if (found != sizeof hooks / sizeof hooks[0]) {
        printf("B4S: cheats: %u of %zu hooks in the image (not this build's patches-cheats.bin): off\n", found,
               sizeof hooks / sizeof hooks[0]);
        return;
    }
    /* the flags' page: right after a read/write segment's end, outside every segment, on that segment's last 4 KiB page */
    int page_ok = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        const uint64_t end = segments[i].address + segments[i].size;
        if ((segments[i].flags & 2) && end <= CHEAT_FLAGS && CHEAT_FLAGS + CHEAT_COUNT <= ((end + 4095) & ~(uint64_t)4095))
            page_ok = 1;
    }
    if (!page_ok || mapped(segments, ns, CHEAT_FLAGS, CHEAT_COUNT) || CHEAT_FLAGS + CHEAT_COUNT > image_size) {
        puts("B4S: cheats: the flag bytes are not after the data segment in this image: off");
        return;
    }
    cheat_flags = image + CHEAT_FLAGS;
    /* the trigger cave: the drive gauge cave tests its byte for mode 1 (an older file: for 0) and the trigger cave reads
     * the BASARA and Drive bytes as one word; both on this page, the state after them */
    const uint64_t state_end = CHEAT_TRIGGER_STATE + 2 * CHEAT_TRIGGER_SLOT;
    cheat_trigger = state_end <= ((CHEAT_FLAGS + 4095) & ~(uint64_t)4095) && state_end <= image_size &&
                    !mapped(segments, ns, CHEAT_TRIGGER_STATE, 2 * CHEAT_TRIGGER_SLOT) &&
                    image[CHEAT_DRIVE_CAVE] == 0x80 && image[CHEAT_DRIVE_CAVE + 1] == 0x3d &&
                    image[CHEAT_DRIVE_CAVE + 6] == 1 && cheat_rip_target(CHEAT_DRIVE_CAVE, 2, 7) == CHEAT_FLAGS + 2 &&
                    image[CHEAT_TRIGGER_CAVE] == 0x0f && image[CHEAT_TRIGGER_CAVE + 1] == 0xb7 &&
                    image[CHEAT_TRIGGER_CAVE + 2] == 0x0d && cheat_rip_target(CHEAT_TRIGGER_CAVE, 3, 7) == CHEAT_FLAGS + 1;
    /* B4S, 2026-12-11: Kebal: the hook in the units' virtual SetLife jumps into the caves' run, to mov r8b,
     * [rip+flags+3] (44 8a 05 rel32); its counter on this page */
    cheat_invincible = 0;
    if (CHEAT_KEBAL_HOOK + 5 <= image_size && image[CHEAT_KEBAL_HOOK] == 0xe9 && CHEAT_LIFE_KEPT + 4 <= CHEAT_TRIGGER_STATE &&
        !mapped(segments, ns, CHEAT_LIFE_KEPT, 4)) {
        const uint64_t cave = cheat_rip_target(CHEAT_KEBAL_HOOK, 1, 5);
        cheat_invincible = cave >= 0x1063e58 && cave + 7 <= 0x1064220 && image[cave] == 0x44 && image[cave + 1] == 0x8a &&
                           image[cave + 2] == 0x05 && cheat_rip_target(cave, 3, 7) == CHEAT_FLAGS + CHEAT_INVINCIBLE;
    }
    const char *env = getenv("B4S_CHEATS");
    int modes[CHEAT_COUNT] = {0, 0, 0, 0};
    for (const char *p = env; p && *p;) { /* comma or space separated: onehit, basara, drive, invincible; basara_trigger,
                                             drive_trigger */
        const size_t n = strcspn(p, ", ");
        for (int k = 0; k < CHEAT_COUNT; ++k) {
            const size_t len = strlen(names[k]);
            if (n == len && !strncmp(p, names[k], n)) modes[k] = 1;
            else if (k && k != CHEAT_INVINCIBLE && n == len + 8 && !strncmp(p, names[k], len) &&
                     !strncmp(p + len, "_trigger", 8))
                modes[k] = 2;
        }
        p += n;
        p += strspn(p, ", ");
    }
    for (int k = 0; k < CHEAT_COUNT; ++k) b4s_cheat_set(k, modes[k]);
    static const char *const mode_names[3] = {"off", "unlimited", "trigger"};
    printf("B4S: cheats (patches-cheats.bin): flags at image offset 0x%x: onehit %d, basara %d (%s), drive %d (%s), "
           "invincible %d (Kebal %s); trigger modes %s%s (B4S_CHEATS=%s; the in-game menu switches them)\n", CHEAT_FLAGS,
           cheat_flags[0], cheat_flags[1], mode_names[cheat_flags[1]], cheat_flags[2], mode_names[cheat_flags[2]],
           cheat_flags[CHEAT_INVINCIBLE], cheat_invincible ? "in this file" : "not in this file: off",
           cheat_trigger ? "in this file" : "not in this file (trigger falls back to unlimited)",
           cheat_invincible ? "; in battle only (sGameCtrl +0x81)" : "", env ? env : "");
}

/* B4S, 2026-12-09 ("HUD minimal", docs/research/lite-edition-2026-12-09.md part A): patches-litehud.bin
 * (tools/bbprobe/make_patches.py --lite-hud), which the launcher lays over every preset after the cheats, points the draw
 * slot (+0x60) of four GUI classes' vtables at stubs in the zero run after the cheats' caves. Each stub reads one flag
 * byte, LITE_HUD_FLAG, beside the cheats' flags on the data segment's last page (no patch can write there): bit 1 hides
 * the battle's dialog box, battle reports and "achieved" messages (hud00's n_CenterCenter), bit 2 the notices
 * (uGUIPlInfo, uGUIGate, hud01's level-up / skill / item / money / stat-up nodes); a clear bit runs the class's own draw.
 * Bits 4 (over-head names) and 8 (the general's bar) are reserved: the file has no stub for them (the owner keeps both).
 * Here, when all four slots point into the stubs' run: B4S_LITE_HUD sets the byte ("on" or "dialog,notice": the launcher's
 * "HUD minimal"; "none" or unset: off). The in-game menu (b4s/app_android.c) reads and flips it through
 * b4s_lite_hud_flag; NULL without the file. b4s_lite_hud_parts: the bits this file hides (0 without it). */
#define LITE_HUD_FLAG 0x153df08u
#define LITE_HUD_CAVE 0x10640e0u
#define LITE_HUD_CAVE_END 0x1064220u
#define LITE_HUD_DIALOG 1
#define LITE_HUD_NOTICE 2
static unsigned char *lite_hud_flag;
static int lite_hud_parts;
unsigned char *b4s_lite_hud_flag(void) { return lite_hud_flag; }
int b4s_lite_hud_parts(void) { return lite_hud_parts; }
static void setup_lite_hud(Segment *segments, uint64_t ns) {
    /* the vtables of uGUIHud, uGUIGuide, uGUIPlInfo, uGUIGate (v1.02); their slot +0x60 holds a rebased pointer */
    static const uint64_t vtables[] = {0x135b3b0, 0x135aae0, 0x1362330, 0x135a8d0};
    unsigned found = 0;
    for (size_t k = 0; k < sizeof vtables / sizeof vtables[0]; ++k) {
        uint64_t slot;
        if (vtables[k] + 0x68 > image_size) continue;
        memcpy(&slot, image + vtables[k] + 0x60, 8);
        if (slot >= (uintptr_t)image + LITE_HUD_CAVE && slot < (uintptr_t)image + LITE_HUD_CAVE_END) ++found;
    }
    if (!found) return;
    if (found != sizeof vtables / sizeof vtables[0]) {
        printf("B4S: lite HUD: %u of %zu draw slots in the image (not this build's patches-litehud.bin): off\n", found,
               sizeof vtables / sizeof vtables[0]);
        return;
    }
    /* the flag's page: as the cheats' (setup_cheats), after a read/write segment's end, on its last 4 KiB page */
    int page_ok = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        const uint64_t end = segments[i].address + segments[i].size;
        if ((segments[i].flags & 2) && end <= LITE_HUD_FLAG && LITE_HUD_FLAG + 1 <= ((end + 4095) & ~(uint64_t)4095))
            page_ok = 1;
    }
    if (!page_ok || mapped(segments, ns, LITE_HUD_FLAG, 1) || LITE_HUD_FLAG + 1 > image_size) {
        puts("B4S: lite HUD: the flag byte is not after the data segment in this image: off");
        return;
    }
    lite_hud_flag = image + LITE_HUD_FLAG;
    lite_hud_parts = LITE_HUD_DIALOG | LITE_HUD_NOTICE;
    const char *env = getenv("B4S_LITE_HUD");
    int bits = 0;
    for (const char *p = env; p && *p;) { /* comma or space separated: on / 1 / all, dialog, notice; none / 0 / off */
        const size_t n = strcspn(p, ", ");
        if ((n == 2 && !strncmp(p, "on", 2)) || (n == 1 && *p == '1') || (n == 3 && !strncmp(p, "all", 3)))
            bits |= lite_hud_parts;
        else if (n == 6 && !strncmp(p, "dialog", 6)) bits |= LITE_HUD_DIALOG;
        else if (n == 6 && !strncmp(p, "notice", 6)) bits |= LITE_HUD_NOTICE;
        p += n;
        p += strspn(p, ", ");
    }
    *lite_hud_flag = (unsigned char)(bits & lite_hud_parts);
    printf("B4S: lite HUD (patches-litehud.bin): flag at image offset 0x%x = 0x%02x (dialog %d, notice %d; B4S_LITE_HUD=%s; "
           "the in-game menu switches it)\n", LITE_HUD_FLAG, *lite_hud_flag, *lite_hud_flag & LITE_HUD_DIALOG ? 1 : 0,
           *lite_hud_flag & LITE_HUD_NOTICE ? 1 : 0, env ? env : "");
}

void b4s_thread_placed(const char *name); /* b4s/thread_placement.c */

static void watchdog(int sig) {
    char line[160];
    int n = snprintf(line, sizeof line, "STOP: watchdog timeout (%llu HLE calls so far)\n", (unsigned long long)b4s_cpu_hle_calls());
    ssize_t w = write(2, line, (size_t)n); (void)w;
    _exit(128 + sig);
}

#ifdef B4S_APP
/* B4S: in the app, SDL's thread calls SDL_main (b4s/app_android.c), which sets up the log and the
 * working folder and then runs this. */
#define main b4s_loader_main
int b4s_loader_main(int argc, char **argv);
#endif
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    runtime_memory_reserve(); /* first: nothing else may land in the guest window */

    int list_imports = 0, unlock_fps = 0;
    unsigned timeout_seconds = 120;
    const char *content_profile = NULL, *app0 = NULL, *user_dir = "user", *import_names = NULL, *dlc_dir = NULL;
    const char *boot_path = NULL, *patch_file = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--list-imports")) list_imports = 1;
        else if (!strcmp(argv[i], "--unlock-fps")) unlock_fps = 1;
        else if (!strcmp(argv[i], "--import-names") && i + 1 < argc) import_names = argv[++i];
        else if (!strcmp(argv[i], "--content-profile") && i + 1 < argc) content_profile = argv[++i];
        else if (!strcmp(argv[i], "--dlc-dir") && i + 1 < argc) dlc_dir = argv[++i];
        else if (!strcmp(argv[i], "--app0") && i + 1 < argc) app0 = argv[++i];
        else if (!strcmp(argv[i], "--patches") && i + 1 < argc) patch_file = argv[++i];
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) user_dir = argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) timeout_seconds = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (argv[i][0] != '-' && !boot_path) boot_path = argv[i];
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    /* B4S, 2026-12-08 (docs/research/mali-lowend-2026-12-08.md section 2): B4S_PATCH_FILE=<file> in env.txt takes the
     * place of the launcher's patch file (its preset, shadows and cheat layers), so a preset file the launcher does not
     * list yet (the 270p one for Bifrost Malis) can be tried without a launcher build. "none": no patches at all. */
    const char *patch_override = getenv("B4S_PATCH_FILE");
    if (patch_override && patch_override[0]) {
        printf("B4S: B4S_PATCH_FILE=%s replaces the launcher's patch file %s\n", patch_override,
               patch_file ? patch_file : "(none)");
        patch_file = strcmp(patch_override, "none") ? patch_override : NULL;
    }
    if (!boot_path || !app0) {
        fprintf(stderr, "usage: %s boot-linked.bin --app0 <game dir> [--user dir] [--import-names file] "
                        "[--content-profile file] [--dlc-dir dir] [--patches file] [--list-imports] [--timeout seconds]\n", argv[0]);
        return 1;
    }

    if (import_names) {
        int loaded = runtime_load_import_names(import_names);
        if (loaded < 0) fail("cannot read the import names file");
        printf("Import names: %d symbols from %s\n", loaded, import_names);
    }
    if (content_profile) {
        /* BBCONT01/02 (scripts/content_profile.py): SKU, user parameters, installed add-ons. */
        FILE *profile = fopen(content_profile, "rb");
        static unsigned char data[32 + 128 * 20 + 1];
        if (!profile) fail("cannot open content profile");
        size_t size = fread(data, 1, sizeof(data), profile);
        fclose(profile);
        int v2 = size >= 32 && !memcmp(data, "BBCONT02", 8);
        if (size == sizeof(data) || (!v2 && (size != 28 || memcmp(data, "BBCONT01", 8)))) fail("invalid content profile");
        uint32_t values[6];
        for (unsigned i = 0; i < (v2 ? 6u : 5u); ++i) {
            unsigned char *p = data + 8 + i * 4;
            values[i] = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        }
        runtime_content_configure(values);
        if (v2) {
            if (values[5] > 128 || size != 32 + values[5] * 20) fail("invalid content profile add-on list");
            for (uint32_t i = 0; i < values[5]; ++i) runtime_content_add_addon((const char *)data + 32 + i * 20);
        }
    }
    if (dlc_dir && runtime_content_configure_dlc_dir(dlc_dir) != 0)
        fprintf(stderr, "DLC: warning, failed to configure DLC directory '%s'\n", dlc_dir);
    runtime_file_configure(app0, user_dir);
    /* B4S, 2026-12-02: the game straight from its .pkg files (b4s/pkgfs.c; B4S_PKG_INDEX, B4S_PKG_FDS from the
     * launcher): /app0 is read from the packages, app0 above is the launcher's small copy of sce_sys. */
    if (b4s_pkgfs_init_from_env())
        fail("cannot read the game from its .pkg files (the pkgfs lines above say why; prepare the game again in the launcher)");
    if (b4s_pkgfs_active() && !b4s_dedup_active() && b4s_dedup_init_pkgfs() < 0)
        fail("cannot read the deduplicated game data inside the .pkg (the dedup lines above say why)");
    char sfo[4096], id[16] = "";
    snprintf(sfo, sizeof sfo, "%s/sce_sys/param.sfo", app0);
    if (sfo_value(sfo, "INSTALL_DIR_SAVEDATA", id, sizeof id, NULL) || sfo_value(sfo, "TITLE_ID", id, sizeof id, NULL))
        runtime_savedata_configure(id);
    char title_id[16] = "";
    if (sfo_value(sfo, "TITLE_ID", title_id, sizeof title_id, NULL)) runtime_trophy_configure(title_id);
    bbgpu_register_kernel();

    page_size = (size_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0};
    sa.sa_sigaction = fault;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGTRAP, &sa, NULL);
    signal(SIGALRM, watchdog);
    if (b4s_cpu_init()) fail("FEXCore initialization failed"); /* its SIGSEGV/SIGBUS handlers chain to fault() */

    /* ---- boot image (BBPROBE5 from link_modules.py; same checks as probe.c) ---- */
    FILE *f = fopen(boot_path, "rb");
    if (!f) fail("cannot open boot file");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "BBPROBE5", 8)) fail("boot file is not BBPROBE5");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = read64(f);
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(capabilities);
    if (!size || size > 512 * 1024 * 1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    const int native_libc = (capabilities & 1) != 0;
    uint64_t main_tls[4], procparam = read64(f);
    for (int i = 0; i < 4; ++i) main_tls[i] = read64(f);
    module_count = read64(f);
    if (!module_count || module_count > sizeof(modules) / sizeof(*modules)) fail("invalid module count");
    for (uint64_t m = 0; m < module_count; ++m) {
        LinkedModule *x = &modules[m];
        x->base = read64(f); x->size = read64(f); x->init = read64(f); x->tls_address = read64(f);
        x->tls_memsz = read64(f); x->tls_filesz = read64(f); x->tls_module = read64(f);
        if (x->base >= size || !x->size || x->size > size - x->base || x->init < x->base || x->init - x->base >= x->size)
            fail("invalid linked module metadata");
    }
    if (main_tls[1] > main_tls[2] || main_tls[2] > 1024 * 1024 || main_tls[0] > size) fail("invalid eboot TLS metadata");
    uint64_t nb = read64(f);
    if (nb > import_count) fail("invalid binding count");
    uint64_t *bindings = calloc(import_count ? import_count : 1, sizeof *bindings);
    uint64_t *binding_kinds = calloc(import_count ? import_count : 1, sizeof *binding_kinds);
    if (!bindings || !binding_kinds) fail("allocation failed");
    for (uint64_t i = 0; i < nb; ++i) {
        uint64_t index = read64(f), address = read64(f), kind = read64(f);
        if (index >= import_count || (kind != 1 && kind != 2) || bindings[index]) fail("invalid native binding");
        bindings[index] = address; binding_kinds[index] = kind;
    }
    Segment *segments = calloc(ns, sizeof *segments);
    Reloc *relocs = calloc(nr ? nr : 1, sizeof *relocs);
    names = calloc(import_count ? import_count : 1, sizeof *names);
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f); segments[i].size = read64(f); segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f); relocs[i].kind = read64(f); relocs[i].value = read64(f); relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 || (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    image = allocate(round_page(size));
    image_size = size;
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);

    if (!list_imports) {
        char title[128] = "Sengoku Basara 4 Sumeragi", serial[16] = "UNKNOWN";
        uint32_t attributes = 0;
        sfo_value(sfo, "TITLE", title, sizeof title, NULL);
        sfo_value(sfo, "TITLE_ID", serial, sizeof serial, NULL);
        sfo_value(sfo, "ATTRIBUTE", NULL, 0, &attributes);
        uint64_t sdk = 0;
        if (procparam) memcpy(&sdk, image + procparam + 16, 8); /* procparam: size, magic, count, sdk_version */
        char icon[4200];
        snprintf(icon, sizeof icon, "%s/sce_sys/icon0.png", app0);
        BbGpuConfig gpu = {title, serial, user_dir, (uint32_t)sdk, attributes, 1920, 1080, icon};
        /* B4S_OUTPUT=WxH: the presented size (headless: the offscreen images; the presenter's
         * scaling and post processing run at this size). */
        const char *output = getenv("B4S_OUTPUT");
        int out_w = 0, out_h = 0;
        if (output && sscanf(output, "%dx%d", &out_w, &out_h) == 2 && out_w > 0 && out_h > 0) {
            gpu.width = out_w;
            gpu.height = out_h;
        }
        if (bbgpu_init(&gpu)) fail("GPU initialization failed");
    }

    /* ---- imports: x86 stubs for runtime functions, host data addresses, native bindings ---- */
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    uint64_t *stub_of = calloc(import_count ? import_count : 1, sizeof *stub_of);
    unsigned char *outcome = calloc(import_count ? import_count : 1, 1); /* 1 runtime, 2 native, 3 unresolved */
    if (!stub_of || !outcome) fail("allocation failed");
    for (uint64_t i = 0; i < nr; ++i) {
        const uint64_t index = relocs[i].value;
        uintptr_t value = (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            if (native_libc && bindings[index] && !runtime_is_host_override(names[index])) {
                if (binding_kinds[index] != relocs[i].kind || !mapped(segments, ns, bindings[index], relocs[i].addend + 1))
                    fail("native export kind/range mismatch");
                value = (uintptr_t)image + bindings[index] + relocs[i].addend;
                outcome[index] = 2;
            } else {
                uintptr_t resolved = runtime_resolve(names[index], relocs[i].kind == 2);
                if (resolved && relocs[i].kind == 2) {
                    value = resolved + relocs[i].addend; /* host data: the guest reads it in place */
                    outcome[index] = 1;
                } else if (resolved) {
                    if (!stub_of[index]) {
                        const int kind = inline_stub_kind(names[index]);
                        stub_of[index] = kind ? b4s_host_stub_inline((const void *)resolved, names[index], kind)
                                              : b4s_host_stub((const void *)resolved, names[index]);
                        if (!stub_of[index]) fail("HLE stub table full");
                    }
                    value = stub_of[index];
                    outcome[index] = 1;
                } else if (native_libc && bindings[index]) {
                    if (binding_kinds[index] != relocs[i].kind || !mapped(segments, ns, bindings[index], relocs[i].addend + 1))
                        fail("native export kind/range mismatch");
                    value = (uintptr_t)image + bindings[index] + relocs[i].addend;
                    outcome[index] = 2;
                } else if (relocs[i].kind == 2) {
                    value = (uintptr_t)(data_traps + page_size * index + relocs[i].addend);
                    outcome[index] = 3;
                } else {
                    if (!stub_of[index] && !(stub_of[index] = b4s_host_stub(NULL, names[index]))) fail("HLE stub table full");
                    value = stub_of[index];
                    outcome[index] = 3;
                }
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    if (list_imports) {
        static const char *words[] = {"unreferenced", "runtime", "native", "unresolved"};
        unsigned counts[4] = {0};
        for (uint64_t i = 0; i < import_count; ++i) {
            const char *symbol = runtime_symbol(names[i]);
            printf("%-12s %-40s %s\n", words[outcome[i]], names[i], symbol ? symbol : "?");
            ++counts[outcome[i]];
        }
        printf("Imports: %u runtime, %u native, %u unresolved, %u unreferenced\n", counts[1], counts[2], counts[3], counts[0]);
        return 0;
    }

    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    setup_cheats(segments, ns); /* B4S (agent CHEAT): only with patches-cheats.bin's hooks in the image */
    setup_lite_hud(segments, ns); /* B4S, 2026-12-09: only with patches-litehud.bin's draw slots in the image */
    if (unlock_fps && !unlock_60fps(image, size)) fail("60 FPS limiter signature not found");
    raise_delta_limit(image, size);
    force_30fps_mode(image, size);
    find_frame_timer(image, size);
    sleep_on_gpu_labels(image, size);
    protect(image, round_page(size), 0);
    for (uint64_t i = 0; i < ns; ++i)
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
    printf("Mapped %" PRIu64 " bytes at %p, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, (void *)image, ns, nr);

    for (uint64_t m = 0; m < module_count; ++m)
        if (modules[m].tls_module)
            runtime_set_module_tls(modules[m].tls_module, image + modules[m].tls_address, modules[m].tls_filesz, modules[m].tls_memsz);
    runtime_set_main_tls(image + main_tls[0], main_tls[1], main_tls[2], main_tls[3]);
    runtime_thread_attach_main();
    runtime_set_procparam(image + procparam);

    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK = 8 * 1024 * 1024 };
    unsigned char *stack = runtime_low_map(MAIN_STACK, PROT_READ | PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    b4s_cpu_set_guest_stack(stack, MAIN_STACK);
    alarm(timeout_seconds); /* 0 disables the watchdog */

    if (native_libc) {
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m = 0; m < module_count; ++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "\n", m, modules[m].init);
            const int32_t result = (int32_t)B4S_GUEST_CALL3(image + modules[m].init, 0, NULL, NULL);
            printf("Module %" PRIu64 " initializer returned %d\n", m, result);
            if (result) fail("module initializer failed");
        }
    }
    b4s_thread_placed("main"); /* the game's main thread runs here (b4s/thread_placement.c) */
    printf("Entering the game's x86-64 code under FEX at guest offset 0x%" PRIx64 "\n", entry);
    LOG_INFO("loader", "Entering the game's x86-64 code under FEX at guest offset 0x%" PRIx64, entry);
    static struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
    const uint64_t exit_stub = b4s_host_stub((const void *)guest_exit, "guest_exit");
    B4S_GUEST_CALL2(image + entry, &params, exit_stub);
    fail("entry unexpectedly returned");
}
