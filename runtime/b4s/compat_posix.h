/* POSIX/Android implementations of the PC port's compat_* helpers (pcport/compat_win.h
 * declares the same functions for Windows only, so the Linux path never had them). */
#ifndef B4S_COMPAT_POSIX_H
#define B4S_COMPAT_POSIX_H
#ifndef _WIN32

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

long compat_utc_offset(time_t t);
int compat_random(void *buffer, size_t size);
void compat_sleep_ns(uint64_t ns);
int compat_remove_tree(const char *path);
int compat_cpu_times(int who, int64_t *user_us, int64_t *kernel_us);
unsigned long compat_thread_id(void);
int compat_current_cpu(void);
uintptr_t compat_thread_stack_high(void);
ssize_t compat_read_own_memory(void *out, const void *source, size_t size);
/* Windows commits thread stacks page by page; Linux maps them up front. */
static inline void compat_commit_current_stack(void) {}

#ifdef __cplusplus
}
#endif

#endif
#endif
