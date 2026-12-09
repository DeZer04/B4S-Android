// B4S FRAMEGEN: frame generation at present time through Bloodframe (b4s_framegen.h,
// docs/research/frame-generation.md).
//
// Per real frame (Swapchain::Present, the present queue's lock held by the caller):
//   1. copy:   the swapchain image -> input AHardwareBuffer in[n % 2] (n: frames handed to the library); it
//              waits for the frame's rendering and for the library to be done with that input (the last batch's
//              sync file), and signals the real present's semaphore and a sync file for the library;
//   2. library: bb_lsfg_present(n, that sync file, k): k generated frames into out[0..k), a sync file each;
//   3. per generated frame: acquire a swapchain image of its own, copy out[i] into it (waiting for its sync file),
//              present it at its slot;
//   4. the caller presents the real frame at the slot after them.
// Slots: the real frames' period (the cap's, or the measured one) split in m = k + 1 steps of whole refreshes.
// The host side follows the fork's own (src/context.cpp copySwapchainToExternalAhb /
// copyExternalAhbToSwapchain: ownership through VK_QUEUE_FAMILY_EXTERNAL, GENERAL outside the copies).
#include "b4s_framegen.h"

#include "../../b4s/b4s_fg_readout.h" // B4S, 2026-12-09: the overlays' totals (b4s_framegen_totals)

#if defined(__ANDROID__)

#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

// --- the library's C API: android/bb_lsfg.h of ducvd89/bloodframe @ c290275 (MIT, Copyright (c) 2025 lsfg-vk,
// (c) 2026 Cid (ducvd89)); declared here so the build needs nothing of the library's tree. ---
struct BbLsfgConfig {
    void* vk_get_instance_proc_addr;
    const char* dll_path;
    uint8_t device_uuid[16];
    uint8_t driver_uuid[16];
    float flow_scale;
    int32_t performance;
    int32_t generation_count;
    int32_t shared_format;
    int32_t hdr;
    int32_t fp16;
};
struct BbLsfgInfo {
    uint64_t input_ahb_usage;
    uint64_t output_ahb_usage;
    int32_t sync_fd_ok;
    int32_t input_copy;
    int32_t output_copy;
};
struct BbLsfgPresent {
    int32_t out_ready_fd[3];
    int32_t batch_complete_fd;
    int32_t gpu_synced;
};
static_assert(sizeof(BbLsfgConfig) == 72 && sizeof(BbLsfgInfo) == 32 && sizeof(BbLsfgPresent) == 20,
              "bb_lsfg.h layout");

struct Lib {
    int (*init)(const BbLsfgConfig*, BbLsfgInfo*, char*, size_t);
    int (*create_context)(AHardwareBuffer*, AHardwareBuffer*, AHardwareBuffer* const*, uint32_t, uint32_t,
                          uint32_t, int32_t, char*, size_t);
    int (*present)(int, int, uint32_t, BbLsfgPresent*, char*, size_t);
    int (*wait)(int, uint64_t);
    void (*destroy_context)(int);
    void (*shutdown)(void);
    int (*shader_set)(char*, size_t);
    int (*diagnostics)(char*, size_t);
};

// AHardwareBuffer from libnativewindow (API 26), looked up at run time as window.cpp does for setFrameRate.
struct Ahb {
    int (*allocate)(const AHardwareBuffer_Desc*, AHardwareBuffer**);
    void (*release)(AHardwareBuffer*);
};

constexpr uint32_t kMaxGen = 3;      // the library's limit: 3 generated frames per real one (4x)
constexpr uint32_t kMaxPresents = 6; // presents per real frame: its frames, each shown `repeat` refreshes
constexpr uint32_t kRing = 4;        // frames in flight on the host side
constexpr int kWarmup = 3;       // frames handed with nothing generated after a start or a gap (history)
constexpr int32_t kSharedFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t kIdBase = 0x40000000u; // presentIDs of frame generation's presents (the swapchain's count from 1)

#define B4S_FG_FUNCS(X)                                                                                          \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer)            \
    X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdWriteTimestamp)      \
    X(vkCmdResetQueryPool) X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences)                 \
    X(vkResetFences) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateImage) X(vkDestroyImage)                \
    X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory)                      \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkCreateQueryPool) X(vkDestroyQueryPool)                      \
    X(vkGetQueryPoolResults)
#define B4S_FG_OPTIONAL_FUNCS(X)                                                                                 \
    X(vkImportSemaphoreFdKHR) X(vkGetSemaphoreFdKHR) X(vkGetAndroidHardwareBufferPropertiesANDROID)              \
    X(vkGetRefreshCycleDurationGOOGLE) X(vkGetPastPresentationTimingGOOGLE)

struct Vk {
#define B4S_FG_DECLARE(name) PFN_##name name = nullptr;
    B4S_FG_FUNCS(B4S_FG_DECLARE)
    B4S_FG_OPTIONAL_FUNCS(B4S_FG_DECLARE)
#undef B4S_FG_DECLARE
};

struct Config {
    std::string dll;
    std::string lib;
    int fixed_mult = 0; // B4S_FRAMEGEN_MULT, 0: chosen per frame
    double target_fps = 60.0;
    float flow = 0.0f;  // 0: by the frame's size
    bool quality = false;
    bool fp16 = true;
    uint32_t gen_max = 2;
};

struct Slot {
    VkCommandBuffer copy_cb = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, kMaxGen> gen_cb{};
    VkCommandBuffer repeat_cb = VK_NULL_HANDLE; // the real frame into its repeats' images
    VkFence copy_fence = VK_NULL_HANDLE, repeat_fence = VK_NULL_HANDLE;
    std::array<VkFence, kMaxGen> gen_fence{};
    bool copy_pending = false, repeat_pending = false;
    std::array<bool, kMaxGen> gen_pending{};
    VkSemaphore copy_done = VK_NULL_HANDLE;  // exported as the library's input sync file
    VkSemaphore batch_done = VK_NULL_HANDLE; // the previous batch's sync file, imported (inputs free again)
    std::array<VkSemaphore, kMaxPresents> acquired{}; // the extra swapchain images of this real frame
    std::array<VkSemaphore, kMaxGen> gen_ready{};      // the library's output sync files, imported
    uint32_t gens_timed = 0; // generated frames whose timestamps were written
};

struct Context {
    VkExtent2D extent{};
    int id = -1;
    std::array<AHardwareBuffer*, 2> in_ahb{};
    std::array<AHardwareBuffer*, kMaxGen> out_ahb{};
    std::array<VkImage, 2> in_img{};
    std::array<VkDeviceMemory, 2> in_mem{};
    std::array<bool, 2> in_used{};
    std::array<VkImage, kMaxGen> out_img{};
    std::array<VkDeviceMemory, kMaxGen> out_mem{};
};

