/* B4S, 2026-12-09 (docs/research/mali-0x88-root-cause-2026-12-09.md): B4S_KBASE_IMPORT=uncached|local|log, the
 * memory attributes the player's PanVK driver gets for its dma-buf imports (kbase_import_hook.h has the why).
 *
 * The driver calls libc's ioctl through its PLT (r10: one JUMP_SLOT for "ioctl", the only way it reaches kbase).
 * After the instance is created (the driver is loaded then, under libadrenotools), its GOT slot for ioctl is pointed
 * at b4s_kbase_ioctl, which passes every request through unchanged except KBASE_IOCTL_MEM_IMPORT of a dma-buf: that
 * one gets the mode's flags. If the kernel refuses them, the same import is retried with the driver's own flags and
 * the hook passes everything unchanged from then on. Nothing else in the driver changes.
 *
 * Off (the default): nothing is patched. Only a custom driver (B4S_GPU_DRIVER, the player's) on an Arm GPU is
 * touched; the phone's own Mali driver never is. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* dl_iterate_phdr on glibc (the host test); the build defines it */
#endif
#include "kbase_import_hook.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && (defined(__aarch64__) || defined(__x86_64__))
#include <elf.h>
#include <link.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__aarch64__)
#define B4S_R_JUMP_SLOT 1026u /* R_AARCH64_JUMP_SLOT */
#define B4S_R_GLOB_DAT 1025u  /* R_AARCH64_GLOB_DAT */
#else
#define B4S_R_JUMP_SLOT 7u /* R_X86_64_JUMP_SLOT (the host test) */
#define B4S_R_GLOB_DAT 6u  /* R_X86_64_GLOB_DAT */
#endif

#define B4S_ARM_VENDOR 0x13B5u
#define B4S_IMPORTS_LOGGED 12u

#ifdef B4S_KBASE_HOOK_TEST /* the host test plays the kernel (tools/bench/kbase_import_hook_test.c) */
int b4s_kbase_hook_test_ioctl(int fd, unsigned long request, void *arg);
#define B4S_REAL_IOCTL b4s_kbase_hook_test_ioctl
#else
#define B4S_REAL_IOCTL ioctl
#endif

static enum b4s_kbase_import_mode hook_mode;
static atomic_uint imports_seen, imports_changed, imports_refused, imports_failed;
static atomic_bool hook_passthrough; /* set after a refusal: the driver's own flags from then on */
static unsigned slots_patched;
static char hook_driver[96];

/* The driver's ioctl. bionic's takes (int, int, ...); the request is read as its low 32 bits. Every argument of a
 * variadic call is passed as a fixed one would be on AArch64 and x86-64 Linux, so the third arrives in arg. */
static int b4s_kbase_ioctl(int fd, unsigned long request, void *arg) {
    const uint32_t req = (uint32_t)request;
    if (!arg || !b4s_kbase_is_mem_import(req)) return B4S_REAL_IOCTL(fd, req, arg);
    uint64_t in_flags;
    uint32_t type;
    memcpy(&in_flags, arg, sizeof in_flags);
    memcpy(&type, (const char *)arg + 16, sizeof type); /* in.type, after in.flags and in.phandle */
    if (type != B4S_BASE_MEM_IMPORT_TYPE_UMM) return B4S_REAL_IOCTL(fd, req, arg);

    const unsigned n = atomic_fetch_add(&imports_seen, 1) + 1;
    const size_t size = (req >> 16) & 0x3fffu;
    unsigned char saved[40];
    memcpy(saved, arg, size);
    const uint64_t want = atomic_load(&hook_passthrough) ? in_flags : b4s_kbase_import_flags(hook_mode, in_flags);
    if (want != in_flags) memcpy(arg, &want, sizeof want);
    int ret = B4S_REAL_IOCTL(fd, req, arg);
    int err = errno;
    if (ret != 0 && want != in_flags) {
        const int refused_errno = err;
        memcpy(arg, saved, size);
        atomic_store(&hook_passthrough, true);
        atomic_fetch_add(&imports_refused, 1);
        ret = B4S_REAL_IOCTL(fd, req, arg);
        err = errno;
        printf("B4S: kbase import #%u: the kernel refused flags 0x%" PRIx64 " (errno %d); with the driver's own "
               "0x%" PRIx64 ": %s. B4S_KBASE_IMPORT=%s passes the driver's flags from now on\n",
               n, want, refused_errno, in_flags, ret == 0 ? "imported" : strerror(err),
               b4s_kbase_import_mode_name(hook_mode));
        fflush(stdout);
        errno = err;
        if (ret != 0) atomic_fetch_add(&imports_failed, 1);
        return ret;
    }
    if (ret != 0) {
        atomic_fetch_add(&imports_failed, 1);
    } else {
        if (want != in_flags) atomic_fetch_add(&imports_changed, 1);
        if (n <= B4S_IMPORTS_LOGGED) {
            uint64_t out_flags, va_pages;
            memcpy(&out_flags, arg, sizeof out_flags);                     /* out.flags */
            memcpy(&va_pages, (const char *)arg + 16, sizeof va_pages);    /* out.va_pages */
            const uint64_t kept = want & (B4S_BASE_MEM_UNCACHED_GPU | B4S_BASE_MEM_COHERENT_LOCAL);
            char asked[40];
            if (want != in_flags) snprintf(asked, sizeof asked, " -> 0x%" PRIx64, want);
            else snprintf(asked, sizeof asked, " (unchanged)");
            printf("B4S: kbase import #%u (dma-buf, %" PRIu64 " KiB): flags 0x%" PRIx64 "%s, the kernel's 0x%" PRIx64
                   "%s\n",
                   n, va_pages * 4, in_flags, asked, out_flags,
                   kept && (out_flags & kept) != kept ? " (it dropped the requested bits)" : "");
            fflush(stdout);
        }
    }
    errno = err;
    return ret;
}

