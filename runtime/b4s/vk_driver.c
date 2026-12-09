/* B4S: which Vulkan driver the renderer uses.
 *
 * B4S_VK_DRIVER=<path of a hwvulkan HAL module, e.g. a Turnip build> loads that driver directly
 * through its HAL entry (the HMI symbol, "vk0" device), as tools/vkprobe does. There is no
 * Android loader in between, so no WSI: this is for the adb shell test (B4S_HEADLESS=1).
 *
 * The app (built with B4S_ADRENOTOOLS): B4S_GPU_DRIVER=<the driver .so in the app's private
 * files> and B4S_GPU_HOOK_DIR=<the app's nativeLibraryDir, where the hook libraries are> load a
 * second copy of the system Vulkan loader through libadrenotools, its driver swapped for that
 * one; the loader's WSI (VK_KHR_android_surface, swapchains) works on top of it, as in the
 * sibling ports (U3Wii-Android aurora/lib/webgpu/custom_driver.cpp). B4S_GPU_TURBO=1 also asks
 * KGSL for the GPU's top clocks (an experiment; thermal limits still apply).
 *
 * Neither set: the renderer opens libvulkan.so itself (the phone's own driver). */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __ANDROID__
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#endif

#include "log.h"
void b4s_kbase_import_hook_report(void); /* kbase_import_hook.c */
#ifdef B4S_ADRENOTOOLS
#include <adrenotools/driver.h>
#endif

/* Minimal copies of <hardware/hardware.h> and <hardware/hwvulkan.h>; the NDK doesn't ship them. */
typedef struct hw_module_t hw_module_t;
typedef struct hw_device_t hw_device_t;
typedef struct {
    int (*open)(const hw_module_t *module, const char *id, hw_device_t **device);
} hw_module_methods_t;
struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    hw_module_methods_t *methods;
    void *dso;
    uint64_t reserved[32 - 7];
};
struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    hw_module_t *module;
    uint64_t reserved[12];
    int (*close)(hw_device_t *device);
};
typedef struct {
    hw_device_t common;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
} hwvulkan_device_t;

#ifdef B4S_ADRENOTOOLS
/* B4S: the app's driver through libadrenotools; NULL (the system driver is used) on failure. */
static PFN_vkGetInstanceProcAddr adrenotools_gipa(const char *driver, const char *hooks) {
    char dir[512], hook_dir[512], redirect[600];
    const char *slash = strrchr(driver, '/');
    if (!slash || (size_t)(slash - driver) + 2 > sizeof dir) {
        LOG_ERROR("vulkan", "B4S_GPU_DRIVER=%s is not an absolute path", driver);
        return NULL;
    }
    memcpy(dir, driver, (size_t)(slash - driver) + 1);
    dir[slash - driver + 1] = 0;
    snprintf(hook_dir, sizeof hook_dir, "%s%s", hooks, hooks[strlen(hooks) - 1] == '/' ? "" : "/");
    /* The driver's own files (its shader cache, config) go to a folder beside it. */
    snprintf(redirect, sizeof redirect, "%sredirect/", dir);
    mkdir(redirect, 0700);
    void *loader = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL,
                                              ADRENOTOOLS_DRIVER_CUSTOM | ADRENOTOOLS_DRIVER_FILE_REDIRECT, NULL,
                                              hook_dir, dir, slash + 1, redirect, NULL);
    PFN_vkGetInstanceProcAddr gipa = loader ? (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr") : NULL;
    if (!gipa) {
        LOG_ERROR("vulkan", "libadrenotools could not load %s (hooks in %s); the phone's own driver is used", driver, hook_dir);
        return NULL;
    }
    LOG_INFO("vulkan", "driver %s through libadrenotools (hooks %s)", driver, hook_dir);
    const char *turbo = getenv("B4S_GPU_TURBO");
    if (turbo && turbo[0] == '1') {
        adrenotools_set_turbo(true);
        LOG_INFO("vulkan", "B4S_GPU_TURBO=1: GPU turbo requested");
    }
    return gipa;
}
#endif