struct State {
    // set once
    bool wanted = false;
    Config cfg;
    Lib lib{};
    Ahb ahb{};
    bool dev_ahb = false, dev_sync_fd = false;
    // host
    bool host_ready = false, host_failed = false;
    B4sFramegen::Host host{};
    Vk vk{};
    bool sync_fd = false; // the host device exports and imports SYNC_FD semaphores
    VkPhysicalDeviceMemoryProperties mem_props{};
    double timestamp_ns = 0.0; // per tick, 0: no timestamps on this queue
    uint64_t timestamp_mask = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkQueryPool queries = VK_NULL_HANDLE;
    std::array<Slot, kRing> slots{};
    // the swapchain
    B4sFramegen::Chain chain{};
    std::vector<VkImage> images;
    std::vector<VkSemaphore> real_ready; // per image: the copy -> the real present
    std::vector<VkSemaphore> gen_shown;  // per image: a generated frame's (or a repeat's) copy -> its present
    bool same_order = false;            // swapchain format R8G8B8A8_*: a plain copy, else a blit
    // the library
    bool lib_inited = false;
    BbLsfgInfo info{};
    std::thread builder;
    std::atomic<int> ctx_state{0}; // 0 none, 1 building, 2 ready, -1 failed (off for the session)
    Context ctx;
    uint64_t handed = 0; // frames handed to the context (its frameIdx: input n % 2)
    int warmup = kWarmup;
    int quiet = 0;        // frames in a row with nothing to generate
    int pending_batch_fd = -1;
    int failures = 0;
    // pacing: FIFO, automatic timestamps, each frame presented `repeat` times (b4s_framegen.h)
    uint64_t last_call_ns = 0, interval_ema_ns = 0, refresh_ns = 0;
    uint32_t frames = 0;
    uint32_t issued_id = kIdBase, shown_id = kIdBase; // our presentIDs: the last queued, the last reported shown
    bool timing_seen = false;                         // the display reports what it showed (past timings)
    int last_mult = 0, last_repeat = 1;
    // stats (5 s windows)
    uint64_t stats_since_ns = 0;
    uint32_t st_real = 0, st_taken = 0, st_gen = 0, st_gen_missed = 0, st_gen_timed = 0, st_repeats = 0,
             st_drained = 0;
    double st_gen_ms = 0.0, st_gen_ms_max = 0.0, st_hook_ms = 0.0;
};

State& S() {
    static State s;
    return s;
}

// B4S, 2026-12-09: the overlays' running totals (b4s_framegen_totals, b4s/b4s_fg_readout.h): generated frames
// presented (as st_gen), the last multiplier that presented some, the generation's GPU time. Relaxed atomics
// written on the presenting thread, read once a second by the overlays: no lock on the present path.
std::atomic<uint64_t> ov_generated{0}, ov_gen_us{0}, ov_gen_timed{0};
std::atomic<uint32_t> ov_mult{0};

uint64_t NowNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1'000'000'000ull + uint64_t(ts.tv_nsec);
}

void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
    char line[768];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    std::printf("B4S framegen: %s\n", line);
    std::fflush(stdout);
}

const char* Env(const char* name) {
    const char* v = std::getenv(name);
    return v && *v ? v : nullptr;
}

Config ReadConfig() {
    Config c;
    if (const char* v = Env("B4S_FRAMEGEN_DLL")) {
        c.dll = v;
    } else if (const char* dir = Env("B4S_PRIVATE_DIR")) {
        c.dll = std::string(dir) + "/framegen/Lossless.dll";
    } else if (const char* work = Env("B4S_WORKDIR")) {
        c.dll = std::string(work) + "/framegen/Lossless.dll"; // the adb tests
    }
    c.lib = Env("B4S_FRAMEGEN_LIB") ? Env("B4S_FRAMEGEN_LIB") : "libbloodframe.so";
    if (const char* v = Env("B4S_FRAMEGEN_MULT")) {
        const int m = std::atoi(v);
        c.fixed_mult = m >= 2 && m <= int(kMaxGen) + 1 ? m : 0;
    }
    if (const char* v = Env("B4S_FRAMEGEN_FPS")) {
        c.target_fps = std::clamp(std::atof(v), 30.0, 240.0);
    }
    if (const char* v = Env("B4S_FRAMEGEN_FLOW")) {
        const float f = float(std::atof(v));
        c.flow = f >= 0.25f && f <= 1.0f ? f : 0.0f;
    }
    c.quality = Env("B4S_FRAMEGEN_QUALITY") && Env("B4S_FRAMEGEN_QUALITY")[0] == '1';
    c.fp16 = !(Env("B4S_FRAMEGEN_FP16") && Env("B4S_FRAMEGEN_FP16")[0] == '0');
    // Output buffers and generate passes for the largest multiplier wanted (the per-frame count may be lower).
    c.gen_max = c.fixed_mult ? uint32_t(c.fixed_mult - 1) : c.target_fps > 90.5 ? 3u : 2u;
    return c;
}

template <typename T>
bool Sym(void* handle, const char* name, T& out) {
    out = reinterpret_cast<T>(dlsym(handle, name));
    return out != nullptr;
}

bool LoadLibraries(State& s) {
    void* lib = dlopen(s.cfg.lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        Log("%s not loaded (%s): off", s.cfg.lib.c_str(), dlerror());
        return false;
    }
    Lib& l = s.lib;
    if (!Sym(lib, "bb_lsfg_init", l.init) || !Sym(lib, "bb_lsfg_create_context", l.create_context) ||
        !Sym(lib, "bb_lsfg_present", l.present) || !Sym(lib, "bb_lsfg_wait", l.wait) ||
        !Sym(lib, "bb_lsfg_destroy_context", l.destroy_context) || !Sym(lib, "bb_lsfg_shutdown", l.shutdown) ||
        !Sym(lib, "bb_lsfg_diagnostics", l.diagnostics)) {
        Log("%s lacks the bb_lsfg_* API this build expects (Bloodframe c290275): off", s.cfg.lib.c_str());
        return false;
    }
    Sym(lib, "bb_lsfg_shader_set", l.shader_set); // optional (newer Bloodframe)
    void* nw = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    if (!nw || !Sym(nw, "AHardwareBuffer_allocate", s.ahb.allocate) ||
        !Sym(nw, "AHardwareBuffer_release", s.ahb.release)) {
        Log("no AHardwareBuffer in libnativewindow.so: off");
        return false;
    }
    return true;
}

// --- host objects ---

bool LoadHostFunctions(State& s) {
    const auto gipa = s.host.get_instance_proc_addr;
    const auto gdpa =
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(s.host.instance, "vkGetDeviceProcAddr"));
    if (!gdpa) {
        return false;
    }
    bool ok = true;
#define B4S_FG_LOAD(name)                                                                                        \
    s.vk.name = reinterpret_cast<PFN_##name>(gdpa(s.host.device, #name));                                         \
    if (!s.vk.name) {                                                                                             \
        Log("no %s on the device: off", #name);                                                                   \
        ok = false;                                                                                               \
    }
    B4S_FG_FUNCS(B4S_FG_LOAD)
#undef B4S_FG_LOAD
#define B4S_FG_LOAD_OPTIONAL(name) s.vk.name = reinterpret_cast<PFN_##name>(gdpa(s.host.device, #name));
    B4S_FG_OPTIONAL_FUNCS(B4S_FG_LOAD_OPTIONAL)
#undef B4S_FG_LOAD_OPTIONAL
    return ok;
}

VkSemaphore NewSemaphore(State& s, bool exportable) {
    VkExportSemaphoreCreateInfo export_info{
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    const VkSemaphoreCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = exportable ? &export_info : nullptr,
    };
    VkSemaphore sem = VK_NULL_HANDLE;
    return s.vk.vkCreateSemaphore(s.host.device, &info, nullptr, &sem) == VK_SUCCESS ? sem : VK_NULL_HANDLE;
}

