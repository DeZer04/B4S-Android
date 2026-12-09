/* B4S-Android: host test of runtime/b4s/kbase_import_hook.c (B4S_KBASE_IMPORT, docs/research/mali-0x88-root-cause-
 * 2026-12-09.md) on Linux x86-64. The pure part (the switch's words, which ioctl is an import, the flags), and the
 * hook end to end: a stand-in driver library (built by kbase_import_hook_test.sh, named like the player's driver)
 * calls libc's ioctl through its PLT; the hook patches that GOT slot (full RELRO, -z now), and this program plays
 * the kernel (b4s_kbase_hook_test_ioctl), accepting or refusing the flags it is given. */
#include "kbase_import_hook.h"

#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned b4s_kbase_import_hook_install_for(const char *driver_path, unsigned vendor_id, const char *mode_value);
void b4s_kbase_import_hook_report(void);

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

#define IMPORT_24 0xc0188016u /* KBASE_IOCTL_MEM_IMPORT, kbase's 24-byte union */
#define IMPORT_40 0xc0288016u /* the 40-byte one (MediaTek, r10 tries it too) */
#define MEM_ALLOC 0xc0208005u /* KBASE_IOCTL_MEM_ALLOC */
#define MEM_FREE 0x40088007u  /* KBASE_IOCTL_MEM_FREE */
#define R10_IMPORT_FLAGS 0x200full

union import_req {
    struct {
        uint64_t flags, phandle;
        uint32_t type, padding;
    } in;
    struct {
        uint64_t flags, gpu_va, va_pages;
    } out;
    uint8_t pad40[40];
};

/* The test's kernel. */
static unsigned kernel_calls;
static unsigned long kernel_last_request;
static uint64_t kernel_last_flags;
static void *kernel_last_arg;
static uint64_t kernel_refuse_bits; /* flags with any of these are refused (EINVAL) */

int b4s_kbase_hook_test_ioctl(int fd, unsigned long request, void *arg) {
    (void)fd;
    ++kernel_calls;
    kernel_last_request = request;
    kernel_last_arg = arg;
    if (b4s_kbase_is_mem_import((uint32_t)request)) {
        union import_req *r = arg;
        kernel_last_flags = r->in.flags;
        if (r->in.flags & kernel_refuse_bits) {
            errno = EINVAL;
            return -1;
        }
        const uint64_t flags = (r->in.flags & ~(1ull << 13)) | (1ull << 12) | (1ull << 14); /* CACHED_CPU, NEED_MMAP */
        r->out.flags = flags;
        r->out.gpu_va = 0x41000;
        r->out.va_pages = 3240;
    }
    return 0;
}

static void pure_tests(void) {
    CHECK(b4s_kbase_import_mode_from(NULL) == B4S_KBASE_IMPORT_OFF);
    CHECK(b4s_kbase_import_mode_from("") == B4S_KBASE_IMPORT_OFF);
    CHECK(b4s_kbase_import_mode_from("off") == B4S_KBASE_IMPORT_OFF);
    CHECK(b4s_kbase_import_mode_from("0") == B4S_KBASE_IMPORT_OFF);
    CHECK(b4s_kbase_import_mode_from("mati") == B4S_KBASE_IMPORT_OFF);
    CHECK(b4s_kbase_import_mode_from("uncached") == B4S_KBASE_IMPORT_UNCACHED);
    CHECK(b4s_kbase_import_mode_from("v003") == B4S_KBASE_IMPORT_UNCACHED);
    CHECK(b4s_kbase_import_mode_from("local") == B4S_KBASE_IMPORT_LOCAL);
    CHECK(b4s_kbase_import_mode_from("coherent") == B4S_KBASE_IMPORT_LOCAL);
    CHECK(b4s_kbase_import_mode_from("log") == B4S_KBASE_IMPORT_LOG);
    CHECK(!strcmp(b4s_kbase_import_mode_name(B4S_KBASE_IMPORT_UNCACHED), "uncached"));

    CHECK(b4s_kbase_is_mem_import(IMPORT_24));
    CHECK(b4s_kbase_is_mem_import(IMPORT_40));
    CHECK(!b4s_kbase_is_mem_import(MEM_ALLOC));
    CHECK(!b4s_kbase_is_mem_import(MEM_FREE));
    CHECK(!b4s_kbase_is_mem_import(0xc0208016u)); /* 32 bytes: no such shape */
    CHECK(!b4s_kbase_is_mem_import(0xc0188116u)); /* another driver's type */
    CHECK(!b4s_kbase_is_mem_import(0x80188016u)); /* read only */

    /* r10's 0x200f: uncached = PanVK G925 v0.0.3's 0x4200f | UNCACHED_GPU on CSF (0x24200f); local = + bit 11. */
    CHECK(b4s_kbase_import_flags(B4S_KBASE_IMPORT_UNCACHED, R10_IMPORT_FLAGS) == 0x24200full);
    CHECK(b4s_kbase_import_flags(B4S_KBASE_IMPORT_LOCAL, R10_IMPORT_FLAGS) == 0x280full);
    CHECK(b4s_kbase_import_flags(B4S_KBASE_IMPORT_LOG, R10_IMPORT_FLAGS) == R10_IMPORT_FLAGS);
    CHECK(b4s_kbase_import_flags(B4S_KBASE_IMPORT_OFF, R10_IMPORT_FLAGS) == R10_IMPORT_FLAGS);

    CHECK(!strcmp(b4s_kbase_base_name("/data/user/0/x/files/gpu_driver/custom_r10_libvulkan_panfrost.so"),
                  "custom_r10_libvulkan_panfrost.so"));
    CHECK(!strcmp(b4s_kbase_base_name("libvulkan_panfrost.so"), "libvulkan_panfrost.so"));
}