/* B4S, 2026-12-08 (docs/research/adreno6xx-hang-shaders-2026-12-08.md): the GPU as KGSL reports it, read before any
 * Vulkan driver is loaded. The Adreno 6xx testers (618, 642L, 650) lost the device every few minutes, at draws that
 * differ from run to run, on every Turnip build they tried. None of those builds has Mesa's later KGSL and a6xx
 * fixes: Turnip's workaround for the firmware's IB1 4 GiB rollover bug never reached the kernel until df911094d362
 * (2026-11-12, KGSL_MEMFLAGS_FORCE_32BIT was dropped by the 32-bit flags field), and the D32S8 stencil-toggle hang
 * quirk came on 2026-12-02 (15d4459ec6d6). The log line also says whether the kernel preempts (the rollover bug
 * needs a preemption inside a straddling IB1). */
#ifdef __ANDROID__
struct b4s_kgsl_devinfo { /* struct kgsl_devinfo of msm_kgsl.h */
    unsigned int device_id;
    unsigned int chip_id;
    unsigned int mmu_enabled;
    unsigned long gmem_gpubaseaddr;
    unsigned int gpu_id;
    size_t gmem_sizebytes;
};
struct b4s_kgsl_getproperty { /* struct kgsl_device_getproperty */
    unsigned int type;
    void *value;
    size_t sizebytes;
};
#define B4S_IOCTL_KGSL_DEVICE_GETPROPERTY _IOWR(0x09, 0x2, struct b4s_kgsl_getproperty)
#define B4S_KGSL_PROP_DEVICE_INFO 0x1

static void read_first_line(const char *path, char *out, size_t size) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(out, (int)size, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

/* KGSL's chip id (0xCCMMmmpp: core, major, minor, patch; an Adreno 650 is 0x06050002), 0 without KGSL.
 * B4S, 2026-12-08: probed once for every thread (the a6xx watch asks from the perf monitor's thread). */
static unsigned kgsl_chip;
static void kgsl_chip_probe(void) {
    const int fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return; /* not a KGSL phone (a Mali, or an Adreno on msm drm) */
    struct b4s_kgsl_devinfo info;
    memset(&info, 0, sizeof info);
    struct b4s_kgsl_getproperty prop = {B4S_KGSL_PROP_DEVICE_INFO, &info, sizeof info};
    unsigned chip = 0;
    if (ioctl(fd, B4S_IOCTL_KGSL_DEVICE_GETPROPERTY, &prop) == 0) chip = info.chip_id;
    close(fd);
    if (!chip) return;
    char model[64] = "", preemption[16] = "";
    read_first_line("/sys/class/kgsl/kgsl-3d0/gpu_model", model, sizeof model);
    read_first_line("/sys/class/kgsl/kgsl-3d0/preemption", preemption, sizeof preemption);
    LOG_INFO("vulkan", "KGSL: chip id 0x%08x, gpu id %u, GMEM %zu KiB, model %s, preemption %s", chip, info.gpu_id,
             info.gmem_sizebytes / 1024, model[0] ? model : "(unreadable)", preemption[0] ? preemption : "(unreadable)");
    kgsl_chip = chip;
}
static unsigned kgsl_chip_id(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, kgsl_chip_probe);
    return kgsl_chip;
}

/* B4S, 2026-12-08 (docs/research/a6xx-13min-2026-12-08.md): every KGSL allocation of this process, for the a6xx
 * watch (b4s/perf_android.c: every 60 s and at a device loss). KGSL keeps one list per process, whichever
 * descriptor asks (kgsl_process_private_new: by the group leader's pid), so this descriptor of our own sees Turnip's
 * buffers: the VkDeviceMemory blocks, its command streams and shaders (GPU read-only), and, with the a6xx driver
 * (Mesa aef7195d4f), the IB1 command streams it asks to keep under 4 GiB (KGSL_MEMFLAGS_FORCE_32BIT, the
 * workaround for the firmware's "IB crosses a 4 GiB line" preemption bug). IOCTL_KGSL_GPUOBJ_INFO by id: KGSL hands
 * out the lowest free id, so the ids stay dense; the walk stops after 4096 free ids in a row. The kernel (realme
 * RMX3363, msm-5.4 kgsl_iommu.c) places allocations first fit from the bottom: forced ones in 0x00180000..0xec000000,
 * the others in 0x40_0000_0000..0x80_0000_0000, the system driver's (KGSL_MEMFLAGS_USE_CPU_MAP) at the CPU's
 * address. Summary into `out`; with `list_crossing`, also the allocations that cross a 4 GiB line (at most 8).
 * Returns the number of allocations, -1 when KGSL cannot be asked. */
