/* POSIX/Android implementations of the PC port's compat_* helpers. */
#define _GNU_SOURCE
#include "compat_posix.h"

#include <errno.h>
#include <ftw.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

long compat_utc_offset(time_t t) {
    struct tm local;
    if (!localtime_r(&t, &local)) return 0;
    return local.tm_gmtoff;
}

int compat_random(void *buffer, size_t size) {
    unsigned char *at = buffer;
    while (size) {
        ssize_t got = getrandom(at, size, 0);
        if (got < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        at += got;
        size -= (size_t)got;
    }
    return 0;
}

void compat_sleep_ns(uint64_t ns) {
    struct timespec left = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
    while (nanosleep(&left, &left) && errno == EINTR) {}
}

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st; (void)type; (void)ftw;
    return remove(path);
}

int compat_remove_tree(const char *path) {
    return nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

int compat_cpu_times(int who, int64_t *user_us, int64_t *kernel_us) {
    struct rusage usage;
    if (getrusage(who, &usage)) return -1;
    *user_us = (int64_t)usage.ru_utime.tv_sec * 1000000 + usage.ru_utime.tv_usec;
    *kernel_us = (int64_t)usage.ru_stime.tv_sec * 1000000 + usage.ru_stime.tv_usec;
    return 0;
}

unsigned long compat_thread_id(void) {
    return (unsigned long)gettid();
}

int compat_current_cpu(void) {
    return sched_getcpu();
}

uintptr_t compat_thread_stack_high(void) {
    pthread_attr_t attr;
    void *low = NULL;
    size_t size = 0;
    if (pthread_getattr_np(pthread_self(), &attr)) return 0;
    pthread_attr_getstack(&attr, &low, &size);
    pthread_attr_destroy(&attr);
    return (uintptr_t)low + size;
}

/* Reads this process's memory without faulting: process_vm_readv returns EFAULT instead. */
ssize_t compat_read_own_memory(void *out, const void *source, size_t size) {
    struct iovec local = {out, size}, remote = {(void *)source, size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
}