typedef struct {
    const char *base_name;
    unsigned found, patched, failed;
    char path[160];
} HookSearch;

/* Patches one GOT slot. A slot in the object's RELRO (read-only after relocation) is opened for the write and
 * closed again, as the linker left it; one in a writable segment is written as it is. */
static int patch_slot(void **slot, uintptr_t relro_start, uintptr_t relro_end) {
    const uintptr_t at = (uintptr_t)slot;
    const long page_size = sysconf(_SC_PAGESIZE);
    const uintptr_t page = at & ~(uintptr_t)(page_size - 1);
    const int relro = at >= relro_start && at < relro_end;
    if (relro && mprotect((void *)page, (size_t)page_size, PROT_READ | PROT_WRITE) != 0) return -1;
    __atomic_store_n(slot, (void *)b4s_kbase_ioctl, __ATOMIC_RELEASE);
    if (relro) mprotect((void *)page, (size_t)page_size, PROT_READ);
    return 0;
}

static void patch_relocations(HookSearch *s, uintptr_t bias, const ElfW(Rela) *rel, size_t bytes,
                              const ElfW(Sym) *symtab, const char *strtab, uintptr_t relro_start,
                              uintptr_t relro_end) {
    if (!rel || !symtab || !strtab) return;
    for (size_t i = 0; i < bytes / sizeof *rel; ++i) {
        const uint32_t type = (uint32_t)ELF64_R_TYPE(rel[i].r_info);
        if (type != B4S_R_JUMP_SLOT && type != B4S_R_GLOB_DAT) continue;
        const ElfW(Sym) *sym = &symtab[ELF64_R_SYM(rel[i].r_info)];
        if (strcmp(strtab + sym->st_name, "ioctl") != 0) continue;
        void **slot = (void **)(bias + rel[i].r_offset);
        if (*slot == (void *)b4s_kbase_ioctl) continue;
        if (patch_slot(slot, relro_start, relro_end) == 0) ++s->patched;
        else ++s->failed;
    }
}

/* Addresses in the dynamic section: link-time on Android (bionic leaves the section alone), already relocated on
 * glibc; an object's link-time addresses are far below its load bias either way. */
static uintptr_t dyn_addr(uintptr_t value, uintptr_t bias) {
    return value < bias ? value + bias : value;
}

static int find_driver(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    HookSearch *s = data;
    const char *name = info->dlpi_name;
    if (!name || !*name || strcmp(b4s_kbase_base_name(name), s->base_name) != 0) return 0;
    ++s->found;
    snprintf(s->path, sizeof s->path, "%s", name);
    const uintptr_t bias = (uintptr_t)info->dlpi_addr;
    const ElfW(Dyn) *dyn = NULL;
    uintptr_t relro_start = 0, relro_end = 0;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn) *)(bias + ph->p_vaddr);
        if (ph->p_type == PT_GNU_RELRO) {
            relro_start = bias + ph->p_vaddr;
            relro_end = relro_start + ph->p_memsz;
        }
    }
    if (!dyn) return 0;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    const ElfW(Rela) *jmprel = NULL, *rela = NULL;
    size_t pltrelsz = 0, relasz = 0;
    int plt_is_rela = 1;
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
        case DT_SYMTAB: symtab = (const ElfW(Sym) *)dyn_addr(d->d_un.d_ptr, bias); break;
        case DT_STRTAB: strtab = (const char *)dyn_addr(d->d_un.d_ptr, bias); break;
        case DT_JMPREL: jmprel = (const ElfW(Rela) *)dyn_addr(d->d_un.d_ptr, bias); break;
        case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
        case DT_PLTREL: plt_is_rela = d->d_un.d_val == DT_RELA; break;
        case DT_RELA: rela = (const ElfW(Rela) *)dyn_addr(d->d_un.d_ptr, bias); break;
        case DT_RELASZ: relasz = d->d_un.d_val; break;
        default: break;
        }
    }
    if (plt_is_rela) patch_relocations(s, bias, jmprel, pltrelsz, symtab, strtab, relro_start, relro_end);
    patch_relocations(s, bias, rela, relasz, symtab, strtab, relro_start, relro_end);
    return 0;
}

