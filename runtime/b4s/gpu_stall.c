/* B4S-Android (GPL-2.0-or-later): "GPU macet", a wait for the GPU over 3 s (gpu_stall.h).
 *
 * The game's waits for a GPU label (b4s/label_wait.c) and the renderer's waits for a submission
 * (gpu/.../vk_semaphore.cpp) call b4s_gpu_stall_note once a wait passes B4S_GPU_STALL_NS. A tester's
 * Adreno 830 with the bundled Turnip (Mesa's young a8xx support) stalled 3.5-11.6 s at a time before the
 * first movie (2026-12-02): this says so in one clear line with the driver in use, and leaves
 * <B4S_PRIVATE_DIR>/gpu_stall.txt (pid, driver, what, seconds, count) for the launcher, which suggests
 * the other driver at its next start (CrashReport.java). Waits that span a trip to the background do not
 * count: there the game holds its frames on purpose (gpu/shim/window.cpp WaitWhileBackground).
 *
 * B4S, 2026-12-08: the stall snapshot (gpu_stall.h b4s_stall_snapshot; below). */
#define _GNU_SOURCE
#include "gpu_stall.h"

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

/* gpu/shim/window.cpp: the app's background trips * 2, plus 1 while in the background (absent in the adb
 * test binaries without the renderer). */
extern uint32_t bbgpu_android_background_epoch(void) __attribute__((weak));

static _Atomic uint32_t stalls;
static _Atomic uint64_t worst_ns;
static _Atomic uint64_t progress;

void b4s_gpu_progress(void) {
    atomic_fetch_add_explicit(&progress, 1, memory_order_relaxed);
}

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

uint32_t b4s_gpu_stall_epoch(void) {
    return bbgpu_android_background_epoch ? bbgpu_android_background_epoch() : 0;
}

int b4s_gpu_stall_counts(uint32_t epoch_at_start) {
    const uint32_t now = b4s_gpu_stall_epoch();
    return now == epoch_at_start && !(now & 1);
}

/* "Turnip (libvulkan_freedreno.so)", a custom driver, or the phone's own. */
static const char *driver(char *buf, size_t size, const char **kind) {
    const char *path = getenv("B4S_GPU_DRIVER");
    if (!path || !*path) {
        *kind = "system";
        snprintf(buf, size, "the phone's own driver");
        return buf;
    }
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    *kind = !strncmp(name, "custom_", 7) ? "custom" : "turnip";
    snprintf(buf, size, "%s (%s)", !strncmp(name, "custom_", 7) ? "a custom driver" : "the bundled Turnip", name);
    return buf;
}