struct b4s_kgsl_gpuobj_info { /* struct kgsl_gpuobj_info */
    uint64_t gpuaddr;
    uint64_t flags;
    uint64_t size;
    uint64_t va_len;
    uint64_t va_addr;
    unsigned int id;
};
#define B4S_IOCTL_KGSL_GPUOBJ_INFO _IOWR(0x09, 0x47, struct b4s_kgsl_gpuobj_info)
#define B4S_KGSL_GPUREADONLY (1ull << 24)
#define B4S_KGSL_USE_CPU_MAP (1ull << 28)
#define B4S_KGSL_FORCE_32BIT (1ull << 32)

typedef struct {
    unsigned count;
    uint64_t bytes, low, high; /* lowest address, highest end */
} KgslClass;

static void kgsl_class_add(KgslClass *c, uint64_t addr, uint64_t size) {
    if (!c->count || addr < c->low) c->low = addr;
    if (!c->count || addr + size > c->high) c->high = addr + size;
    ++c->count;
    c->bytes += size;
}

int b4s_kgsl_census(char *out, size_t size, int list_crossing) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static int fd = -2;
    pthread_mutex_lock(&lock);
    if (fd == -2) fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        snprintf(out, size, "KGSL allocations n/a (/dev/kgsl-3d0: %s)", strerror(errno));
        pthread_mutex_unlock(&lock);
        return -1;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    KgslClass low32 = {0}, high64 = {0}, svm = {0}, readonly = {0};
    unsigned total = 0, forced = 0, crossing = 0, crossing_ro = 0, crossing_forced = 0, last_id = 0, err = 0;
    uint64_t bytes = 0, biggest = 0;
    char cross[8][96];
    unsigned listed = 0;
    for (unsigned id = 1, misses = 0; id < (1u << 18) && misses < 4096; ++id) {
        struct b4s_kgsl_gpuobj_info info;
        memset(&info, 0, sizeof info);
        info.id = id;
        if (ioctl(fd, B4S_IOCTL_KGSL_GPUOBJ_INFO, &info) != 0) {
            if (errno != EINVAL && errno != ENOENT) {
                err = (unsigned)errno;
                break;
            }
            ++misses;
            continue;
        }
        misses = 0;
        last_id = id;
        const uint64_t a = info.gpuaddr, s = info.size ? info.size : info.va_len;
        ++total;
        bytes += s;
        if (s > biggest) biggest = s;
        if (info.flags & B4S_KGSL_USE_CPU_MAP) kgsl_class_add(&svm, a, s);
        else if (a + s <= (1ull << 32)) kgsl_class_add(&low32, a, s);
        else kgsl_class_add(&high64, a, s);
        if (info.flags & B4S_KGSL_GPUREADONLY) kgsl_class_add(&readonly, a, s);
        if (info.flags & B4S_KGSL_FORCE_32BIT) ++forced;
        if (s && (a >> 32) != ((a + s - 1) >> 32)) {
            ++crossing;
            crossing_ro += (info.flags & B4S_KGSL_GPUREADONLY) != 0;
            crossing_forced += (info.flags & B4S_KGSL_FORCE_32BIT) != 0;
            if (list_crossing && listed < 8)
                snprintf(cross[listed++], sizeof cross[0], "id %u at 0x%llx, %llu KiB, flags 0x%llx", id,
                         (unsigned long long)a, (unsigned long long)(s >> 10), (unsigned long long)info.flags);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    const double ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    pthread_mutex_unlock(&lock);
    if (err && !total) {
        snprintf(out, size, "KGSL allocations n/a (IOCTL_KGSL_GPUOBJ_INFO: %s)", strerror((int)err));
        return -1;
    }
    int n = snprintf(out, size,
                     "KGSL allocations %u, %llu MiB (ids to %u, %.1f ms; largest %llu MiB): 64-bit %u, %llu MiB at "
                     "0x%llx-0x%llx; under 4 GiB %u, %llu MiB at 0x%llx-0x%llx (%u forced under 4 GiB); at the CPU's "
                     "address %u, %llu MiB; GPU read-only (command streams, shaders) %u, %llu MiB at 0x%llx-0x%llx; "
                     "across a 4 GiB line %u (read-only %u, forced %u)%s",
                     total, (unsigned long long)(bytes >> 20), last_id, ms, (unsigned long long)(biggest >> 20),
                     high64.count, (unsigned long long)(high64.bytes >> 20), (unsigned long long)high64.low,
                     (unsigned long long)high64.high, low32.count, (unsigned long long)(low32.bytes >> 20),
                     (unsigned long long)low32.low, (unsigned long long)low32.high, forced, svm.count,
                     (unsigned long long)(svm.bytes >> 20), readonly.count, (unsigned long long)(readonly.bytes >> 20),
                     (unsigned long long)readonly.low, (unsigned long long)readonly.high, crossing, crossing_ro,
                     crossing_forced, err ? " (the walk stopped on an error)" : "");
    for (unsigned i = 0; i < listed && n > 0 && (size_t)n < size; ++i)
        n += snprintf(out + n, size - (size_t)n, "%s%s", i ? "; " : ": ", cross[i]);
    return (int)total;
}
#else
static unsigned kgsl_chip_id(void) { return 0; }
int b4s_kgsl_census(char *out, size_t size, int list_crossing) {
    (void)list_crossing;
    snprintf(out, size, "KGSL allocations n/a (no KGSL)");
    return -1;
}
#endif

/* B4S, 2026-12-08: the chip id for the rest of the runtime (the a6xx watch and governor, b4s/perf_android.c; the
 * driver messages, vk_platform.cpp). */
unsigned b4s_kgsl_chip(void) { return kgsl_chip_id(); }

#ifdef B4S_ADRENOTOOLS
static int copy_file(const char *src, const char *dst) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.part", dst);
    FILE *in = fopen(src, "rb"), *out = in ? fopen(tmp, "wb") : NULL;
    int ok = in && out;
    static char buf[1 << 16];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = 0;
    if (ok) ok = rename(tmp, dst) == 0;
    if (!ok) remove(tmp);
    return ok;
}

