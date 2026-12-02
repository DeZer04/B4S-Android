// vkprobe: B4S-Android Phase 0 driver check.
// Answers one question: can this Vulkan driver run the shadPS4-based renderer?
// That renderer needs Vulkan 1.3, dynamic rendering and the device extensions
// listed in vk_instance.cpp:281-298 of the PC port.
//
// Usage (from adb shell):
//   vkprobe system               stock driver through /system libvulkan.so
//   vkprobe <path/to/driver.so>  a hwvulkan HAL module such as a Turnip build

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// Minimal copies of <hardware/hardware.h> and <hardware/hwvulkan.h>; the NDK doesn't ship them.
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

static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkCreateInstance create_instance;
static int hal_mode; // driver loaded directly, without the Android loader

#define LOAD(inst, fn) PFN_##fn fn = (PFN_##fn)gipa(inst, #fn)
#define YN(b) ((b) ? "YES" : "no ")

static int load_driver(const char *arg) {
    if (strcmp(arg, "system") == 0) {
        void *lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            printf("dlopen libvulkan.so failed: %s\n", dlerror());
            return 0;
        }
        gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
        if (gipa) create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
        printf("driver: system loader (libvulkan.so)\n");
        return gipa && create_instance;
    }
    void *lib = dlopen(arg, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        printf("dlopen %s failed: %s\n", arg, dlerror());
        return 0;
    }
    hw_module_t *hmi = (hw_module_t *)dlsym(lib, "HMI");
    if (!hmi || !hmi->methods || !hmi->methods->open) {
        printf("no usable HMI symbol: not a hwvulkan HAL module\n");
        return 0;
    }
    hw_device_t *dev = NULL;
    int rc = hmi->methods->open(hmi, "vk0", &dev);
    if (rc != 0 || !dev) {
        printf("HAL open(vk0) failed: %d\n", rc);
        return 0;
    }
    hwvulkan_device_t *vk = (hwvulkan_device_t *)dev;
    hal_mode = 1;
    gipa = vk->GetInstanceProcAddr;
    create_instance = vk->CreateInstance;
    printf("driver: %s (HAL \"%s\" by %s)\n", arg, hmi->name ? hmi->name : "?",
           hmi->author ? hmi->author : "?");
    return gipa && create_instance;
}

static VkExtensionProperties *exts;
static uint32_t n_exts;

