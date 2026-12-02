/* B4S-Android (GPL-2.0-or-later): "GPU macet", a wait for the GPU over B4S_GPU_STALL_NS (gpu_stall.c). */
#ifndef B4S_GPU_STALL_H
#define B4S_GPU_STALL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A wait for the GPU this long is a stall: the GPU (or its driver) has hung or is recovering. */
#define B4S_GPU_STALL_NS 3000000000ull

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