/* B4S, 2026-12-08: B4S_A6XX_DRIVER=auto|bundled|on. With the bundled Turnip chosen, an Adreno 6xx (KGSL chip id
 * 0x06xxxxxx) loads the APK's libvulkan_freedreno_a6xx.so instead: Vauzi v4.8 regular (Mesa aef7195d4f of
 * 2026-12-05, upstream plus one gralloc patch, the same maker as the bundled v4.6), which has the fixes above.
 * auto (default): on an Adreno 6xx only; bundled: never; on: on any GPU (to check that build on another phone).
 * A driver the player picked is left alone. The APK carries it in lib/ (nativeLibraryDir); it is copied beside the
 * bundled one, where the other drivers load from, and gets its own redirect (driver cache) folder there. */
static const char *a6xx_driver(const char *app_driver, const char *hooks, char *out, size_t size) {
    const char *mode = getenv("B4S_A6XX_DRIVER");
    if (!mode || !*mode) mode = "auto";
    if (!strcmp(mode, "bundled") || !strcmp(mode, "off")) return app_driver;
    const char *slash = strrchr(app_driver, '/');
    if (!slash || strcmp(slash + 1, "libvulkan_freedreno.so") != 0) return app_driver; /* the player's own driver */
    const unsigned chip = kgsl_chip_id();
    if (strcmp(mode, "on") != 0 && chip >> 24 != 6) return app_driver;
    char src[512];
    snprintf(src, sizeof src, "%s%slibvulkan_freedreno_a6xx.so", hooks, hooks[strlen(hooks) - 1] == '/' ? "" : "/");
    struct stat src_st, dst_st;
    if (stat(src, &src_st) != 0) {
        LOG_INFO("vulkan", "KGSL chip id 0x%08x: this APK carries no a6xx Turnip (%s), the bundled one is used", chip, src);
        return app_driver;
    }
    char dir[512];
    snprintf(dir, sizeof dir, "%.*sa6xx/", (int)(slash - app_driver + 1), app_driver);
    mkdir(dir, 0700);
    snprintf(out, size, "%slibvulkan_freedreno.so", dir);
    if ((stat(out, &dst_st) != 0 || dst_st.st_size != src_st.st_size || dst_st.st_mtime < src_st.st_mtime) &&
        !copy_file(src, out)) {
        LOG_ERROR("vulkan", "could not copy %s to %s; the bundled Turnip is used", src, out);
        return app_driver;
    }
    LOG_INFO("vulkan", "KGSL chip id 0x%08x: the APK's a6xx Turnip (%s) instead of the bundled one "
             "(B4S_A6XX_DRIVER=%s; =bundled keeps the bundled one)", chip, src, mode);
    return out;
}
#endif

