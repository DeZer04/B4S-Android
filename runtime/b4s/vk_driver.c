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

#include "log.h"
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

PFN_vkGetInstanceProcAddr b4s_vulkan_get_instance_proc_addr(void) {
    static PFN_vkGetInstanceProcAddr gipa;
    static int tried;
    if (tried) return gipa;
    tried = 1;
#ifdef B4S_ADRENOTOOLS
    const char *app_driver = getenv("B4S_GPU_DRIVER"), *hooks = getenv("B4S_GPU_HOOK_DIR");
    if (app_driver && *app_driver && hooks && *hooks) return gipa = adrenotools_gipa(app_driver, hooks);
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