bool CreateHostObjects(State& s) {
    const auto gipa = s.host.get_instance_proc_addr;
    const VkInstance inst = s.host.instance;
    const auto props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        gipa(inst, "vkGetPhysicalDeviceProperties2"));
    const auto mem_props = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(inst, "vkGetPhysicalDeviceMemoryProperties"));
    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties"));
    const auto ext_sem = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
        gipa(inst, "vkGetPhysicalDeviceExternalSemaphoreProperties"));
    if (!props2 || !mem_props || !families || !LoadHostFunctions(s)) {
        return false;
    }
    if (!s.dev_ahb || !s.vk.vkGetAndroidHardwareBufferPropertiesANDROID) {
        Log("the device has no VK_ANDROID_external_memory_android_hardware_buffer: off");
        return false;
    }
    mem_props(s.host.physical_device, &s.mem_props);
    // SYNC_FD semaphores both ways, or host waits instead (slower: the presenting thread waits for the GPU).
    if (s.dev_sync_fd && ext_sem && s.vk.vkImportSemaphoreFdKHR && s.vk.vkGetSemaphoreFdKHR) {
        const VkPhysicalDeviceExternalSemaphoreInfo q{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
        };
        VkExternalSemaphoreProperties p{.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        ext_sem(s.host.physical_device, &q, &p);
        const auto both = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        s.sync_fd = (p.externalSemaphoreFeatures & both) == both;
    }
    // Timestamps on the present queue: the generation latency in the 5 s line.
    VkPhysicalDeviceProperties2 props{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props2(s.host.physical_device, &props);
    uint32_t count = 0;
    families(s.host.physical_device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> fam(count);
    families(s.host.physical_device, &count, fam.data());
    const uint32_t bits = s.host.queue_family < count ? fam[s.host.queue_family].timestampValidBits : 0;
    if (bits && props.properties.limits.timestampPeriod > 0.0f) {
        s.timestamp_ns = props.properties.limits.timestampPeriod;
        s.timestamp_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    }
    const VkDevice dev = s.host.device;
    const VkCommandPoolCreateInfo pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = s.host.queue_family,
    };
    if (s.vk.vkCreateCommandPool(dev, &pool_info, nullptr, &s.pool) != VK_SUCCESS) {
        return false;
    }
    if (s.timestamp_ns > 0.0) {
        const VkQueryPoolCreateInfo q{
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = kRing * (1 + kMaxGen),
        };
        if (s.vk.vkCreateQueryPool(dev, &q, nullptr, &s.queries) != VK_SUCCESS) {
            s.queries = VK_NULL_HANDLE;
            s.timestamp_ns = 0.0;
        }
    }
    const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (Slot& slot : s.slots) {
        std::array<VkCommandBuffer, 2 + kMaxGen> cbs{};
        const VkCommandBufferAllocateInfo alloc{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = s.pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 2 + kMaxGen,
        };
        if (s.vk.vkAllocateCommandBuffers(dev, &alloc, cbs.data()) != VK_SUCCESS) {
            return false;
        }
        slot.copy_cb = cbs[0];
        slot.repeat_cb = cbs[1];
        std::copy(cbs.begin() + 2, cbs.end(), slot.gen_cb.begin());
        bool ok = s.vk.vkCreateFence(dev, &fence_info, nullptr, &slot.copy_fence) == VK_SUCCESS &&
                  s.vk.vkCreateFence(dev, &fence_info, nullptr, &slot.repeat_fence) == VK_SUCCESS;
        slot.copy_done = NewSemaphore(s, s.sync_fd);
        slot.batch_done = NewSemaphore(s, false);
        ok = ok && slot.copy_done && slot.batch_done;
        for (uint32_t i = 0; i < kMaxGen; ++i) {
            ok = ok && s.vk.vkCreateFence(dev, &fence_info, nullptr, &slot.gen_fence[i]) == VK_SUCCESS;
            slot.gen_ready[i] = NewSemaphore(s, false);
            ok = ok && slot.gen_ready[i];
        }
        for (VkSemaphore& sem : slot.acquired) {
            sem = NewSemaphore(s, false);
            ok = ok && sem;
        }
        if (!ok) {
            return false;
        }
    }
    return true;
}

void DestroyHostObjects(State& s) {
    const VkDevice dev = s.host.device;
    if (!dev || !s.vk.vkDestroyFence) {
        return;
    }
    for (Slot& slot : s.slots) {
        s.vk.vkDestroyFence(dev, slot.copy_fence, nullptr);
        s.vk.vkDestroyFence(dev, slot.repeat_fence, nullptr);
        s.vk.vkDestroySemaphore(dev, slot.copy_done, nullptr);
        s.vk.vkDestroySemaphore(dev, slot.batch_done, nullptr);
        for (uint32_t i = 0; i < kMaxGen; ++i) {
            s.vk.vkDestroyFence(dev, slot.gen_fence[i], nullptr);
            s.vk.vkDestroySemaphore(dev, slot.gen_ready[i], nullptr);
        }
        for (VkSemaphore sem : slot.acquired) {
            s.vk.vkDestroySemaphore(dev, sem, nullptr);
        }
        slot = Slot{};
    }
    if (s.queries) {
        s.vk.vkDestroyQueryPool(dev, s.queries, nullptr);
        s.queries = VK_NULL_HANDLE;
    }
    if (s.pool) {
        s.vk.vkDestroyCommandPool(dev, s.pool, nullptr); // frees the command buffers
        s.pool = VK_NULL_HANDLE;
    }
}

// --- the context: AHardwareBuffers shared with the library, imported on the host device ---

uint32_t MemoryType(const State& s, uint32_t bits) {
    for (uint32_t pass = 0; pass < 2; ++pass) { // device-local first (as the fork's import does)
        for (uint32_t i = 0; i < s.mem_props.memoryTypeCount; ++i) {
            const bool local = s.mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            if ((bits & (1u << i)) && (pass == 1 || local)) {
                return i;
            }
        }
    }
    return UINT32_MAX;
}

bool ImportAhb(State& s, AHardwareBuffer* ahb, VkExtent2D extent, VkImageUsageFlags usage, VkImage& image,
               VkDeviceMemory& memory) {
    const VkDevice dev = s.host.device;
    VkAndroidHardwareBufferFormatPropertiesANDROID format_props{
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID,
    };
    VkAndroidHardwareBufferPropertiesANDROID props{
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
        .pNext = &format_props,
    };
    if (s.vk.vkGetAndroidHardwareBufferPropertiesANDROID(dev, ahb, &props) != VK_SUCCESS ||
        format_props.format != VkFormat(kSharedFormat)) {
        Log("AHardwareBuffer not importable as R8G8B8A8_UNORM (format %d)", int(format_props.format));
        return false;
    }
    const VkExternalMemoryImageCreateInfo external{
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
    };
    const VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &external,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VkFormat(kSharedFormat),
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (s.vk.vkCreateImage(dev, &info, nullptr, &image) != VK_SUCCESS) {
        image = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req{};
    s.vk.vkGetImageMemoryRequirements(dev, image, &req);
    const uint32_t type = MemoryType(s, props.memoryTypeBits & req.memoryTypeBits);
    const VkMemoryDedicatedAllocateInfo dedicated{
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = image,
    };
    const VkImportAndroidHardwareBufferInfoANDROID import{
        .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
        .pNext = &dedicated,
        .buffer = ahb,
    };
    const VkMemoryAllocateInfo alloc{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &import,
        .allocationSize = props.allocationSize,
        .memoryTypeIndex = type,
    };
    if (type == UINT32_MAX || s.vk.vkAllocateMemory(dev, &alloc, nullptr, &memory) != VK_SUCCESS) {
        memory = VK_NULL_HANDLE;
        return false;
    }
    return s.vk.vkBindImageMemory(dev, image, memory, 0) == VK_SUCCESS;
}

void ReleaseContext(State& s) {
    Context& c = s.ctx;
    if (c.id >= 0) {
        s.lib.wait(c.id, 500'000'000ull);
        s.lib.destroy_context(c.id);
    }
    const VkDevice dev = s.host.device;
    for (uint32_t i = 0; i < 2; ++i) {
        if (c.in_img[i]) s.vk.vkDestroyImage(dev, c.in_img[i], nullptr);
        if (c.in_mem[i]) s.vk.vkFreeMemory(dev, c.in_mem[i], nullptr);
        if (c.in_ahb[i]) s.ahb.release(c.in_ahb[i]);
    }
    for (uint32_t i = 0; i < kMaxGen; ++i) {
        if (c.out_img[i]) s.vk.vkDestroyImage(dev, c.out_img[i], nullptr);
        if (c.out_mem[i]) s.vk.vkFreeMemory(dev, c.out_mem[i], nullptr);
        if (c.out_ahb[i]) s.ahb.release(c.out_ahb[i]);
    }
    c = Context{};
    if (s.pending_batch_fd >= 0) {
        close(s.pending_batch_fd);
        s.pending_batch_fd = -1;
    }
    s.handed = 0;
    s.warmup = kWarmup;
}

// The library's runtime (once per process): its instance and device on ours, the shaders from the dll.
bool InitLibrary(State& s, VkExtent2D extent) {
    const auto props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        s.host.get_instance_proc_addr(s.host.instance, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceIDProperties ids{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
    props2(s.host.physical_device, &props);
    BbLsfgConfig cfg{};
    cfg.vk_get_instance_proc_addr = reinterpret_cast<void*>(s.host.get_instance_proc_addr);
    cfg.dll_path = s.cfg.dll.c_str();
    std::memcpy(cfg.device_uuid, ids.deviceUUID, 16);
    std::memcpy(cfg.driver_uuid, ids.driverUUID, 16);
    // The flow scale: optical flow at a fraction of the frame. The game's own size (960x540 by default) at 1.
    cfg.flow_scale = s.cfg.flow > 0.0f ? s.cfg.flow : extent.height <= 720 ? 1.0f : 0.5f;
    cfg.performance = s.cfg.quality ? 0 : 1;
    cfg.generation_count = int32_t(s.cfg.gen_max);
    cfg.shared_format = kSharedFormat;
    cfg.hdr = 0;
    cfg.fp16 = s.cfg.fp16 ? 1 : 0;
    char err[512] = {};
    const auto start = NowNs();
    if (s.lib.init(&cfg, &s.info, err, sizeof err) != 0) {
        Log("the library did not start: %s; off for this session", err);
        return false;
    }
    char diag[768] = {}, set[256] = {};
    s.lib.diagnostics(diag, sizeof diag);
    if (s.lib.shader_set) {
        s.lib.shader_set(set, sizeof set);
    }
    Log("library started in %.0f ms: %s model, flow scale %.2f, up to %ux; %s%s%s", (NowNs() - start) / 1e6,
        s.cfg.quality ? "quality" : "performance", cfg.flow_scale, s.cfg.gen_max + 1, diag, *set ? "; " : "",
        set);
    return true;
}

// The builder thread: the runtime (first time), the buffers and the context (its shaders compile here).
void Build(VkExtent2D extent) {
    State& s = S();
    Context& c = s.ctx; // its extent was set before this thread started
    const auto fail = [&](const char* what) {
        Log("%s: off for this session", what);
        s.ctx_state.store(-1, std::memory_order_release);
    };
    if (!s.lib_inited) {
        if (!InitLibrary(s, extent)) {
            s.ctx_state.store(-1, std::memory_order_release);
            return;
        }
        s.lib_inited = true;
    }
    const auto start = NowNs();
    const auto alloc = [&](uint64_t usage, AHardwareBuffer*& out) {
        const AHardwareBuffer_Desc desc{
            .width = extent.width,
            .height = extent.height,
            .layers = 1,
            .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
            .usage = usage,
        };
        return s.ahb.allocate(&desc, &out) == 0 && out;
    };
    for (uint32_t i = 0; i < 2; ++i) {
        if (!alloc(s.info.input_ahb_usage, c.in_ahb[i])) return fail("no input AHardwareBuffer");
    }
    for (uint32_t i = 0; i < s.cfg.gen_max; ++i) {
        if (!alloc(s.info.output_ahb_usage, c.out_ahb[i])) return fail("no output AHardwareBuffer");
    }
    char err[512] = {};
    c.id = s.lib.create_context(c.in_ahb[0], c.in_ahb[1], c.out_ahb.data(), s.cfg.gen_max, extent.width,
                                extent.height, kSharedFormat, err, sizeof err);
    if (c.id < 0) {
        Log("context %ux%u not made: %s", extent.width, extent.height, err);
        return fail("no context");
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (!ImportAhb(s, c.in_ahb[i], extent, VK_IMAGE_USAGE_TRANSFER_DST_BIT, c.in_img[i], c.in_mem[i])) {
            return fail("input buffer not imported on the game's device");
        }
    }
    for (uint32_t i = 0; i < s.cfg.gen_max; ++i) {
        if (!ImportAhb(s, c.out_ahb[i], extent, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, c.out_img[i], c.out_mem[i])) {
            return fail("output buffer not imported on the game's device");
        }
    }
    char set[256] = {};
    if (s.lib.shader_set) {
        s.lib.shader_set(set, sizeof set); // may have changed: a driver that refused a set at the compile
    }
    Log("context %ux%u ready in %.0f ms (sync files: %s%s%s)", extent.width, extent.height,
        (NowNs() - start) / 1e6, s.sync_fd && s.info.sync_fd_ok ? "yes" : "no, host waits", *set ? "; shaders: " : "",
        set);
    s.ctx_state.store(2, std::memory_order_release);
}

void JoinBuilder(State& s) {
    if (s.builder.joinable()) {
        s.builder.join();
    }
}

// --- per frame ---

struct Cadence {
    int mult = 1;   // frames per real frame: the real one and mult - 1 generated
    int repeat = 1; // refreshes each of them is presented for
};

/// How to show a real-frame period `base_ns` on a panel refreshing every `refresh_ns`. FIFO shows one queued
/// image per refresh, so when the period is a whole number v of refreshes each of the mult frames is presented
/// v / mult times (repeat) and every frame lasts the same time: 30 fps at 60 Hz 2x1, at 120 Hz 2x2, at 90 Hz 3x1
/// (with B4S_FRAMEGEN_FPS=60, the default; ties go to the smoother one). Otherwise (144 Hz, a game below its
/// cap) the nearest multiplier, shown once each. mult 1: nothing to generate (the game runs near the panel's rate).
Cadence Choose(const State& s, uint64_t base_ns, uint64_t refresh_ns) {
    const int max_m = int(s.cfg.gen_max) + 1;
    const double v = double(base_ns) / double(refresh_ns); // refreshes per real frame
    const double vi = std::round(v);
    const bool whole = std::abs(v - vi) <= 0.2 && vi >= 1.0;
    const auto repeat_for = [&](int m) {
        const int r = whole && int(vi) % m == 0 ? int(vi) / m : 1;
        return std::clamp(r, 1, int(kMaxPresents) / m);
    };
    if (s.cfg.fixed_mult) {
        int m = std::min(s.cfg.fixed_mult, max_m);
        while (m > 1 && double(m) > v + 0.25) --m;
        return {m, m > 1 ? repeat_for(m) : 1};
    }
    if (v < 1.5) {
        return {};
    }
    const double real_fps = 1e9 / double(base_ns);
    if (!whole) {
        const int m = int(std::lround(s.cfg.target_fps / real_fps));
        return {std::clamp(m, 1, std::min(max_m, int(v + 0.05))), 1};
    }
    int best = 1;
    double best_score = std::abs(real_fps - s.cfg.target_fps);
    for (int m = 2; m <= max_m && m <= int(vi); ++m) {
        if (int(vi) % m != 0) continue;
        const double score = std::abs(real_fps * m - s.cfg.target_fps);
        if (score <= best_score + 0.5) {
            best = m;
            best_score = score;
        }
    }
    return {best, best > 1 ? repeat_for(best) : 1};
}

/// Our presents the display has shown (VK_GOOGLE_display_timing's past timings; only frame generation asks for
/// them while it is on, the swapchain's own BB_FRAME_STATS reading needs explicit times, which it then has not).
void PollShown(State& s) {
    if (!s.chain.display_timing || !s.vk.vkGetPastPresentationTimingGOOGLE) {
        return;
    }
    std::array<VkPastPresentationTimingGOOGLE, 32> t{};
    uint32_t n = uint32_t(t.size());
    const VkResult r = s.vk.vkGetPastPresentationTimingGOOGLE(s.host.device, s.chain.swapchain, &n, t.data());
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
        return;
    }
    for (uint32_t i = 0; i < n && i < t.size(); ++i) {
        const uint32_t id = t[i].presentID;
        if (t[i].actualPresentTime && id > kIdBase && int32_t(id - s.shown_id) > 0 && int32_t(s.issued_id - id) >= 0) {
            s.shown_id = id;
            s.timing_seen = true;
        }
    }
}

void ReadRefresh(State& s) {
    if (!s.chain.display_timing || !s.vk.vkGetRefreshCycleDurationGOOGLE) {
        if (!s.refresh_ns) s.refresh_ns = 16'666'667;
        return;
    }
    VkRefreshCycleDurationGOOGLE rc{};
    if (s.vk.vkGetRefreshCycleDurationGOOGLE(s.host.device, s.chain.swapchain, &rc) == VK_SUCCESS &&
        rc.refreshDuration > 1'000'000 && rc.refreshDuration < 100'000'000) {
        if (!s.refresh_ns || std::llabs(int64_t(rc.refreshDuration) - int64_t(s.refresh_ns)) > 200'000) {
            Log("display refresh %.2f Hz", 1e9 / double(rc.refreshDuration));
        }
        s.refresh_ns = rc.refreshDuration;
    } else if (!s.refresh_ns) {
        s.refresh_ns = 16'666'667;
    }
}

/// Waits for a slot's last use (four frames ago: normally done) and takes its timestamps for the stats.
void Reclaim(State& s, Slot& slot) {
    const VkDevice dev = s.host.device;
    std::array<VkFence, 2 + kMaxGen> fences{};
    uint32_t n = 0;
    if (slot.copy_pending) fences[n++] = slot.copy_fence;
    if (slot.repeat_pending) fences[n++] = slot.repeat_fence;
    for (uint32_t i = 0; i < kMaxGen; ++i) {
        if (slot.gen_pending[i]) fences[n++] = slot.gen_fence[i];
    }
    if (n) {
        s.vk.vkWaitForFences(dev, n, fences.data(), VK_TRUE, 1'000'000'000ull);
        s.vk.vkResetFences(dev, n, fences.data());
    }
    const uint32_t base = uint32_t(&slot - s.slots.data()) * (1 + kMaxGen);
    if (s.queries && slot.copy_pending && slot.gens_timed) {
        std::array<uint64_t, 1 + kMaxGen> t{};
        if (s.vk.vkGetQueryPoolResults(dev, s.queries, base, 1 + slot.gens_timed, sizeof t, t.data(),
                                       sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            // Input copied -> the first generated frame copied into its swapchain image, on the GPU.
            const uint64_t ticks = (t[1] - t[0]) & s.timestamp_mask;
            const double ms = double(ticks) * s.timestamp_ns / 1e6;
            if (ms >= 0.0 && ms < 1000.0) {
                s.st_gen_ms += ms;
                s.st_gen_ms_max = std::max(s.st_gen_ms_max, ms);
                ++s.st_gen_timed;
                ov_gen_us.fetch_add(uint64_t(ms * 1000.0), std::memory_order_relaxed);
                ov_gen_timed.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    slot.copy_pending = slot.repeat_pending = false;
    slot.gen_pending.fill(false);
    slot.gens_timed = 0;
}

VkImageSubresourceRange Color() {
    return {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
}

void CopyImage(const State& s, VkCommandBuffer cb, VkImage src, VkImage dst) {
    const VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkExtent2D e = s.ctx.extent;
    if (s.same_order) {
        const VkImageCopy region{layer, {0, 0, 0}, layer, {0, 0, 0}, {e.width, e.height, 1}};
        s.vk.vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            1, &region);
    } else { // B8G8R8A8: the blit swaps the channels
        const VkImageBlit region{layer,
                                 {{0, 0, 0}, {int32_t(e.width), int32_t(e.height), 1}},
                                 layer,
                                 {{0, 0, 0}, {int32_t(e.width), int32_t(e.height), 1}}};
        s.vk.vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            1, &region, VK_FILTER_NEAREST);
    }
}

VkImageMemoryBarrier Barrier(VkImage image, VkAccessFlags src, VkAccessFlags dst, VkImageLayout from,
                             VkImageLayout to, uint32_t src_family = VK_QUEUE_FAMILY_IGNORED,
                             uint32_t dst_family = VK_QUEUE_FAMILY_IGNORED) {
    return VkImageMemoryBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src,
        .dstAccessMask = dst,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = src_family,
        .dstQueueFamilyIndex = dst_family,
        .image = image,
        .subresourceRange = Color(),
    };
}

/// A sync file into a (temporary) semaphore payload; false (fd closed) when it cannot be.
bool ImportFd(State& s, VkSemaphore sem, int fd) {
    const VkImportSemaphoreFdInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
        .semaphore = sem,
        .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
        .fd = fd,
    };
    if (s.vk.vkImportSemaphoreFdKHR(s.host.device, &info) == VK_SUCCESS) {
        return true; // the driver owns the fd now
    }
    close(fd);
    return false;
}

void PrintStats(State& s, uint64_t now) {
    if (!s.stats_since_ns) {
        s.stats_since_ns = now;
        return;
    }
    const double secs = double(now - s.stats_since_ns) / 1e9;
    if (secs < 5.0) {
        return;
    }
    char gen[96];
    const double presents = s.st_taken ? double(s.st_gen + s.st_repeats + s.st_taken) / s.st_taken : 0.0;
    if (s.st_gen_timed) {
        std::snprintf(gen, sizeof gen, "%.2f ms avg, %.2f max", s.st_gen_ms / s.st_gen_timed, s.st_gen_ms_max);
    } else {
        std::snprintf(gen, sizeof gen, "%s", s.timestamp_ns > 0.0 ? "none timed" : "n/a (no timestamps)");
    }
    Log("%.1f real + %.1f generated fps (x%d, each shown %d refresh%s at %.1f Hz, %.1f presents per real frame; "
        "%.1f real fps taken, %u generated not shown, %u queue drains); generation %s (GPU: input copied -> generated "
        "frame in the swapchain); hook %.2f ms CPU per real frame",
        s.st_real / secs, s.st_gen / secs, s.last_mult, s.last_repeat, s.last_repeat > 1 ? "es" : "",
        s.refresh_ns ? 1e9 / double(s.refresh_ns) : 0.0, presents, s.st_taken / secs, s.st_gen_missed, s.st_drained, gen,
        s.st_taken ? s.st_hook_ms / s.st_taken : 0.0);
    s.stats_since_ns = now;
    s.st_real = s.st_taken = s.st_gen = s.st_gen_missed = s.st_gen_timed = s.st_repeats = s.st_drained = 0;
    s.st_gen_ms = s.st_gen_ms_max = s.st_hook_ms = 0.0;
}

} // namespace

namespace B4sFramegen {

bool Wanted() {
    static const bool wanted = [] {
        const char* on = Env("B4S_FRAMEGEN");
        if (!on || on[0] != '1') {
            return false;
        }
        State& s = S();
        s.cfg = ReadConfig();
        struct stat st{};
        if (s.cfg.dll.empty() || stat(s.cfg.dll.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (1 << 20)) {
            Log("B4S_FRAMEGEN=1 but no Lossless.dll at %s (import it in the launcher): off",
                s.cfg.dll.empty() ? "(no path)" : s.cfg.dll.c_str());
            return false;
        }
        if (!LoadLibraries(s)) {
            return false;
        }
        Log("on: %s, Lossless.dll %s (%.1f MB), %s", s.cfg.lib.c_str(), s.cfg.dll.c_str(), st.st_size / 1048576.0,
            s.cfg.fixed_mult ? ("multiplier " + std::to_string(s.cfg.fixed_mult)).c_str()
                             : ("aiming at " + std::to_string(int(s.cfg.target_fps)) + " fps").c_str());
        s.wanted = true;
        return true;
    }();
    return wanted;
}

void SetDeviceSupport(bool ahb_import, bool sync_fd) {
    State& s = S();
    s.dev_ahb = ahb_import;
    s.dev_sync_fd = sync_fd;
    if (!ahb_import) {
        Log("the device lacks VK_ANDROID_external_memory_android_hardware_buffer: frame generation off");
    }
}

uint32_t ExtraImages() {
    // Room for one real frame's extra presents queued at once (2x2 at 120 Hz, 3x1 at 90 Hz, 4x1): 3.
    return Wanted() ? 3u : 0u;
}

void OnSwapchain(const Host& host, const Chain& chain) {
    if (!Wanted()) {
        return;
    }
    State& s = S();
    if (s.host_failed || s.ctx_state.load(std::memory_order_acquire) < 0) {
        return;
    }
    if (!s.host_ready) {
        s.host = host;
        if (!CreateHostObjects(s)) {
            Log("host objects not made: off for this session");
            DestroyHostObjects(s);
            s.host_failed = true;
            return;
        }
        s.host_ready = true;
    }
    s.host.queue = host.queue; // the same queue for the device's life
    s.chain = chain;
    s.images.assign(chain.images, chain.images + chain.image_count);
    s.same_order = chain.format == VK_FORMAT_R8G8B8A8_UNORM || chain.format == VK_FORMAT_R8G8B8A8_SRGB;
    for (VkSemaphore& sem : s.real_ready) s.vk.vkDestroySemaphore(s.host.device, sem, nullptr);
    for (VkSemaphore& sem : s.gen_shown) s.vk.vkDestroySemaphore(s.host.device, sem, nullptr);
    s.real_ready.assign(chain.image_count, VK_NULL_HANDLE);
    s.gen_shown.assign(chain.image_count, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < chain.image_count; ++i) {
        s.real_ready[i] = NewSemaphore(s, false);
        s.gen_shown[i] = NewSemaphore(s, false);
    }
    s.refresh_ns = 0;
    s.shown_id = s.issued_id; // a new swapchain: nothing of ours is queued on it
    ReadRefresh(s);
    // A new size: a new context, built off this thread. The same size (a swapchain recreated for its own
    // reasons) keeps the one there, its history included.
    if (s.ctx.extent.width == chain.extent.width && s.ctx.extent.height == chain.extent.height &&
        s.ctx_state.load(std::memory_order_acquire) != 0) {
        return;
    }
    JoinBuilder(s);
    ReleaseContext(s); // the device is idle (Swapchain::Destroy before this)
    s.ctx.extent = chain.extent;
    s.ctx_state.store(1, std::memory_order_release);
    Log("building the context for %ux%u (%s swapchain)", chain.extent.width, chain.extent.height,
        s.same_order ? "R8G8B8A8" : "B8G8R8A8");
    s.builder = std::thread(Build, chain.extent);
}

void OnSwapchainDestroyed() {
    State& s = S();
    if (!s.host_ready) {
        return;
    }
    for (VkSemaphore& sem : s.real_ready) s.vk.vkDestroySemaphore(s.host.device, sem, nullptr);
    for (VkSemaphore& sem : s.gen_shown) s.vk.vkDestroySemaphore(s.host.device, sem, nullptr);
    s.real_ready.clear();
    s.gen_shown.clear();
    s.images.clear();
    s.chain = Chain{};
}

void Shutdown() {
    State& s = S();
    if (!s.wanted) {
        return;
    }
    JoinBuilder(s);
    if (s.host_ready) {
        for (Slot& slot : s.slots) Reclaim(s, slot);
        ReleaseContext(s);
        OnSwapchainDestroyed();
        DestroyHostObjects(s);
        s.host_ready = false;
    }
    if (s.lib_inited) {
        s.lib.shutdown();
        s.lib_inited = false;
    }
    s.ctx_state.store(0, std::memory_order_release);
}

bool BeforePresent(uint32_t image_index, VkSemaphore rendered, uint32_t frame_cap, RealPresent* out) {
    State& s = S();
    if (!s.wanted || !s.host_ready || image_index >= s.images.size()) {
        return false;
    }
    const uint64_t t0 = NowNs();
    // The real frames' period: measured (the cap's when it holds); a gap means a load or a pause.
    if (s.last_call_ns) {
        const uint64_t dt = t0 - s.last_call_ns;
        if (dt > 250'000'000ull) {
            s.warmup = kWarmup;
        } else {
            s.interval_ema_ns = s.interval_ema_ns ? (s.interval_ema_ns * 7 + dt) / 8 : dt;
        }
    }
    s.last_call_ns = t0;
    ++s.st_real;
    PrintStats(s, t0);
    if (s.ctx_state.load(std::memory_order_acquire) != 2) {
        return false;
    }
    if (++s.frames % 240 == 0) {
        ReadRefresh(s); // the panel's mode can change (setFrameRate, the system's own choice)
    }
    uint64_t base = frame_cap ? 1'000'000'000ull / frame_cap : 0;
    if (s.interval_ema_ns && (!base || s.interval_ema_ns > base + base / 10)) {
        base = s.interval_ema_ns; // no cap, or the game below it
    }
    if (!base) base = 33'333'333;
    base = std::clamp<uint64_t>(base, 4'000'000ull, 100'000'000ull);
    const Cadence cadence = Choose(s, base, s.refresh_ns ? s.refresh_ns : 16'666'667);
    s.last_mult = cadence.mult;
    s.last_repeat = cadence.repeat;
    uint32_t count = uint32_t(cadence.mult - 1);
    if (count == 0) {
        // Nothing to generate at this rate: the history a few more frames, then the frames go past untouched.
        if (++s.quiet > 2) {
            s.warmup = kWarmup;
            return false;
        }
    } else {
        s.quiet = 0;
    }
    if (s.warmup > 0) {
        --s.warmup;
        count = 0;
    }
    uint32_t repeat = count ? uint32_t(cadence.repeat) : 1;
    // FIFO keeps every queued image: if the game runs a little faster than the panel shows its frames, the queue
    // (and the latency) grows. With the display's reports, more than about two real frames' worth of our presents
    // still waiting makes this frame go out with fewer presents until the queue is short again.
    PollShown(s);
    const uint32_t per_frame = (count + 1) * repeat;
    const uint32_t queued = s.issued_id - s.shown_id;
    if (s.timing_seen && queued > 2 * per_frame + 1) {
        ++s.st_drained;
        repeat = 1;
        if (queued > 3 * per_frame + 3) {
            count = 0; // the history only
        }
    }

    Context& c = s.ctx;
    const VkDevice dev = s.host.device;
    Slot& slot = s.slots[s.handed % kRing];
    Reclaim(s, slot);
    const uint32_t q_base = uint32_t(&slot - s.slots.data()) * (1 + kMaxGen);
    const uint32_t in = uint32_t(s.handed % 2);
    const uint32_t family = s.host.queue_family;
    const VkImage frame = s.images[image_index];
    const VkCommandBufferBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };

    // 1. The frame into input `in` (and, without repeats, its present may go once that is done).
    const VkCommandBuffer cb = slot.copy_cb;
    s.vk.vkBeginCommandBuffer(cb, &begin);
    if (s.queries) {
        s.vk.vkCmdResetQueryPool(cb, s.queries, q_base, 1 + kMaxGen);
    }
    {
        const std::array pre{
            Barrier(frame, VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
            Barrier(c.in_img[in], 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    c.in_used[in] ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL, family),
        };
        s.vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                  0, nullptr, uint32_t(pre.size()), pre.data());
        CopyImage(s, cb, frame, c.in_img[in]);
        const std::array post{
            Barrier(frame, VK_ACCESS_TRANSFER_READ_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR),
            Barrier(c.in_img[in], VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_GENERAL, family, VK_QUEUE_FAMILY_EXTERNAL),
        };
        // Destination TRANSFER: the repeats' copy of the frame (a later submission) chains after this.
        s.vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                  0, nullptr, uint32_t(post.size()), post.data());
    }
    if (s.queries) {
        s.vk.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.queries, q_base);
    }
    s.vk.vkEndCommandBuffer(cb);
    std::array<VkSemaphore, 2> waits{rendered};
    const std::array<VkPipelineStageFlags, 2> wait_stages{VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                          VK_PIPELINE_STAGE_TRANSFER_BIT};
    uint32_t n_waits = 1;
    // The library is done with this input (the last batch read both): its sync file, else a host wait.
    if (s.pending_batch_fd >= 0) {
        const int fd = s.pending_batch_fd;
        s.pending_batch_fd = -1;
        if (s.sync_fd && ImportFd(s, slot.batch_done, fd)) {
            waits[n_waits++] = slot.batch_done;
        } else {
            if (!s.sync_fd) close(fd);
            s.lib.wait(c.id, 500'000'000ull);
        }
    }
    // The real present's semaphore: signaled here, or by the repeats' copy (step 4) when there are repeats.
    std::array<VkSemaphore, 2> signals{};
    uint32_t n_signals = 0;
    if (repeat == 1) signals[n_signals++] = s.real_ready[image_index];
    if (s.sync_fd) signals[n_signals++] = slot.copy_done;
    const VkSubmitInfo submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = n_waits,
        .pWaitSemaphores = waits.data(),
        .pWaitDstStageMask = wait_stages.data(),
        .commandBufferCount = 1,
        .pCommandBuffers = &cb,
        .signalSemaphoreCount = n_signals,
        .pSignalSemaphores = signals.data(),
    };
    if (s.vk.vkQueueSubmit(s.host.queue, 1, &submit, slot.copy_fence) != VK_SUCCESS) {
        Log("copy not submitted: off for this session");
        s.ctx_state.store(-1, std::memory_order_release);
        return false; // nothing waited on `rendered`: the caller presents as usual
    }
    slot.copy_pending = true;
    c.in_used[in] = true;
    int in_fd = -1;
    if (s.sync_fd) {
        const VkSemaphoreGetFdInfoKHR get{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
            .semaphore = slot.copy_done,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
        };
        if (s.vk.vkGetSemaphoreFdKHR(dev, &get, &in_fd) != VK_SUCCESS) {
            // Host waits from here on (this slot's semaphore stays signaled and is not signaled again).
            Log("no sync file from the copy: host waits from now on");
            s.sync_fd = false;
            in_fd = -1;
            s.vk.vkWaitForFences(dev, 1, &slot.copy_fence, VK_TRUE, 1'000'000'000ull);
        }
    } else {
        s.vk.vkWaitForFences(dev, 1, &slot.copy_fence, VK_TRUE, 1'000'000'000ull);
    }

    // 2. The library: `count` frames between the last one and this one.
    BbLsfgPresent res{};
    char err[512] = {};
    if (s.lib.present(c.id, in_fd, count, &res, err, sizeof err) != 0) {
        Log("present failed: %s", err);
        if (++s.failures >= 3) {
            Log("three failures in a row: off for this session");
            s.ctx_state.store(-1, std::memory_order_release);
        }
        s.warmup = kWarmup;
        count = 0;
        res = BbLsfgPresent{{-1, -1, -1}, -1, 0};
    } else {
        s.failures = 0;
        ++s.handed;
        s.pending_batch_fd = res.batch_complete_fd;
    }
    ++s.st_taken;

    // Each of our presents: FIFO shows one queued image per refresh, in order, and drops none. No
    // desiredPresentTime (Android sets a buffer timestamp only when one is given, and it then stays on the
    // window): the automatic one. With display timing a presentID, for the queue-depth check above.
    const auto present_one = [&](uint32_t image, VkSemaphore ready) {
        VkPresentTimeGOOGLE time{.presentID = ++s.issued_id, .desiredPresentTime = 0};
        const VkPresentTimesInfoGOOGLE times{
            .sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE,
            .swapchainCount = 1,
            .pTimes = &time,
        };
        const VkPresentInfoKHR present{
            .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .pNext = s.chain.display_timing ? &times : nullptr,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores = &ready,
            .swapchainCount = 1,
            .pSwapchains = &s.chain.swapchain,
            .pImageIndices = &image,
        };
        const VkResult r = s.vk.vkQueuePresentKHR(s.host.queue, &present);
        // Out of date or the surface lost: the real present gets the same answer and recreates.
        return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    };
    // Swapchain images of our own for this real frame, without waiting (none free: the queue is full).
    uint32_t acquired = 0;
    const auto acquire = [&](uint32_t& index) {
        if (acquired >= slot.acquired.size()) return false;
        const VkResult r = s.vk.vkAcquireNextImageKHR(dev, s.chain.swapchain, 0, slot.acquired[acquired],
                                                      VK_NULL_HANDLE, &index);
        if ((r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) || index >= s.images.size()) return false;
        ++acquired;
        return true;
    };

    // 3. The generated frames, each into `repeat` images of its own, presented in order.
    bool host_waited = false, shown_ok = true;
    for (uint32_t g = 0; g < count; ++g) {
        const int fd = res.gpu_synced ? res.out_ready_fd[g] : -1;
        std::array<uint32_t, kMaxPresents> targets{};
        std::array<VkSemaphore, kMaxPresents + 1> gwaits{};
        uint32_t n_targets = 0, n_gwaits = 0;
        while (shown_ok && n_targets < repeat && acquire(targets[n_targets])) {
            gwaits[n_gwaits++] = slot.acquired[acquired - 1];
            ++n_targets;
        }
        if (n_targets == 0) {
            if (fd >= 0) close(fd);
            ++s.st_gen_missed;
            continue;
        }
        if (fd >= 0) {
            if (s.sync_fd && ImportFd(s, slot.gen_ready[g], fd)) {
                gwaits[n_gwaits++] = slot.gen_ready[g];
            } else {
                if (!s.sync_fd) close(fd);
                if (!host_waited) {
                    s.lib.wait(c.id, 500'000'000ull); // the whole batch: once
                    host_waited = true;
                }
            }
        }
        const VkCommandBuffer gcb = slot.gen_cb[g];
        s.vk.vkBeginCommandBuffer(gcb, &begin);
        std::array<VkImageMemoryBarrier, kMaxPresents + 1> bar{};
        bar[0] = Barrier(c.out_img[g], 0, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL, family);
        for (uint32_t t = 0; t < n_targets; ++t) {
            bar[1 + t] = Barrier(s.images[targets[t]], 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        }
        s.vk.vkCmdPipelineBarrier(gcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                  nullptr, 1 + n_targets, bar.data());
        for (uint32_t t = 0; t < n_targets; ++t) {
            CopyImage(s, gcb, c.out_img[g], s.images[targets[t]]);
        }
        bar[0] = Barrier(c.out_img[g], VK_ACCESS_TRANSFER_READ_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_IMAGE_LAYOUT_GENERAL, family, VK_QUEUE_FAMILY_EXTERNAL);
        for (uint32_t t = 0; t < n_targets; ++t) {
            bar[1 + t] = Barrier(s.images[targets[t]], VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        }
        s.vk.vkCmdPipelineBarrier(gcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                                  nullptr, 0, nullptr, 1 + n_targets, bar.data());
        if (s.queries) {
            s.vk.vkCmdWriteTimestamp(gcb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.queries, q_base + 1 + g);
        }
        s.vk.vkEndCommandBuffer(gcb);
        std::array<VkPipelineStageFlags, kMaxPresents + 1> gstages{};
        gstages.fill(VK_PIPELINE_STAGE_TRANSFER_BIT);
        std::array<VkSemaphore, kMaxPresents> gsignals{};
        for (uint32_t t = 0; t < n_targets; ++t) gsignals[t] = s.gen_shown[targets[t]];
        const VkSubmitInfo gsubmit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = n_gwaits,
            .pWaitSemaphores = gwaits.data(),
            .pWaitDstStageMask = gstages.data(),
            .commandBufferCount = 1,
            .pCommandBuffers = &gcb,
            .signalSemaphoreCount = n_targets,
            .pSignalSemaphores = gsignals.data(),
        };
        if (s.vk.vkQueueSubmit(s.host.queue, 1, &gsubmit, slot.gen_fence[g]) != VK_SUCCESS) {
            Log("generated frame not submitted: off for this session");
            s.ctx_state.store(-1, std::memory_order_release);
            shown_ok = false; // its images stay acquired; the session's frame generation ends here
            continue;
        }
        slot.gen_pending[g] = true;
        if (s.queries) slot.gens_timed = g + 1;
        for (uint32_t t = 0; t < n_targets && shown_ok; ++t) {
            shown_ok = present_one(targets[t], s.gen_shown[targets[t]]);
            if (shown_ok && t > 0) ++s.st_repeats;
        }
        if (shown_ok) {
            ++s.st_gen;
            ov_generated.fetch_add(1, std::memory_order_relaxed); // the overlays' "30/60 FPS", "FG x2"
            ov_mult.store(count + 1, std::memory_order_relaxed);
        }
    }

    // 4. The real frame's repeats: copies of it in images of their own, presented before it (the same picture).
    // This submission also releases the real present: it reads the frame's image, which is not shown meanwhile.
    if (repeat > 1) {
        std::array<uint32_t, kMaxPresents> targets{};
        std::array<VkSemaphore, kMaxPresents> rwaits{};
        uint32_t n_targets = 0;
        while (shown_ok && n_targets < repeat - 1 && acquire(targets[n_targets])) {
            rwaits[n_targets] = slot.acquired[acquired - 1];
            ++n_targets;
        }
        const VkCommandBuffer rcb = slot.repeat_cb;
        s.vk.vkBeginCommandBuffer(rcb, &begin);
        std::array<VkImageMemoryBarrier, kMaxPresents + 1> bar{};
        bar[0] = Barrier(frame, 0, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        for (uint32_t t = 0; t < n_targets; ++t) {
            bar[1 + t] = Barrier(s.images[targets[t]], 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        }
        s.vk.vkCmdPipelineBarrier(rcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                  nullptr, 1 + n_targets, bar.data());
        const VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const VkImageCopy region{layer, {0, 0, 0}, layer, {0, 0, 0}, {c.extent.width, c.extent.height, 1}};
        for (uint32_t t = 0; t < n_targets; ++t) { // swapchain to swapchain: the same format, a plain copy
            s.vk.vkCmdCopyImage(rcb, frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.images[targets[t]],
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
        bar[0] = Barrier(frame, VK_ACCESS_TRANSFER_READ_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        for (uint32_t t = 0; t < n_targets; ++t) {
            bar[1 + t] = Barrier(s.images[targets[t]], VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        }
        s.vk.vkCmdPipelineBarrier(rcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                                  nullptr, 0, nullptr, 1 + n_targets, bar.data());
        s.vk.vkEndCommandBuffer(rcb);
        std::array<VkPipelineStageFlags, kMaxPresents> rstages{};
        rstages.fill(VK_PIPELINE_STAGE_TRANSFER_BIT);
        std::array<VkSemaphore, kMaxPresents + 1> rsignals{s.real_ready[image_index]};
        for (uint32_t t = 0; t < n_targets; ++t) rsignals[1 + t] = s.gen_shown[targets[t]];
        const VkSubmitInfo rsubmit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = n_targets,
            .pWaitSemaphores = rwaits.data(),
            .pWaitDstStageMask = rstages.data(),
            .commandBufferCount = 1,
            .pCommandBuffers = &rcb,
            .signalSemaphoreCount = 1 + n_targets,
            .pSignalSemaphores = rsignals.data(),
        };
        if (s.vk.vkQueueSubmit(s.host.queue, 1, &rsubmit, slot.repeat_fence) != VK_SUCCESS) {
            Log("repeats not submitted: off for this session");
            s.ctx_state.store(-1, std::memory_order_release);
        } else {
            slot.repeat_pending = true;
            for (uint32_t t = 0; t < n_targets && shown_ok; ++t) {
                shown_ok = present_one(targets[t], s.gen_shown[targets[t]]);
                if (shown_ok) ++s.st_repeats;
            }
        }
    }

    out->wait = s.real_ready[image_index];
    out->desired_ns = 0;
    out->present_id = s.chain.display_timing ? ++s.issued_id : 0;
    s.st_hook_ms += (NowNs() - t0) / 1e6;
    return true;
}

} // namespace B4sFramegen

extern "C" void b4s_framegen_totals(B4sFramegenTotals* out) {
    out->generated = ov_generated.load(std::memory_order_relaxed);
    out->gen_us = ov_gen_us.load(std::memory_order_relaxed);
    out->gen_timed = ov_gen_timed.load(std::memory_order_relaxed);
    out->mult = ov_mult.load(std::memory_order_relaxed);
}

#else // not Android: frame generation is an Android feature (AHardwareBuffer, sync files)

namespace B4sFramegen {
bool Wanted() {
    return false;
}
void SetDeviceSupport(bool, bool) {}
uint32_t ExtraImages() {
    return 0;
}
void OnSwapchain(const Host&, const Chain&) {}
void OnSwapchainDestroyed() {}
void Shutdown() {}
bool BeforePresent(uint32_t, VkSemaphore, uint32_t, RealPresent*) {
    return false;
}
} // namespace B4sFramegen

extern "C" void b4s_framegen_totals(B4sFramegenTotals* out) {
    *out = B4sFramegenTotals{};
}

#endif