static int has_ext(const char *name) {
    for (uint32_t i = 0; i < n_exts; i++)
        if (strcmp(exts[i].extensionName, name) == 0) return 1;
    return 0;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

#define VER(v) VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v)

static uint32_t find_memory(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

/* The PC renderer's buffer cache: sparse-residency buffer arenas of 1-4 GiB with device
 * addresses. Creates one of `size` bytes, binds 1 MiB of memory in its middle, fills that
 * on the GPU and reads it back. Returns 1 on success. */
static int sparse_test(VkInstance inst, VkPhysicalDevice pd, const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize size) {
    LOAD(inst, vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(inst, vkCreateDevice);
    uint32_t n_qf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n_qf, NULL);
    VkQueueFamilyProperties qfs[16];
    if (n_qf > 16) n_qf = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n_qf, qfs);
    uint32_t qf = UINT32_MAX;
    for (uint32_t i = 0; i < n_qf && qf == UINT32_MAX; i++)
        if ((qfs[i].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) && (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) qf = i;
    if (qf == UINT32_MAX) {
        printf("  [sparse %4llu MiB] no graphics queue with sparse binding\n", (unsigned long long)(size >> 20));
        return 0;
    }
    VkPhysicalDeviceVulkan12Features e12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .bufferDeviceAddress = VK_TRUE};
    VkPhysicalDeviceFeatures2 ef = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &e12};
    ef.features.sparseBinding = VK_TRUE;
    ef.features.sparseResidencyBuffer = VK_TRUE;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1,
                                   .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &ef, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    VkDevice dev;
    VkResult r = vkCreateDevice(pd, &dci, NULL, &dev);
    if (r != VK_SUCCESS) {
        printf("  [sparse %4llu MiB] vkCreateDevice with sparse features failed (%d)\n", (unsigned long long)(size >> 20), r);
        return 0;
    }
    LOAD(inst, vkGetDeviceQueue); LOAD(inst, vkCreateBuffer); LOAD(inst, vkGetBufferMemoryRequirements);
    LOAD(inst, vkAllocateMemory); LOAD(inst, vkBindBufferMemory); LOAD(inst, vkMapMemory); LOAD(inst, vkQueueBindSparse);
    LOAD(inst, vkCreateFence); LOAD(inst, vkWaitForFences); LOAD(inst, vkResetFences); LOAD(inst, vkCreateCommandPool);
    LOAD(inst, vkAllocateCommandBuffers); LOAD(inst, vkBeginCommandBuffer); LOAD(inst, vkCmdFillBuffer);
    LOAD(inst, vkCmdPipelineBarrier); LOAD(inst, vkCmdCopyBuffer); LOAD(inst, vkEndCommandBuffer); LOAD(inst, vkQueueSubmit);
    LOAD(inst, vkGetBufferDeviceAddress); LOAD(inst, vkDestroyDevice);
    VkQueue q;
    vkGetDeviceQueue(dev, qf, 0, &q);
    int ok = 0;
    const char *stage = "create sparse buffer";
    VkBufferCreateInfo sbci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                               .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    VkBuffer sparse;
    if ((r = vkCreateBuffer(dev, &sbci, NULL, &sparse)) != VK_SUCCESS) goto out;
    VkMemoryRequirements sreq;
    vkGetBufferMemoryRequirements(dev, sparse, &sreq);
    const VkDeviceSize chunk = ((1u << 20) + sreq.alignment - 1) / sreq.alignment * sreq.alignment;
    const VkDeviceSize where = (size / 2) / sreq.alignment * sreq.alignment;
    stage = "allocate device memory";
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = chunk,
                                .memoryTypeIndex = find_memory(mp, sreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkDeviceMemory mem;
    if (mai.memoryTypeIndex == UINT32_MAX || (r = vkAllocateMemory(dev, &mai, NULL, &mem)) != VK_SUCCESS) goto out;
    stage = "vkQueueBindSparse";
    VkSparseMemoryBind bind = {.resourceOffset = where, .size = chunk, .memory = mem, .memoryOffset = 0};
    VkSparseBufferMemoryBindInfo bbi = {.buffer = sparse, .bindCount = 1, .pBinds = &bind};
    VkBindSparseInfo bsi = {.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, .bufferBindCount = 1, .pBufferBinds = &bbi};
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    vkCreateFence(dev, &fci, NULL, &fence);
    if ((r = vkQueueBindSparse(q, 1, &bsi, fence)) != VK_SUCCESS) goto out;
    if ((r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull)) != VK_SUCCESS) goto out;
    vkResetFences(dev, 1, &fence);

    stage = "readback buffer";
    VkBufferCreateInfo rbci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = chunk, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer readback;
    if ((r = vkCreateBuffer(dev, &rbci, NULL, &readback)) != VK_SUCCESS) goto out;
    VkMemoryRequirements rreq;
    vkGetBufferMemoryRequirements(dev, readback, &rreq);
    VkMemoryAllocateInfo rmai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rreq.size,
                                 .memoryTypeIndex = find_memory(mp, rreq.memoryTypeBits,
                                                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory rmem;
    if (rmai.memoryTypeIndex == UINT32_MAX || (r = vkAllocateMemory(dev, &rmai, NULL, &rmem)) != VK_SUCCESS) goto out;
    vkBindBufferMemory(dev, readback, rmem, 0);
    uint32_t *p = NULL;
    vkMapMemory(dev, rmem, 0, chunk, 0, (void **)&p);
    memset(p, 0, chunk);

    stage = "GPU fill + copy";
    VkCommandPoolCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf};
    VkCommandPool pool;
    vkCreateCommandPool(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    vkAllocateCommandBuffers(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &cbbi);
    vkCmdFillBuffer(cb, sparse, where, chunk, 0x5A5AB45Au);
    VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    VkBufferCopy copy = {.srcOffset = where, .dstOffset = 0, .size = chunk};
    vkCmdCopyBuffer(cb, sparse, readback, 1, &copy);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    if ((r = vkQueueSubmit(q, 1, &si, fence)) != VK_SUCCESS) goto out;
    if ((r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull)) != VK_SUCCESS) goto out;
    uint32_t bad = 0;
    for (VkDeviceSize i = 0; i < chunk / 4; i++) bad += p[i] != 0x5A5AB45Au;
    VkBufferDeviceAddressInfo bdai = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = sparse};
    const VkDeviceAddress va = vkGetBufferDeviceAddress(dev, &bdai);
    ok = bad == 0 && va != 0;
    printf("  [sparse %4llu MiB] %s: page %llu KiB, 1 MiB bound at +%llu MiB, %u bad words, device address 0x%llx\n",
           (unsigned long long)(size >> 20), ok ? "PASS" : "FAIL", (unsigned long long)(sreq.alignment >> 10),
           (unsigned long long)(where >> 20), bad, (unsigned long long)va);
    vkDestroyDevice(dev, NULL);
    return ok;