/* B4S, 2026-12-08: the driver's own messages at a device loss, into the game log. Turnip says why through mesa_log
 * to logcat (a failed submit, or a KGSL timestamp wait failing with EDEADLK when the kernel invalidated the context
 * after a fault or a hang); the tester logs never had them. The last of this process's logcat lines that are not the
 * runtime's own (tag B4S/...). Called once, from the device-lost report (vk_breadcrumbs.cpp). */
void b4s_vulkan_driver_log(void) {
#ifdef __ANDROID__
    char cmd[96];
    snprintf(cmd, sizeof cmd, "logcat -d -v time -t 600 --pid=%d 2>/dev/null", (int)getpid());
    FILE *p = popen(cmd, "r");
    if (!p) return;
    enum { Keep = 40 };
    static char lines[Keep][320];
    char line[320];
    unsigned count = 0;
    while (fgets(line, sizeof line, p)) {
        if (strstr(line, "/B4S")) continue;
        memcpy(lines[count % Keep], line, sizeof line);
        ++count;
    }
    pclose(p);
    printf("Driver log at the device loss (this process's last logcat lines, the runtime's own left out):\n");
    for (unsigned i = count > Keep ? count - Keep : 0; i < count; ++i) {
        const char *l = lines[i % Keep];
        printf("  %s%s", l, l[strlen(l) - 1] == '\n' ? "" : "\n");
    }
    if (!count) printf("  (none)\n");
    fflush(stdout);
    /* B4S, 2026-12-09: whether B4S_KBASE_IMPORT changed the driver's dma-buf imports (kbase_import_hook.c). */
    b4s_kbase_import_hook_report();
#endif
}

PFN_vkGetInstanceProcAddr b4s_vulkan_get_instance_proc_addr(void) {
    static PFN_vkGetInstanceProcAddr gipa;
    static int tried;
    if (tried) return gipa;
    tried = 1;
    kgsl_chip_id(); /* B4S, 2026-12-08: the KGSL line in the log, whichever driver loads */
#ifdef B4S_ADRENOTOOLS
    const char *app_driver = getenv("B4S_GPU_DRIVER"), *hooks = getenv("B4S_GPU_HOOK_DIR");
    if (app_driver && *app_driver && hooks && *hooks) {
        static char a6xx[512];
        return gipa = adrenotools_gipa(a6xx_driver(app_driver, hooks, a6xx, sizeof a6xx), hooks);
    }
#endif
    const char *path = getenv("B4S_VK_DRIVER");
    if (!path || !*path) return NULL;
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        LOG_ERROR("vulkan", "dlopen %s failed: %s", path, dlerror());
        return NULL;
    }
    hw_module_t *hmi = (hw_module_t *)dlsym(lib, "HMI");
    if (!hmi || !hmi->methods || !hmi->methods->open) {
        LOG_ERROR("vulkan", "%s: no usable HMI symbol, not a hwvulkan HAL module", path);
        return NULL;
    }
    hw_device_t *dev = NULL;
    const int rc = hmi->methods->open(hmi, "vk0", &dev);
    if (rc != 0 || !dev) {
        LOG_ERROR("vulkan", "%s: HAL open(vk0) failed: %d", path, rc);
        return NULL;
    }
    gipa = ((hwvulkan_device_t *)dev)->GetInstanceProcAddr;
    LOG_INFO("vulkan", "driver %s (HAL \"%s\" by %s), no WSI", path, hmi->name ? hmi->name : "?",
             hmi->author ? hmi->author : "?");
    return gipa;
}
