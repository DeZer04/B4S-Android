/* B4S, 2026-12-09 (docs/research/mali-0x88-root-cause-2026-12-09.md): B4S_KBASE_IMPORT, the memory attributes a
 * PanVK driver on Arm's kbase asks for when it imports a dma-buf (the swapchain's buffers).
 *
 * JimVulkan's PanVK r10 imports every dma-buf with kbase flags 0x200f: CPU and GPU read/write, SAME_VA, GPU-cached
 * and non-shareable, while all of its own memory is COHERENT_LOCAL (inner-shareable). With it the X7 Pro, a G615 and
 * a G925 lost the device with kbase exception 0x88 (GPU_SHAREABILITY_FAULT, no address space named). adesyaefull's
 * PanVK G925 v0.0.3, which ran 74 + 63 minutes at the screen's size on the G925 that r10 lost in 6 s, imports with
 * 0x4200f | UNCACHED_GPU on a CSF GPU (read off its kbase_kmod_bo_import); OpenMali fixed the same 0x88 on a Poco X8
 * by giving its imports COHERENT_LOCAL (OpenMali PR #283).
 *
 * The pure part (the switch's words, which ioctl is an import, the flags it gets), shared with the host test
 * (tools/bench/kbase_import_hook_test.sh). The hook itself is kbase_import_hook.c. */
#pragma once

#include <stdint.h>
#include <string.h>

enum b4s_kbase_import_mode {
    B4S_KBASE_IMPORT_OFF,      /* the driver's own flags, no hook (default) */
    B4S_KBASE_IMPORT_LOG,      /* hook in place, flags unchanged, the imports logged (the control) */
    B4S_KBASE_IMPORT_UNCACHED, /* + UNCACHED_GPU | IMPORT_SHARED: PanVK G925 v0.0.3's flags */
    B4S_KBASE_IMPORT_LOCAL,    /* + COHERENT_LOCAL: OpenMali's fix, the shareability of the driver's own memory */
};

/* kbase's base_mem_alloc_flags bits (mali_base_mem_priv.h / mali_base_kernel.h, r38-r49). */
#define B4S_BASE_MEM_COHERENT_LOCAL (1ull << 11)
#define B4S_BASE_MEM_IMPORT_SHARED (1ull << 18)
#define B4S_BASE_MEM_UNCACHED_GPU (1ull << 21)
#define B4S_BASE_MEM_IMPORT_TYPE_UMM 2u /* a dma-buf */

/* B4S_KBASE_IMPORT: "uncached" (v003), "local" (coherent), "log"; anything else (off, 0, mati) or unset = off. */
static inline enum b4s_kbase_import_mode b4s_kbase_import_mode_from(const char *value) {
    if (!value || !*value) return B4S_KBASE_IMPORT_OFF;
    if (!strcmp(value, "uncached") || !strcmp(value, "v003")) return B4S_KBASE_IMPORT_UNCACHED;
    if (!strcmp(value, "local") || !strcmp(value, "coherent")) return B4S_KBASE_IMPORT_LOCAL;
    if (!strcmp(value, "log")) return B4S_KBASE_IMPORT_LOG;
    return B4S_KBASE_IMPORT_OFF;
}

static inline const char *b4s_kbase_import_mode_name(enum b4s_kbase_import_mode mode) {
    switch (mode) {
    case B4S_KBASE_IMPORT_LOG: return "log";
    case B4S_KBASE_IMPORT_UNCACHED: return "uncached";
    case B4S_KBASE_IMPORT_LOCAL: return "local";
    default: return "off";
    }
}

/* KBASE_IOCTL_MEM_IMPORT: _IOWR(0x80, 22, ...) with kbase's 24-byte union, or the 40-byte one some MediaTek kernels
 * take (r10 tries both). Only the low 32 bits count: bionic's ioctl takes an int. */
static inline int b4s_kbase_is_mem_import(uint32_t request) {
    const uint32_t dir = request >> 30, size = (request >> 16) & 0x3fffu, type = (request >> 8) & 0xffu;
    return dir == 3u && type == 0x80u && (request & 0xffu) == 22u && (size == 24u || size == 40u);
}

/* The flags an import of a dma-buf gets in `mode`. */
static inline uint64_t b4s_kbase_import_flags(enum b4s_kbase_import_mode mode, uint64_t flags) {
    switch (mode) {
    case B4S_KBASE_IMPORT_UNCACHED: return flags | B4S_BASE_MEM_UNCACHED_GPU | B4S_BASE_MEM_IMPORT_SHARED;
    case B4S_KBASE_IMPORT_LOCAL: return flags | B4S_BASE_MEM_COHERENT_LOCAL;
    default: return flags;
    }
}

/* The file name part of a path. */
static inline const char *b4s_kbase_base_name(const char *path) {
    const char *slash = path ? strrchr(path, '/') : NULL;
    return slash ? slash + 1 : path;
}