out:
    printf("  [sparse %4llu MiB] FAIL at %s (%d)\n", (unsigned long long)(size >> 20), stage, r);
    vkDestroyDevice(dev, NULL);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s system|<driver.so>\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!load_driver(argv[1])) return 1;

    uint32_t inst_ver = VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion eiv =
        (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    if (eiv) eiv(&inst_ver);
    printf("instance version: %u.%u.%u\n", VER(inst_ver));

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "B4S vkprobe",
        .apiVersion = inst_ver >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : inst_ver,
    };
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    VkResult r = create_instance(&ici, NULL, &inst);
    if (r != VK_SUCCESS) {
        printf("vkCreateInstance failed: %d\n", r);
        return 1;
    }

    LOAD(inst, vkEnumeratePhysicalDevices);
    LOAD(inst, vkGetPhysicalDeviceProperties);
    LOAD(inst, vkGetPhysicalDeviceProperties2);
    LOAD(inst, vkGetPhysicalDeviceFeatures2);
    LOAD(inst, vkGetPhysicalDeviceMemoryProperties);
    LOAD(inst, vkGetPhysicalDeviceFormatProperties);
    LOAD(inst, vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(inst, vkEnumerateDeviceExtensionProperties);
    LOAD(inst, vkCreateDevice);

    uint32_t n_pd = 0;
    vkEnumeratePhysicalDevices(inst, &n_pd, NULL);
    if (n_pd == 0) {
        printf("no physical devices\n");
        return 1;
    }
    VkPhysicalDevice pds[4];
    if (n_pd > 4) n_pd = 4;
    vkEnumeratePhysicalDevices(inst, &n_pd, pds);
    VkPhysicalDevice pd = pds[0];

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    uint32_t api = props.apiVersion;
    printf("device: %s\n", props.deviceName);
    printf("device api version: %u.%u.%u\n", VER(api));
    printf("driverVersion raw: 0x%08x\n", props.driverVersion);
    if (api >= VK_API_VERSION_1_2 && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        printf("driver name: %s | %s | conformance %u.%u.%u.%u\n", drv.driverName, drv.driverInfo,
               drv.conformanceVersion.major, drv.conformanceVersion.minor,
               drv.conformanceVersion.subminor, drv.conformanceVersion.patch);
    }

    vkEnumerateDeviceExtensionProperties(pd, NULL, &n_exts, NULL);
    exts = calloc(n_exts ? n_exts : 1, sizeof *exts);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n_exts, exts);
    printf("device extensions: %u\n", n_exts);

    // Hard requirements of the PC port's renderer (vk_instance.cpp:281-298).
    // On Android the platform loader implements VK_KHR_swapchain on top of the
    // driver's VK_ANDROID_native_buffer, so a HAL driver only has to expose that.
    int has_native_buffer = has_ext("VK_ANDROID_native_buffer");
    int has_swapchain = has_ext("VK_KHR_swapchain") || (hal_mode && has_native_buffer);
    int has_push = has_ext("VK_KHR_push_descriptor");
    int has_div_ext = has_ext("VK_EXT_vertex_attribute_divisor");
    int has_div = has_div_ext || has_ext("VK_KHR_vertex_attribute_divisor");
    int has_rob_ext = has_ext("VK_EXT_robustness2");
    int has_rob = has_rob_ext || has_ext("VK_KHR_robustness2");
    printf("\n[required extensions]\n");
    printf("  %s VK_KHR_swapchain%s\n", YN(has_swapchain),
           hal_mode ? (has_native_buffer ? " (via loader + VK_ANDROID_native_buffer)" : " (driver lacks VK_ANDROID_native_buffer)") : "");
    printf("  %s VK_KHR_push_descriptor\n", YN(has_push));
    printf("  %s VK_EXT/KHR_vertex_attribute_divisor\n", YN(has_div));
    printf("  %s VK_EXT/KHR_robustness2\n", YN(has_rob));

    static const char *optional[] = {
        "VK_KHR_maintenance5", "VK_KHR_maintenance8", "VK_EXT_extended_dynamic_state3",
        "VK_EXT_vertex_input_dynamic_state", "VK_EXT_custom_border_color", "VK_EXT_depth_clip_control",
        "VK_EXT_depth_clip_enable", "VK_EXT_depth_range_unrestricted",
        "VK_EXT_primitive_topology_list_restart", "VK_EXT_provoking_vertex",
        "VK_KHR_fragment_shader_barycentric", "VK_EXT_shader_stencil_export",
        "VK_EXT_shader_atomic_float", "VK_EXT_shader_atomic_float2",
        "VK_KHR_workgroup_memory_explicit_layout", "VK_EXT_image_2d_view_of_3d",
        "VK_EXT_image_view_min_lod", "VK_EXT_memory_budget", "VK_KHR_external_memory_fd",
        "VK_KHR_compute_shader_derivatives", "VK_KHR_shader_clock",
        "VK_EXT_attachment_feedback_loop_layout", "VK_EXT_attachment_feedback_loop_dynamic_state",
    };
    int n_opt = 0;
    printf("[optional extensions]\n");
    for (size_t i = 0; i < sizeof optional / sizeof *optional; i++) {
        int ok = has_ext(optional[i]);
        n_opt += ok;
        printf("  %s %s\n", YN(ok), optional[i]);
    }
    printf("  -> %d of %zu optional extensions\n", n_opt, sizeof optional / sizeof *optional);

    // Features. Only chain structs the device version or its extensions allow.
    VkPhysicalDeviceRobustness2FeaturesEXT rob = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    void **tail = &f2.pNext;
