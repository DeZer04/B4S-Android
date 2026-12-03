// B4S M2 (docs/research/ndraw-native-design.md §16): a cache of descriptor sets for set 0 of LIFT's API-slot
// layout (docs/research/shader-offline.md "M2: the API-slot layout"), sampled images and samplers, shared by the
// nDraw front end and the PM4 path (GPU wires Pipeline::BindResources to it behind a toggle).
// Interface reviewed with GPU (2026-12-03). The logic is in bbport_desc_cache.cpp (free of the renderer, unit-tested
// with a fake Backend: tools/ndraw/test/test_desc_cache.cpp); the Vulkan Backend in bbport_desc_cache_vk.cpp.
//
// Rules agreed with GPU:
//   - Only sampled images and samplers go into a cached set. Storage (written) images, feedback-loop /
//     GENERAL-layout images and a depth target sampled while attached stay in push set 1.
//   - Views and samplers are identified by a 64-bit serial their creator assigns from one global counter
//     (NextSerial) when it creates them: TextureCache (also its samplers: they are garbage-collected, so a handle
//     value can come back for another sampler), SceneTargets proxies, upscaler redirects, FSR output,
//     NullResources. A creator that is missed costs a cache miss, never a wrong hit; no destruction hooks.
//   - The key is (layout, per slot: binding, serial, image layout): the same view is sampled in more than one
//     image layout (a depth view in DEPTH_STENCIL_READ_ONLY and others).
//   - A slot with serial 0 makes the set a one-shot: written, kept out of the map, retired like the others.
//   - A set is written (Backend::Write) inside Get, on the owner thread, before any bind of it is recorded, and
//     never written again until it is retired.
//   - Retirement keys on the tick of the submission the bind was recorded into (Scheduler::CurrentTick() at record
//     time): a retired set is rewritten only once completed_tick has reached its last record tick.
//   - One owner thread at a time: the GPU command thread (or stage B with BB_DRAW_PIPE=1). No locks inside.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include <vulkan/vulkan.h>

namespace BbDescCache {

/// The next serial: creators of image views and samplers call it once per object (never reuse one; 0 is "none").
inline std::uint64_t NextSerial() {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

/// A sampled image at a set-0 binding (LIFT: stage·64 + slot; unnamed ones stage·64 + 48 + n).
struct ImageSlot {
    std::uint32_t binding;
    VkImageView view;
    VkImageLayout layout;
    std::uint64_t serial; // the view's NextSerial(); 0: the set is a one-shot
};
/// A sampler at a set-0 binding (stage·64 + 32 + slot).
struct SamplerSlot {
    std::uint32_t binding;
    VkSampler sampler;
    std::uint64_t serial; // the sampler's NextSerial(); 0: the set is a one-shot
};

/// A set Get returned: reuse it with Touch while nothing changed (no hashing).
struct Handle {
    VkDescriptorSet set = VK_NULL_HANDLE;
    std::uint32_t entry = ~0u;
};

/// What the cache asks of Vulkan (bbport_desc_cache_vk.cpp; a fake in the unit test).
class Backend {
public:
    virtual ~Backend() = default;
    /// A pool for `sets` sets of `sampled_images` and `samplers` descriptors each.
    virtual VkDescriptorPool CreatePool(std::uint32_t sets, std::uint32_t sampled_images, std::uint32_t samplers) = 0;
    /// A set of `layout` from `pool`; VK_NULL_HANDLE when the pool is full.
    virtual VkDescriptorSet Allocate(VkDescriptorPool pool, VkDescriptorSetLayout layout) = 0;
    virtual void Write(VkDescriptorSet set, std::span<const ImageSlot> images, std::span<const SamplerSlot> samplers) = 0;
    virtual void DestroyPool(VkDescriptorPool pool) = 0;
};
/// The Vulkan backend for `device` (bbport_desc_cache_vk.cpp).
std::unique_ptr<Backend> MakeVulkanBackend(VkDevice device);

class Cache {
public:
    explicit Cache(Backend& backend);
    ~Cache();
    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;

    /// Once per set-0 layout, before its first Get: the descriptor counts of one set (pool blocks are per layout,
    /// sized from them; `sets_per_block` sets per block).
    void RegisterLayout(VkDescriptorSetLayout layout, std::uint32_t sampled_images, std::uint32_t samplers,
                        std::uint32_t sets_per_block = 256);

    /// A set of `layout` holding these images and samplers (each span sorted by binding, no binding twice: checked in
    /// debug builds). `hash`: the key's hash if the caller has it, 0 to compute it. A hit moves the set's last use to
    /// `record_tick`; a miss (or a one-shot) takes a retired set of that layout or a new one and writes it. Returns
    /// a null handle only when the layout was not registered or the backend cannot allocate.
    Handle Get(VkDescriptorSetLayout layout, std::span<const ImageSlot> images, std::span<const SamplerSlot> samplers,
               std::uint64_t record_tick, std::uint64_t hash = 0);

    /// The same set bound again (the caller's memo says nothing changed): only its last use moves.
    void Touch(Handle handle, std::uint64_t record_tick);

    /// Sets whose last record tick is at or before `completed_tick` become reusable for any key of their layout: a
    /// one-shot at once, a cached one after `keep_ticks` ticks without use (it leaves the map). Ticks are
    /// submissions, not frames (with BB_EARLY_SUBMIT about 4-7 a frame): keep_ticks bounds churn, safety comes from
    /// completed_tick.
    void Retire(std::uint64_t completed_tick, std::uint64_t keep_ticks = 64);

    /// For the stats window (counts since the last call; alive is current). Sets: allocated new from a pool, reused
    /// (a retired one taken again), retired (made reusable).
    struct Stats {
        std::uint64_t hits, misses, one_shots, touches, alive, written, allocated, reused, retired;
    };
    Stats TakeStats();

private:
    struct Entry {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        std::uint64_t hash = 0, last_tick = 0;
        std::vector<std::uint64_t> key;
        bool alive = false, cached = false;
    };
    struct Layout {
        std::uint32_t images = 0, samplers = 0, per_block = 0;
        std::vector<VkDescriptorPool> pools;
        std::vector<VkDescriptorSet> free;
    };
    Backend& backend_;
    std::unordered_map<VkDescriptorSetLayout, Layout> layouts_;
    std::vector<Entry> entries_;
    std::vector<std::uint32_t> free_entries_;
    std::unordered_multimap<std::uint64_t, std::uint32_t> map_; // key hash -> entry
    Stats stats_{};
    std::uint64_t alive_ = 0;
};

} // namespace BbDescCache
