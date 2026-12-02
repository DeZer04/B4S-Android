// B4S M2 (docs/research/ndraw-native-design.md §16): a cache of descriptor sets for set 0 of LIFT's API-slot
// layout (docs/research/shader-offline.md "M2: the API-slot layout"), sampled images and samplers, shared by the
// nDraw front end and the PM4 path (GPU wires Pipeline::BindResources to it behind a toggle).
// INTERFACE (reviewed with GPU 2026-12-03); no implementation yet.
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
//   - A set is written (vkUpdateDescriptorSets) inside Get, on the owner thread, before any bind of it is recorded,
//     and never written again until it is retired.
//   - Retirement keys on the tick of the submission the bind was recorded into (Scheduler::CurrentTick() at record
//     time): a retired set is rewritten only once completed_tick has reached its last record tick.
//   - One owner thread at a time: the GPU command thread (or stage B with BB_DRAW_PIPE=1). No locks inside.
#pragma once

#include <atomic>
#include <cstdint>
#include <span>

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

class Cache {
public:
    explicit Cache(VkDevice device);
    ~Cache();

    /// Once per set-0 layout, before its first Get: the descriptor counts of one set (pool blocks are per layout,
    /// sized from them; `sets_per_block` sets per block).
    void RegisterLayout(VkDescriptorSetLayout layout, std::uint32_t sampled_images, std::uint32_t samplers,
                        std::uint32_t sets_per_block = 256);

    /// A set of `layout` holding these images and samplers (each span sorted by binding, no binding twice: checked in
    /// debug builds). `hash`: the key's hash if the caller has it, 0 to compute it. A hit moves the set's last use to
    /// `record_tick`; a miss (or a one-shot) takes a retired set of that layout or a new one and writes it.
    Handle Get(VkDescriptorSetLayout layout, std::span<const ImageSlot> images, std::span<const SamplerSlot> samplers,
               std::uint64_t record_tick, std::uint64_t hash = 0);

    /// The same set bound again (the caller's memo says nothing changed): only its last use moves.
    void Touch(Handle handle, std::uint64_t record_tick);

    /// Sets whose last record tick is at or before `completed_tick` and that were not used for `keep_ticks` ticks
    /// become reusable for any key of their layout (a cached one leaves the map). Ticks are submissions, not frames
    /// (with BB_EARLY_SUBMIT about 4-7 a frame): keep_ticks bounds reuse churn, safety comes from completed_tick.
    void Retire(std::uint64_t completed_tick, std::uint64_t keep_ticks = 64);

    /// For the stats window.
    struct Stats {
        std::uint64_t hits, misses, one_shots, touches, alive, written;
    };
    Stats TakeStats();
};

} // namespace BbDescCache