typedef int (*driver_ioctl_fn)(int fd, unsigned long request, void *arg);

static void hook_tests(const char *driver_path) {
    void *driver = dlopen(driver_path, RTLD_NOW | RTLD_LOCAL);
    CHECK(driver != NULL);
    if (!driver) {
        printf("dlopen %s: %s\n", driver_path, dlerror());
        return;
    }
    driver_ioctl_fn drv = (driver_ioctl_fn)dlsym(driver, "x88_driver_ioctl");
    CHECK(drv != NULL);
    if (!drv) return;

    /* Not a Mali, or no custom driver: nothing is patched (and the install is still to come). */
    CHECK(b4s_kbase_import_hook_install_for(driver_path, 0x5143, "uncached") == 0);
    CHECK(b4s_kbase_import_hook_install_for(NULL, 0x13B5, "uncached") == 0);
    CHECK(b4s_kbase_import_hook_install_for("", 0x13B5, "uncached") == 0);

    /* Before the hook the driver's ioctl is libc's: /dev/null's answer, not the test kernel's. */
    union import_req r;
    memset(&r, 0, sizeof r);
    r.in.flags = R10_IMPORT_FLAGS;
    r.in.type = B4S_BASE_MEM_IMPORT_TYPE_UMM;
    kernel_calls = 0;
    CHECK(drv(-1, IMPORT_24, &r) == -1);
    CHECK(kernel_calls == 0);

    const unsigned patched = b4s_kbase_import_hook_install_for(driver_path, 0x13B5, "uncached");
    CHECK(patched == 1);
    CHECK(b4s_kbase_import_hook_install_for(driver_path, 0x13B5, "local") == patched); /* once only */

    /* A dma-buf import: v0.0.3's flags reach the kernel; the kernel's answer reaches the driver. */
    memset(&r, 0, sizeof r);
    r.in.flags = R10_IMPORT_FLAGS;
    r.in.type = B4S_BASE_MEM_IMPORT_TYPE_UMM;
    kernel_calls = 0;
    CHECK(drv(3, IMPORT_24, &r) == 0);
    CHECK(kernel_calls == 1);
    CHECK(kernel_last_flags == 0x24200full);
    CHECK(r.out.va_pages == 3240);
    CHECK(r.out.flags & B4S_BASE_MEM_UNCACHED_GPU);

    /* The 40-byte shape too. */
    uint8_t r40[40];
    memset(r40, 0, sizeof r40);
    uint64_t f = R10_IMPORT_FLAGS;
    uint32_t umm = B4S_BASE_MEM_IMPORT_TYPE_UMM;
    memcpy(r40, &f, 8);
    memcpy(r40 + 16, &umm, 4);
    CHECK(drv(3, IMPORT_40, r40) == 0);
    CHECK(kernel_last_flags == 0x24200full);

    /* Another import type (a user buffer, 3) and other ioctls pass unchanged. */
    memset(&r, 0, sizeof r);
    r.in.flags = R10_IMPORT_FLAGS;
    r.in.type = 3;
    CHECK(drv(3, IMPORT_24, &r) == 0);
    CHECK(kernel_last_flags == R10_IMPORT_FLAGS);
    uint64_t alloc[4] = {16, 16, 0, 0x284f};
    CHECK(drv(3, MEM_ALLOC, alloc) == 0);
    CHECK(kernel_last_request == MEM_ALLOC && kernel_last_arg == alloc && alloc[3] == 0x284f);

    /* A kernel that refuses the flags: the same import goes through with the driver's own, and from then on every
     * import keeps the driver's flags. */
    kernel_refuse_bits = B4S_BASE_MEM_UNCACHED_GPU;
    memset(&r, 0, sizeof r);
    r.in.flags = R10_IMPORT_FLAGS;
    r.in.type = B4S_BASE_MEM_IMPORT_TYPE_UMM;
    kernel_calls = 0;
    CHECK(drv(3, IMPORT_24, &r) == 0);
    CHECK(kernel_calls == 2);
    CHECK(kernel_last_flags == R10_IMPORT_FLAGS);
    CHECK(r.out.va_pages == 3240);
    kernel_refuse_bits = 0;
    memset(&r, 0, sizeof r);
    r.in.flags = R10_IMPORT_FLAGS;
    r.in.type = B4S_BASE_MEM_IMPORT_TYPE_UMM;
    CHECK(drv(3, IMPORT_24, &r) == 0);
    CHECK(kernel_last_flags == R10_IMPORT_FLAGS);

    b4s_kbase_import_hook_report();
}

int main(int argc, char **argv) {
    pure_tests();
    if (argc > 1) hook_tests(argv[1]);
    else {
        printf("FAIL: no stand-in driver given\n");
        ++failures;
    }
    printf("%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