static void write_marker(const char *what, const char *kind, const char *label, uint64_t waited_ns, uint32_t count) {
    const char *dir = getenv("B4S_PRIVATE_DIR");
    if (!dir || !*dir) return;
    char path[1024], tmp[1100];
    snprintf(path, sizeof path, "%s/gpu_stall.txt", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    uint64_t worst = atomic_load(&worst_ns);
    if (waited_ns > worst) worst = waited_ns;
    fprintf(f, "pid=%d\ndriver=%s\ndriver_name=%s\nwhat=%s\nseconds=%.1f\ncount=%u\n", (int)getpid(), kind, label, what,
            (double)worst / 1e9, (unsigned)count);
    fclose(f);
    rename(tmp, path);
}

void b4s_gpu_stall_note(const char *what, uint64_t waited_ns) {
    const uint32_t n = atomic_fetch_add(&stalls, 1) + 1;
    uint64_t worst = atomic_load(&worst_ns);
    while (waited_ns > worst && !atomic_compare_exchange_weak(&worst_ns, &worst, waited_ns)) {
    }
    char label[300];
    const char *kind;
    driver(label, sizeof label, &kind);
    if (n <= 3 || n % 10 == 0) {
        printf("GPU macet (GPU stall %u): %s has taken %.1f s so far; driver: %s. If this repeats, try the other "
               "GPU driver (launcher: Pengaturan > Driver GPU)\n",
               (unsigned)n, what, (double)waited_ns / 1e9, label);
        fflush(stdout);
    }
    write_marker(what, kind, label, waited_ns, n);
}

void b4s_stall_watch_begin(B4sStallWatch *w) {
    w->epoch = b4s_gpu_stall_epoch();
    w->start_ns = w->window_ns = now_ns();
    w->window_count = atomic_load_explicit(&progress, memory_order_relaxed);
    w->noted = 0;
    w->snaps = 0;
}

/* A window of 3 s with no progress, the app in front all along, is a stall. Progress (or a trip to the
 * background) starts a new window. */
int b4s_stall_watch_check(B4sStallWatch *w, const char *what) {
    const uint64_t now = now_ns();
    if (w->noted) {
        /* B4S, 2026-12-08: the same wait still going: a snapshot again at 10 s and at 30 s. */
        const uint64_t waited = now - w->start_ns;
        if ((w->snaps == 1 && waited >= 10000000000ull) || (w->snaps == 2 && waited >= 30000000000ull)) {
            ++w->snaps;
            b4s_stall_snapshot(what, waited, w->snaps);
        }
        return 0;
    }
    if (now - w->window_ns < B4S_GPU_STALL_NS) return 0;
    const uint64_t count = atomic_load_explicit(&progress, memory_order_relaxed);
    if (count == w->window_count && b4s_gpu_stall_counts(w->epoch)) {
        w->noted = 1;
        b4s_gpu_stall_note(what, now - w->start_ns);
        w->snaps = 1;
        b4s_stall_snapshot(what, now - w->start_ns, 1); /* B4S, 2026-12-08 */
        return 1;
    }
    w->epoch = b4s_gpu_stall_epoch();
    w->window_ns = now;
    w->window_count = count;
    return 0;
}

void b4s_stall_watch_end(const B4sStallWatch *w, const char *what) {
    if (w->noted) b4s_gpu_stall_recovered(what, now_ns() - w->start_ns);
}

void b4s_gpu_stall_recovered(const char *what, uint64_t waited_ns) {
    static _Atomic uint32_t told;
    if (atomic_fetch_add(&told, 1) < 3) {
        printf("GPU macet: %s went on after %.1f s\n", what, (double)waited_ns / 1e9);
        fflush(stdout);
    }
    uint64_t worst = atomic_load(&worst_ns);
    while (waited_ns > worst && !atomic_compare_exchange_weak(&worst_ns, &worst, waited_ns)) {
    }
    char label[300];
    const char *kind;
    driver(label, sizeof label, &kind);
    write_marker(what, kind, label, waited_ns, atomic_load(&stalls)); /* the stall's full length */
}

/* ---- B4S, 2026-12-08: the stall snapshot (gpu_stall.h; docs/research/gpu-stall-transition-2026-12-08.md) ----
 * Three testers' games froze for good at scene changes (a briefing loading, a movie ending) with only "GPU macet:
 * a GPU label the game waits for" in their logs: a GPU that never finishes, the port's threads waiting for each
 * other, or a frame whose end-of-pipe label was never queued look the same there. A snapshot says which. */

/* What each thread waits on (b4s_wait_begin), one slot per thread at its first wait. */
typedef struct {
    _Atomic int tid;
    const char *_Atomic what;
    _Atomic uint64_t a, b, since_ns;
} WaitSlot;
enum { WAIT_SLOTS = 160 };
static WaitSlot wait_slots[WAIT_SLOTS];
static _Atomic unsigned wait_slots_used;
static __thread WaitSlot *my_slot;
static __thread int my_slot_tried;

static WaitSlot *thread_slot(void) {
    if (my_slot || my_slot_tried) return my_slot;
    my_slot_tried = 1;
    const unsigned i = atomic_fetch_add(&wait_slots_used, 1);
    if (i >= WAIT_SLOTS) return NULL;
    atomic_store_explicit(&wait_slots[i].tid, (int)gettid(), memory_order_release);
    my_slot = &wait_slots[i];
    return my_slot;
}

void b4s_wait_begin(const char *what, uint64_t a, uint64_t b, B4sWaitState *saved) {
    WaitSlot *s = thread_slot();
    if (!s) {
        saved->what = NULL;
        return;
    }
    saved->what = atomic_load_explicit(&s->what, memory_order_relaxed);
    saved->a = atomic_load_explicit(&s->a, memory_order_relaxed);
    saved->b = atomic_load_explicit(&s->b, memory_order_relaxed);
    saved->since_ns = atomic_load_explicit(&s->since_ns, memory_order_relaxed);
    atomic_store_explicit(&s->a, a, memory_order_relaxed);
    atomic_store_explicit(&s->b, b, memory_order_relaxed);
    atomic_store_explicit(&s->since_ns, now_ns(), memory_order_relaxed);
    atomic_store_explicit(&s->what, what, memory_order_release);
}

void b4s_wait_end(const B4sWaitState *saved) {
    WaitSlot *s = my_slot;
    if (!s) return;
    atomic_store_explicit(&s->a, saved->a, memory_order_relaxed);
    atomic_store_explicit(&s->b, saved->b, memory_order_relaxed);
    atomic_store_explicit(&s->since_ns, saved->since_ns, memory_order_relaxed);
    atomic_store_explicit(&s->what, saved->what, memory_order_release);
}

/* The snapshot's parts in other modules (weak: the adb test binaries go without them). */
extern void b4s_label_stall_report(void) __attribute__((weak)); /* label_wait.c */
extern void b4s_cpu_stall_report(void) __attribute__((weak));   /* cpu_fex.cpp: the guest threads */
extern void bbgpu_stall_report(void) __attribute__((weak));     /* gpu/.../videoout/driver.cpp */

static _Atomic unsigned snaps_taken;
static _Atomic int snap_running;
static __thread unsigned snap_number; /* the snapshot thread's number, for b4s_stall_printf */

void b4s_stall_printf(const char *format, ...) {
    char line[1600];
    int n = snprintf(line, sizeof line, "[stall %u] ", snap_number);
    if (n < 0) return;
    va_list args;
    va_start(args, format);
    vsnprintf(line + n, sizeof line - (size_t)n, format, args);
    va_end(args);
    printf("%s\n", line);
}

int b4s_stall_peek(const void *address, void *out, uint64_t size) {
    struct iovec local = {out, (size_t)size}, remote = {(void *)address, (size_t)size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
}

static int read_text(const char *path, char *buf, size_t size) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
    return (int)n;
}

/* The file mappings with code, for naming return addresses (module+offset from its load base). */
typedef struct {
    uintptr_t start, end, base;
    char name[40];
} CodeMap;
enum { CODE_MAPS = 768 };
static CodeMap code_maps[CODE_MAPS];
static int code_map_count;
static uintptr_t va_mask;

static void load_code_maps(void) {
    code_map_count = 0;
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) return;
    /* The code mappings, and each file's mapping at offset 0 (its load base: the module's first segment). Guest
     * memory (memfd) and devices are left out: thousands of mappings, none of them code. */
    static struct { uintptr_t start; char name[40]; } firsts[CODE_MAPS];
    int first_count = 0;
    char line[600];
    uintptr_t highest = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long start, end, offset;
        char perms[8];
        int path_at = 0;
        if (sscanf(line, "%llx-%llx %7s %llx %*s %*s %n", &start, &end, perms, &offset, &path_at) < 4 || !path_at) continue;
        const char *path = line + path_at;
        if (path[0] != '/' || !strncmp(path, "/memfd:", 7) || !strncmp(path, "/dev/", 5)) continue;
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        const char *base_name = strrchr(path, '/');
        base_name = base_name ? base_name + 1 : path;
        if (offset == 0 && first_count < CODE_MAPS) {
            firsts[first_count].start = (uintptr_t)start;
            snprintf(firsts[first_count].name, sizeof firsts[first_count].name, "%s", base_name);
            ++first_count;
        }
        if (perms[2] != 'x' || code_map_count >= CODE_MAPS) continue;
        CodeMap *m = &code_maps[code_map_count++];
        m->start = (uintptr_t)start;
        m->end = (uintptr_t)end;
        m->base = (uintptr_t)(start - offset);
        snprintf(m->name, sizeof m->name, "%s", base_name);
        if (end > highest) highest = (uintptr_t)end;
    }
    fclose(f);
    /* A module's offsets count from its first segment (offset 0): the nearest one of the same file below its code
     * (/proc/self/maps is in address order). Without one, start - offset stands. */
    for (int i = 0; i < code_map_count; ++i)
        for (int j = first_count - 1; j >= 0; --j)
            if (firsts[j].start <= code_maps[i].start && !strcmp(firsts[j].name, code_maps[i].name)) {
                if (code_maps[i].start - firsts[j].start < ((uintptr_t)1 << 30)) code_maps[i].base = firsts[j].start;
                break;
            }
    /* Saved return addresses may carry pointer authentication bits above the address space. */
    int bits = 39;
    while (bits < 56 && (highest >> bits)) ++bits;
    va_mask = (bits >= 64) ? ~(uintptr_t)0 : (((uintptr_t)1 << bits) - 1);
}

