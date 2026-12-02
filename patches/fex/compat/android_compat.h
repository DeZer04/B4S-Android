// Force-included into every C++ file of the FEX build for Android (see README.md).
// Fills gaps between bionic/NDK r28 and the glibc/libc++ that FEX targets.
#pragma once

#include "atomic_ref_compat.h"

#if defined(__ANDROID__)
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

// glibc declares getdents64(); bionic only has the syscall (FEXCore Utils/FileUtils.cpp).
static inline ssize_t getdents64(int fd, void* dirp, size_t count) {
  return syscall(SYS_getdents64, fd, dirp, count);
}
#endif
