/* B4S-Android (GPL-2.0-or-later): "GPU macet", a wait for the GPU over B4S_GPU_STALL_NS (gpu_stall.c). */
#ifndef B4S_GPU_STALL_H
#define B4S_GPU_STALL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A wait for the GPU this long with no progress at all is a stall: the GPU (or its driver) has hung or is
 * recovering. */
#define B4S_GPU_STALL_NS 3000000000ull

/* B4S, 2026-12-02 (0.1.2): progress, from wherever the GPU side moves on: a submission the GPU finished
 * (vk_semaphore.cpp), a label it wrote (label_wait.c), command packets the GPU thread got through
 * (liverpool.cpp; also while it loads: uploads, pipelines). A wait over 3 s during which none of this
 * happened is a stall; a loading frame with the GPU thread busy on the CPU is not (a Poco X6 battle load:
 * 3.6 s, 2.8 s of it on the CPU, was taken for one by 0.1.1). */
void b4s_gpu_progress(void);

/* One wait, watched: begin when it starts; check now and then while it lasts (true once, when it becomes a
 * stall: logged and noted); end when it is over ("went on after ...").
 * B4S, 2026-12-08: a stall also takes a snapshot of the threads and the GPU side (b4s_stall_snapshot), and
 * again at 10 s and 30 s while the same wait lasts (`snaps`: the snapshots taken). */
typedef struct {
    uint32_t epoch;
    uint64_t start_ns, window_ns, window_count;
    int noted;
    uint32_t snaps;
} B4sStallWatch;
void b4s_stall_watch_begin(B4sStallWatch *w);
int b4s_stall_watch_check(B4sStallWatch *w, const char *what);
void b4s_stall_watch_end(const B4sStallWatch *w, const char *what);

/* Taken when a wait starts; a stall counts only when it is the same at the threshold (the app did not go
 * to the background meanwhile, where the game holds its frames on purpose) and the app is in front. */
uint32_t b4s_gpu_stall_epoch(void);
int b4s_gpu_stall_counts(uint32_t epoch_at_start);

/* A wait has passed the threshold (`what`: what it waits for); logged and noted for the launcher's
 * next start (<B4S_PRIVATE_DIR>/gpu_stall.txt). Then, when the same wait ends: recovered. */
void b4s_gpu_stall_note(const char *what, uint64_t waited_ns);
void b4s_gpu_stall_recovered(const char *what, uint64_t waited_ns);

/* B4S, 2026-12-08 (docs/research/gpu-stall-transition-2026-12-08.md): the stall snapshot, which tells a GPU
 * that never finishes its work from the port's threads waiting for each other. Taken on a thread of its own
 * (the stalled wait goes on as before; a snapshot that blocks in the driver blocks only itself), at most
 * B4S_STALL_SNAPSHOTS times a run (default 9; 0: never). Lines start with "[stall N]":
 *  - the label waits in progress: label address, value expected, value now (label_wait.c);
 *  - the GPU side (bbgpu_stall_report, gpu/.../driver.cpp): each Vulkan timeline's submitted and finished
 *    ticks, the GPU command thread's state (idle or decoding, the packet it is at, the queues), flips, frames;
 *  - the guest threads: the import each one is in (cpu_fex.cpp);
 *  - every thread: state, CPU used over 0.5 s, the kernel wait and syscall, what it waits on (b4s_wait_begin)
 *    and the return addresses on its stack (module+offset; offline: llvm-symbolizer on the unstripped .so).
 * Nothing of it runs per frame: the waits below cost a clock read and a few stores. */
void b4s_stall_snapshot(const char *what, uint64_t waited_ns, unsigned index);
/* For the snapshot's parts: one line, "[stall N] " in front (the snapshot thread only). */
void b4s_stall_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* Reads `size` bytes at `address` without faulting (0 when unreadable). */
int b4s_stall_peek(const void *address, void *out, uint64_t size);
/* B4S_STALL_SNAPSHOT_AT=<s>: one snapshot <s> seconds after the call, without a stall (to check the snapshot on a
 * phone; label_wait.c calls this once at the start). */
void b4s_stall_snapshot_selftest(void);

/* B4S, 2026-12-08: what this thread waits on now, for the snapshot: set around waits that may last (`what` a
 * string literal, `a`/`b` its numbers), the previous one kept in `saved` and put back by b4s_wait_end. */
typedef struct {
    const char *what;
    uint64_t a, b, since_ns;
} B4sWaitState;
void b4s_wait_begin(const char *what, uint64_t a, uint64_t b, B4sWaitState *saved);
void b4s_wait_end(const B4sWaitState *saved);

#ifdef __cplusplus
}

/* B4S, 2026-12-08: b4s_wait_begin/b4s_wait_end for a scope. */
struct B4sWaitScope {
    B4sWaitState saved;
    explicit B4sWaitScope(const char *what, uint64_t a = 0, uint64_t b = 0) {
        b4s_wait_begin(what, a, b, &saved);
    }
    ~B4sWaitScope() {
        b4s_wait_end(&saved);
    }
    B4sWaitScope(const B4sWaitScope &) = delete;
    B4sWaitScope &operator=(const B4sWaitScope &) = delete;
};
#endif
#endif