static const CodeMap *code_map_of(uintptr_t address) {
    for (int i = 0; i < code_map_count; ++i)
        if (address >= code_maps[i].start && address < code_maps[i].end) return &code_maps[i];
    return NULL;
}

/* A return address: the instruction before it is a call (BL, BLR, BLRAA/BLRAB/BLRAAZ/BLRABZ; on x86-64, where this
 * file is checked on a PC: call rel32 or call r/m). */
static int after_call(uintptr_t address) {
#if defined(__x86_64__)
    uint8_t code[7] = {0};
    if (!b4s_stall_peek((const void *)(address - 7), code, sizeof code)) return 0;
    return code[2] == 0xE8 || (code[5] == 0xFF && (code[6] & 0xF8) == 0xD0) || (code[4] == 0xFF && (code[5] & 0x38) == 0x10) ||
           (code[1] == 0xFF && (code[2] & 0x38) == 0x10);
#else
    uint32_t insn = 0;
    if (!b4s_stall_peek((const void *)(address - 4), &insn, sizeof insn)) return 0;
    return (insn & 0xFC000000u) == 0x94000000u || (insn & 0xFFFFFC1Fu) == 0xD63F0000u ||
           (insn & 0xFEFFF800u) == 0xD63F0800u;
#endif
}

/* The return addresses on a blocked thread's stack, from its stack pointer up: module+offset, at most 12. */
static void stack_frames(uintptr_t sp, uintptr_t pc, char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    const CodeMap *m = code_map_of(pc & va_mask);
    if (m) used += (size_t)snprintf(out + used, size - used, " pc %s+0x%lx", m->name, (unsigned long)((pc & va_mask) - m->base));
    static uint64_t words[2048];
    size_t got = 0;
    for (size_t bytes = sizeof words; bytes >= 1024 && !got; bytes /= 2)
        if (b4s_stall_peek((const void *)sp, words, bytes)) got = bytes / 8;
    int frames = 0;
    uintptr_t last = 0;
    for (size_t i = 0; i < got && frames < 12 && used + 48 < size; ++i) {
        const uintptr_t w = (uintptr_t)words[i] & va_mask;
        if (w == last || !(m = code_map_of(w)) || !after_call(w)) continue;
        last = w;
        used += (size_t)snprintf(out + used, size - used, " %s+0x%lx", m->name, (unsigned long)(w - m->base));
        ++frames;
    }
}