/* Called once the instance exists (vk_instance.cpp, Instance::CollectDeviceParameters). driver_path: the custom
 * driver's file (B4S_GPU_DRIVER); NULL or empty for the phone's own driver. Returns the number of slots patched. */
unsigned b4s_kbase_import_hook_install_for(const char *driver_path, unsigned vendor_id, const char *mode_value) {
    static atomic_bool done;
    if (vendor_id != B4S_ARM_VENDOR || !driver_path || !*driver_path) return 0;
    if (atomic_exchange(&done, true)) return slots_patched;
    hook_mode = b4s_kbase_import_mode_from(mode_value);
    if (hook_mode == B4S_KBASE_IMPORT_OFF) {
        printf("B4S: kbase import hook off: the driver's own dma-buf import flags (B4S_KBASE_IMPORT=uncached, local "
               "or log to try)\n");
        fflush(stdout);
        return 0;
    }
    HookSearch s = {.base_name = b4s_kbase_base_name(driver_path)};
    dl_iterate_phdr(find_driver, &s);
    slots_patched = s.patched;
    snprintf(hook_driver, sizeof hook_driver, "%s", s.base_name);
    if (!s.found) {
        printf("B4S: kbase import hook (B4S_KBASE_IMPORT=%s): %s is not loaded; nothing patched\n",
               b4s_kbase_import_mode_name(hook_mode), s.base_name);
    } else if (!s.patched) {
        printf("B4S: kbase import hook (B4S_KBASE_IMPORT=%s): no ioctl slot in %s (%u failed); nothing patched\n",
               b4s_kbase_import_mode_name(hook_mode), s.path, s.failed);
    } else {
        printf("B4S: kbase import hook (B4S_KBASE_IMPORT=%s): %u ioctl slot%s of %s patched; dma-buf imports get "
               "%s\n",
               b4s_kbase_import_mode_name(hook_mode), s.patched, s.patched == 1 ? "" : "s", s.path,
               hook_mode == B4S_KBASE_IMPORT_UNCACHED ? "UNCACHED_GPU | IMPORT_SHARED (PanVK G925 v0.0.3's flags)"
               : hook_mode == B4S_KBASE_IMPORT_LOCAL  ? "COHERENT_LOCAL (OpenMali's fix)"
                                                      : "the driver's own flags, logged");
    }
    fflush(stdout);
    return s.patched;
}

void b4s_kbase_import_hook_install(unsigned vendor_id) {
    b4s_kbase_import_hook_install_for(getenv("B4S_GPU_DRIVER"), vendor_id, getenv("B4S_KBASE_IMPORT"));
}

/* One line for the device-loss report (vk_driver.c, b4s_vulkan_driver_log); nothing when the hook is not in place. */
void b4s_kbase_import_hook_report(void) {
    if (!slots_patched) return;
    printf("kbase import hook (B4S_KBASE_IMPORT=%s, %s): %u dma-buf imports, %u with changed flags, %u refused by "
           "the kernel, %u failed\n",
           b4s_kbase_import_mode_name(hook_mode), hook_driver, atomic_load(&imports_seen),
           atomic_load(&imports_changed), atomic_load(&imports_refused), atomic_load(&imports_failed));
    fflush(stdout);
}

#else /* not Linux on AArch64 or x86-64: nothing to hook */
unsigned b4s_kbase_import_hook_install_for(const char *driver_path, unsigned vendor_id, const char *mode_value) {
    (void)driver_path;
    (void)vendor_id;
    (void)mode_value;
    return 0;
}
void b4s_kbase_import_hook_install(unsigned vendor_id) { (void)vendor_id; }
void b4s_kbase_import_hook_report(void) {}
#endif
