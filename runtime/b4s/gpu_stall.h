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
 * stall: logged and noted); end when it is over ("went on after ..."). */
typedef struct {
    uint32_t epoch;
    uint64_t start_ns, window_ns, window_count;
    int noted;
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

#ifdef __cplusplus
}
#endif
#endif