#define CHAIN(s) do { *tail = &(s); tail = &(s).pNext; } while (0)
    if (has_rob_ext) CHAIN(rob);
    if (has_div) CHAIN(div); /* the KHR features struct has the EXT's sType */
    if (api >= VK_API_VERSION_1_2) CHAIN(f12);
    if (api >= VK_API_VERSION_1_3) CHAIN(f13);
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    VkPhysicalDeviceFeatures *f = &f2.features;

    printf("[features]\n");
    printf("  %s dynamicRendering (1.3)     %s synchronization2 (1.3)   %s maintenance4 (1.3)\n",
           YN(f13.dynamicRendering), YN(f13.synchronization2), YN(f13.maintenance4));
    printf("  %s nullDescriptor             %s robustBufferAccess2      %s robustImageAccess2\n",
           YN(rob.nullDescriptor), YN(rob.robustBufferAccess2), YN(rob.robustImageAccess2));
    printf("  %s vertexAttributeInstanceRateDivisor   %s ...ZeroDivisor\n",
           YN(div.vertexAttributeInstanceRateDivisor), YN(div.vertexAttributeInstanceRateZeroDivisor));
    printf("  %s timelineSemaphore          %s descriptorIndexing       %s bufferDeviceAddress\n",
           YN(f12.timelineSemaphore), YN(f12.descriptorIndexing), YN(f12.bufferDeviceAddress));
    printf("  %s shaderFloat16              %s scalarBlockLayout        %s vulkanMemoryModel\n",
           YN(f12.shaderFloat16), YN(f12.scalarBlockLayout), YN(f12.vulkanMemoryModel));
    printf("  %s geometryShader             %s tessellationShader       %s logicOp\n",
           YN(f->geometryShader), YN(f->tessellationShader), YN(f->logicOp));
    printf("  %s depthBounds                %s shaderFloat64            %s multiViewport\n",
           YN(f->depthBounds), YN(f->shaderFloat64), YN(f->multiViewport));
    /* The PC renderer's buffer cache uses sparse buffer arenas with device addresses. */
    printf("  %s sparseBinding              %s sparseResidencyBuffer    %s sparseResidencyAliased\n",
           YN(f->sparseBinding), YN(f->sparseResidencyBuffer), YN(f->sparseResidencyAliased));
    printf("  %s sparseResidencyImage2D     %s shaderInt64              %s shaderInt16\n",
           YN(f->sparseResidencyImage2D), YN(f->shaderInt64), YN(f->shaderInt16));
    printf("  limits: maxStorageBufferRange %u MiB, sparseAddressSpaceSize %llu MiB, maxMemoryAllocationCount %u\n",
           props.limits.maxStorageBufferRange >> 20, (unsigned long long)(props.limits.sparseAddressSpaceSize >> 20),
           props.limits.maxMemoryAllocationCount);
    if (api >= VK_API_VERSION_1_3 && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceMaintenance4Properties m4 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &m4};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        printf("  limits: maxBufferSize %llu MiB\n", (unsigned long long)(m4.maxBufferSize >> 20));
    }

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    printf("[memory heaps]\n");
    for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
        printf("  heap %u: %.0f MiB%s\n", i, mp.memoryHeaps[i].size / 1048576.0,
               (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ? " device-local" : "");

    /* What a renderer without the hard requirements (a Mali stock driver) would fall back on. */
    printf("[fallbacks]\n");
    printf("  ext names: %s EXT_vertex_attribute_divisor  %s KHR_vertex_attribute_divisor  %s EXT_robustness2  %s KHR_robustness2\n",
           YN(has_div_ext), YN(has_ext("VK_KHR_vertex_attribute_divisor")), YN(has_rob_ext),
           YN(has_ext("VK_KHR_robustness2")));
    printf("  %s robustBufferAccess (1.0)   %s robustImageAccess (1.3)  %s depthClamp  %s fillModeNonSolid  %s independentBlend\n",
           YN(f->robustBufferAccess), YN(f13.robustImageAccess), YN(f->depthClamp), YN(f->fillModeNonSolid),
           YN(f->independentBlend));
    printf("  %s dualSrcBlend  %s shaderClipDistance  %s shaderCullDistance  %s imageCubeArray  %s textureCompressionBC  %s textureCompressionASTC_LDR\n",
           YN(f->dualSrcBlend), YN(f->shaderClipDistance), YN(f->shaderCullDistance), YN(f->imageCubeArray),
           YN(f->textureCompressionBC), YN(f->textureCompressionASTC_LDR));
    printf("  %s shaderStorageImageWriteWithoutFormat  %s ...ReadWithoutFormat  %s vertexPipelineStoresAndAtomics  %s fragmentStoresAndAtomics\n",
           YN(f->shaderStorageImageWriteWithoutFormat), YN(f->shaderStorageImageReadWithoutFormat),
           YN(f->vertexPipelineStoresAndAtomics), YN(f->fragmentStoresAndAtomics));
    const VkPhysicalDeviceLimits *l = &props.limits;
    printf("  limits: viewports %u, bound sets %u, per-stage resources %u, per-stage storage buffers %u, uniform buffers %u, sampled images %u, samplers %u, storage images %u\n",
           l->maxViewports, l->maxBoundDescriptorSets, l->maxPerStageResources, l->maxPerStageDescriptorStorageBuffers,
           l->maxPerStageDescriptorUniformBuffers, l->maxPerStageDescriptorSampledImages, l->maxPerStageDescriptorSamplers,
           l->maxPerStageDescriptorStorageImages);
    printf("  limits: vertex bindings %u, attributes %u, color attachments %u, uniform range %u KiB, texel elements %u M, image 2D %u, shared memory %u KiB\n",
           l->maxVertexInputBindings, l->maxVertexInputAttributes, l->maxColorAttachments, l->maxUniformBufferRange >> 10,
           l->maxTexelBufferElements >> 20, l->maxImageDimension2D, l->maxComputeSharedMemorySize >> 10);
    printf("  limits: storage offset align %llu, uniform offset align %llu, texel offset align %llu, sampler allocations %u, geometry output vertices %u\n",
           (unsigned long long)l->minStorageBufferOffsetAlignment, (unsigned long long)l->minUniformBufferOffsetAlignment,
           (unsigned long long)l->minTexelBufferOffsetAlignment, l->maxSamplerAllocationCount, l->maxGeometryOutputVertices);
    if (has_push && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDevicePushDescriptorPropertiesKHR pdp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
        VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, .pNext = &pdp};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        printf("  limits: push descriptors %u, subgroup size %u (ops 0x%x, stages 0x%x)\n", pdp.maxPushDescriptors,
               sg.subgroupSize, sg.supportedOperations, sg.supportedStages);
    }
    {
        static const struct { VkFormat f; const char *name; } fmts[] = {
            {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, "BC1"}, {VK_FORMAT_BC2_UNORM_BLOCK, "BC2"},
            {VK_FORMAT_BC3_UNORM_BLOCK, "BC3"}, {VK_FORMAT_BC4_UNORM_BLOCK, "BC4"},
            {VK_FORMAT_BC5_UNORM_BLOCK, "BC5"}, {VK_FORMAT_BC6H_UFLOAT_BLOCK, "BC6H"},
            {VK_FORMAT_BC7_UNORM_BLOCK, "BC7"}, {VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, "ETC2"},
            {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, "ASTC4x4"}, {VK_FORMAT_D32_SFLOAT_S8_UINT, "D32S8"},
            {VK_FORMAT_D24_UNORM_S8_UINT, "D24S8"}, {VK_FORMAT_R32G32B32_SFLOAT, "RGB32F(vertex)"},
        };
        printf("  formats (sampled image optimal / vertex buffer):");
        for (size_t i = 0; i < sizeof fmts / sizeof *fmts; i++) {
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(pd, fmts[i].f, &fp);
            printf(" %s=%s/%s", fmts[i].name,
                   (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ? "y" : "n",
                   (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? "y" : "n");
        }
        printf("\n");
    }
    printf("[memory types]\n");
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        const VkMemoryPropertyFlags fl = mp.memoryTypes[i].propertyFlags;
        printf("  type %u: heap %u%s%s%s%s%s\n", i, mp.memoryTypes[i].heapIndex,
               (fl & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? " device-local" : "",
               (fl & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? " host-visible" : "",
               (fl & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? " coherent" : "",
               (fl & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? " cached" : "",
               (fl & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) ? " lazy" : "");
    }
    printf("[all device extensions]\n");
    for (uint32_t i = 0; i < n_exts; i++) printf("  %s\n", exts[i].extensionName);

    // Create a device with the renderer's hard requirements enabled.
    uint32_t n_qf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n_qf, NULL);
    VkQueueFamilyProperties qfs[16];
    if (n_qf > 16) n_qf = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n_qf, qfs);
    uint32_t qf = UINT32_MAX;
    for (uint32_t i = 0; i < n_qf; i++)
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
            qf = i;
            break;
        }
    if (qf == UINT32_MAX) {
        printf("no graphics+compute queue family\n");
        return 1;
    }

    const char *dev_exts[4];
    uint32_t n_dev_exts = 0;
    if (has_ext("VK_KHR_swapchain")) dev_exts[n_dev_exts++] = "VK_KHR_swapchain";
    if (has_push) dev_exts[n_dev_exts++] = "VK_KHR_push_descriptor";
    if (has_div_ext) dev_exts[n_dev_exts++] = "VK_EXT_vertex_attribute_divisor";
    if (has_rob_ext) dev_exts[n_dev_exts++] = "VK_EXT_robustness2";

    VkPhysicalDeviceRobustness2FeaturesEXT e_rob = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
        .robustBufferAccess2 = rob.robustBufferAccess2,
        .robustImageAccess2 = rob.robustImageAccess2,
        .nullDescriptor = rob.nullDescriptor,
    };
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT e_div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
        .vertexAttributeInstanceRateDivisor = div.vertexAttributeInstanceRateDivisor,
    };
    VkPhysicalDeviceVulkan13Features e13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = f13.dynamicRendering,
        .synchronization2 = f13.synchronization2,
        .maintenance4 = f13.maintenance4,
    };
    VkPhysicalDeviceFeatures2 e2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    // robustBufferAccess2 requires the core robustBufferAccess feature.
    e2.features.robustBufferAccess = e_rob.robustBufferAccess2 ? VK_TRUE : VK_FALSE;
    tail = &e2.pNext;
    if (has_rob_ext) CHAIN(e_rob);
    if (has_div_ext) CHAIN(e_div);
    if (api >= VK_API_VERSION_1_3) CHAIN(e13);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1,
        .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &e2,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qci,
        .enabledExtensionCount = n_dev_exts,
        .ppEnabledExtensionNames = dev_exts,
    };
    VkDevice dev;
    r = vkCreateDevice(pd, &dci, NULL, &dev);
    int device_ok = r == VK_SUCCESS;
    printf("\n[device] vkCreateDevice with %u required extensions: %s (%d)\n", n_dev_exts,
           device_ok ? "OK" : "FAILED", r);

    // Real GPU work: fill a host-visible buffer on the GPU and read it back.
    int fill_ok = 0;
    if (device_ok) {
        LOAD(inst, vkGetDeviceQueue);
        LOAD(inst, vkCreateBuffer);
        LOAD(inst, vkGetBufferMemoryRequirements);
        LOAD(inst, vkAllocateMemory);
        LOAD(inst, vkBindBufferMemory);
        LOAD(inst, vkMapMemory);
        LOAD(inst, vkCreateCommandPool);
        LOAD(inst, vkAllocateCommandBuffers);
        LOAD(inst, vkBeginCommandBuffer);
        LOAD(inst, vkCmdFillBuffer);
        LOAD(inst, vkEndCommandBuffer);
        LOAD(inst, vkCreateFence);
        LOAD(inst, vkQueueSubmit);
        LOAD(inst, vkWaitForFences);
        LOAD(inst, vkDestroyDevice);

        VkQueue q;
        vkGetDeviceQueue(dev, qf, 0, &q);
        const VkDeviceSize size = 1 << 20;
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                                  .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VkBuffer buf;
        vkCreateBuffer(dev, &bci, NULL, &buf);
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, buf, &req);
        uint32_t mt = UINT32_MAX;
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
                mt = i;
                break;
            }
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                    .memoryTypeIndex = mt};
        VkDeviceMemory mem;
        if (mt != UINT32_MAX && vkAllocateMemory(dev, &mai, NULL, &mem) == VK_SUCCESS) {
            vkBindBufferMemory(dev, buf, mem, 0);
            uint32_t *p = NULL;
            vkMapMemory(dev, mem, 0, size, 0, (void **)&p);
            memset(p, 0, size);

            VkCommandPoolCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf};
            VkCommandPool pool;
            vkCreateCommandPool(dev, &cpci, NULL, &pool);
            VkCommandBufferAllocateInfo cbai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                .commandBufferCount = 1};
            VkCommandBuffer cb;
            vkAllocateCommandBuffers(dev, &cbai, &cb);
            VkCommandBufferBeginInfo cbbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            vkBeginCommandBuffer(cb, &cbbi);
            vkCmdFillBuffer(cb, buf, 0, size, 0xB4B4B4B4u);
            vkEndCommandBuffer(cb);
            VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkFence fence;
            vkCreateFence(dev, &fci, NULL, &fence);
            VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
            double t0 = now_ms();
            r = vkQueueSubmit(q, 1, &si, fence);
            if (r == VK_SUCCESS) r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
            double t1 = now_ms();
            uint32_t bad = 0;
            for (VkDeviceSize i = 0; i < size / 4; i++) bad += p[i] != 0xB4B4B4B4u;
            fill_ok = r == VK_SUCCESS && bad == 0;
            printf("[gpu work] fill 1 MiB on GPU + read back: %s (result %d, %u bad words, %.2f ms)\n",
                   fill_ok ? "PASS" : "FAIL", r, bad, t1 - t0);
        } else {
            printf("[gpu work] no host-visible coherent memory type, skipped\n");
        }
        vkDestroyDevice(dev, NULL);
    }

    if (f->sparseBinding && f->sparseResidencyBuffer && f12.bufferDeviceAddress) {
        printf("[sparse buffer arenas]\n");
        sparse_test(inst, pd, &mp, (VkDeviceSize)1 << 30);
        sparse_test(inst, pd, &mp, (VkDeviceSize)4 << 30);
    }

    int ready = api >= VK_API_VERSION_1_3 && f13.dynamicRendering && has_swapchain && has_push && has_div &&
                div.vertexAttributeInstanceRateDivisor && has_rob && rob.nullDescriptor &&
                rob.robustBufferAccess2 && rob.robustImageAccess2 && device_ok && fill_ok;
    printf("\nVERDICT: %s\n", ready ? "READY - meets the PC renderer's hard requirements and runs GPU work"
                                    : "NOT READY - see the missing items above");
    return ready ? 0 : 3;
}