/* Each thread: state, CPU over half a second, kernel wait, syscall, what it waits on, its stack. */
static void thread_table(void) {
    enum { MAX_THREADS = 400 };
    static int tids[MAX_THREADS];
    static unsigned long long ticks0[MAX_THREADS];
    int count = 0;
    DIR *d = opendir("/proc/self/task");
    if (!d) {
        b4s_stall_printf("threads: /proc/self/task unreadable");
        return;
    }
    for (struct dirent *e; (e = readdir(d)) && count < MAX_THREADS;)
        if (e->d_name[0] >= '0' && e->d_name[0] <= '9') tids[count++] = atoi(e->d_name);
    closedir(d);
    char path[96], buf[1024];
    const int self = (int)gettid();
    /* utime + stime (fields 14 and 15, after the name in parentheses) and the state (field 3). */
    for (int i = 0; i < count; ++i) {
        ticks0[i] = 0;
        snprintf(path, sizeof path, "/proc/self/task/%d/stat", tids[i]);
        if (read_text(path, buf, sizeof buf) <= 0) continue;
        const char *p = strrchr(buf, ')');
        unsigned long long ut = 0, st = 0;
        if (p && sscanf(p + 2, "%*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu", &ut, &st) == 2) ticks0[i] = ut + st;
    }
    /* The GPU's own load, where the kernel shows it (perf_android.c's HUD reads the same files): busy over the half
     * second with no work finished is a GPU stuck on work; idle is a GPU nobody gives work to. */
    static const char *const gpu_load_files[] = {
        "/sys/class/kgsl/kgsl-3d0/gpubusy", "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "/sys/kernel/gpu/gpu_busy",
        "/sys/class/misc/mali0/device/utilization", "/sys/kernel/ged/hal/gpu_utilization",
    };
    char gpu_load0[5][64];
    for (int i = 0; i < 5; ++i)
        if (read_text(gpu_load_files[i], gpu_load0[i], sizeof gpu_load0[i]) <= 0) gpu_load0[i][0] = 0;
    const struct timespec half = {0, 500000000};
    nanosleep(&half, NULL);
    for (int i = 0; i < 5; ++i) {
        char now_load[64];
        if (!gpu_load0[i][0] || read_text(gpu_load_files[i], now_load, sizeof now_load) <= 0) continue;
        unsigned long long b0 = 0, t0 = 0, b1 = 0, t1 = 0;
        if (i == 0 && sscanf(gpu_load0[i], "%llu %llu", &b0, &t0) == 2 && sscanf(now_load, "%llu %llu", &b1, &t1) == 2)
            b4s_stall_printf("GPU load (%s): busy %llu of %llu over 0.5 s (raw now: %s)", gpu_load_files[i], b1, t1, now_load);
        else
            b4s_stall_printf("GPU load (%s): %s, 0.5 s later %s", gpu_load_files[i], gpu_load0[i], now_load);
    }
    load_code_maps();
    const long hz = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    const uint64_t now = now_ns();
    b4s_stall_printf("threads (%d): tid name state cpu%% over 0.5 s | kernel wait | syscall | waits on | stack "
                     "(module+offset; libmain/librecomp: llvm-symbolizer on the unstripped .so)",
                     count);
    for (int i = 0; i < count; ++i) {
        const int tid = tids[i];
        if (tid == self) continue;
        char name[32] = "?", state = '?', wchan[64] = "", sys[64] = "", wait[160] = "", stack[700] = "";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        read_text(path, name, sizeof name);
        snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
        unsigned long long ticks = ticks0[i];
        if (read_text(path, buf, sizeof buf) > 0) {
            const char *p = strrchr(buf, ')');
            unsigned long long ut = 0, st = 0;
            if (p && sscanf(p + 2, "%c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu", &state, &ut, &st) == 3) ticks = ut + st;
        }
        const double cpu = ticks >= ticks0[i] ? (double)(ticks - ticks0[i]) * 100.0 / (double)hz / 0.5 : 0.0;
        snprintf(path, sizeof path, "/proc/self/task/%d/wchan", tid);
        if (read_text(path, wchan, sizeof wchan) <= 0 || !strcmp(wchan, "0")) wchan[0] = 0;
        snprintf(path, sizeof path, "/proc/self/task/%d/syscall", tid);
        if (read_text(path, buf, sizeof buf) > 0) {
            long long nr = 0;
            unsigned long long arg[6] = {0}, sp = 0, pc = 0;
            if (!strncmp(buf, "running", 7)) {
                snprintf(sys, sizeof sys, "running");
            } else if (sscanf(buf, "%lld %llx %llx %llx %llx %llx %llx %llx %llx", &nr, &arg[0], &arg[1], &arg[2], &arg[3],
                              &arg[4], &arg[5], &sp, &pc) == 9) {
                snprintf(sys, sizeof sys, "sys %lld(0x%llx,0x%llx)", nr, arg[0], arg[1]);
                stack_frames((uintptr_t)sp, (uintptr_t)pc, stack, sizeof stack);
            } else if (sscanf(buf, "%lld %llx %llx", &nr, &sp, &pc) == 3 && nr < 0) {
                snprintf(sys, sizeof sys, "not in a syscall");
                stack_frames((uintptr_t)sp, (uintptr_t)pc, stack, sizeof stack);
            }
        }
        for (unsigned s = 0; s < WAIT_SLOTS && s < atomic_load(&wait_slots_used); ++s) {
            const char *what = atomic_load_explicit(&wait_slots[s].what, memory_order_acquire);
            if (atomic_load_explicit(&wait_slots[s].tid, memory_order_acquire) != tid || !what) continue;
            const uint64_t since = atomic_load_explicit(&wait_slots[s].since_ns, memory_order_relaxed);
            snprintf(wait, sizeof wait, "%s (0x%llx, 0x%llx) for %.0f ms", what,
                     (unsigned long long)atomic_load_explicit(&wait_slots[s].a, memory_order_relaxed),
                     (unsigned long long)atomic_load_explicit(&wait_slots[s].b, memory_order_relaxed),
                     since && now > since ? (double)(now - since) / 1e6 : 0.0);
        }
        b4s_stall_printf("%d %s %c %.0f%% | %s | %s | %s |%s", tid, name, state, cpu, wchan[0] ? wchan : "-", sys[0] ? sys : "-",
                         wait[0] ? wait : "-", stack);
    }
}

typedef struct {
    char what[96];
    uint64_t waited_ns;
    unsigned index, number;
} SnapArgs;

static void *snapshot_main(void *p) {
    SnapArgs a = *(SnapArgs *)p;
    free(p);
    pthread_setname_np(pthread_self(), "b4s:StallSnap");
    snap_number = a.number;
    static const char *const nth[] = {"", "first", "second", "third"};
    b4s_stall_printf("GPU stall snapshot (%s, waited %.1f s, the %s of this wait; B4S_STALL_SNAPSHOTS=0 turns these off)",
                     a.what, (double)a.waited_ns / 1e9, a.index < 4 ? nth[a.index] : "next");
    if (b4s_label_stall_report) b4s_label_stall_report();
    thread_table();
    if (b4s_cpu_stall_report) b4s_cpu_stall_report();
    fflush(stdout);
    /* The GPU side last, and the next snapshot allowed before it: it reads the Vulkan timelines, which a driver
     * that hung may never answer (this thread then stays there; the stalled wait does not). */
    atomic_store(&snap_running, 0);
    if (bbgpu_stall_report) bbgpu_stall_report();
    b4s_stall_printf("snapshot end");
    fflush(stdout);
    return NULL;
}

void b4s_stall_snapshot(const char *what, uint64_t waited_ns, unsigned index) {
    static int limit = -1;
    if (limit < 0) {
        const char *env = getenv("B4S_STALL_SNAPSHOTS");
        limit = env && *env ? atoi(env) : 9;
        if (limit < 0) limit = 0;
        if (limit > 60) limit = 60;
    }
    if (!limit || atomic_load(&snaps_taken) >= (unsigned)limit) return;
    if (atomic_exchange(&snap_running, 1)) {
        printf("GPU stall snapshot skipped (%s): another one is being taken\n", what);
        return;
    }
    SnapArgs *args = malloc(sizeof *args);
    if (!args) {
        atomic_store(&snap_running, 0);
        return;
    }
    snprintf(args->what, sizeof args->what, "%s", what);
    args->waited_ns = waited_ns;
    args->index = index;
    args->number = atomic_fetch_add(&snaps_taken, 1) + 1;
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, snapshot_main, args)) {
        free(args);
        atomic_store(&snap_running, 0);
    }
    pthread_attr_destroy(&attr);
}

static void *selftest_main(void *p) {
    const struct timespec t = {(time_t)(uintptr_t)p, 0};
    nanosleep(&t, NULL);
    b4s_stall_snapshot("a test without a stall (B4S_STALL_SNAPSHOT_AT)", 0, 1);
    return NULL;
}

void b4s_stall_snapshot_selftest(void) {
    const char *env = getenv("B4S_STALL_SNAPSHOT_AT");
    const int seconds = env && *env ? atoi(env) : 0;
    if (seconds <= 0) return;
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&thread, &attr, selftest_main, (void *)(uintptr_t)seconds);
    pthread_attr_destroy(&attr);
}
