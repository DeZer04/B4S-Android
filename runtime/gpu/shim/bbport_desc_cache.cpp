// B4S M2: the descriptor-set cache's logic (bbport_desc_cache.h). No renderer types: the Vulkan calls go through
// Backend (bbport_desc_cache_vk.cpp), so tools/ndraw/test/test_desc_cache.cpp runs it with a fake.
#include "bbport_desc_cache.h"

#include <algorithm>
#include <cassert>

namespace BbDescCache {
namespace {

std::uint64_t Mix(std::uint64_t h, std::uint64_t v) {
    h ^= v;
    h *= 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

// The key: per image (binding, serial, layout), then per sampler (binding | 1 << 63, serial).
bool MakeKey(std::span<const ImageSlot> images, std::span<const SamplerSlot> samplers, std::vector<std::uint64_t>& key) {
    key.clear();
    bool cacheable = true;
    for (const ImageSlot& s : images) {
        key.push_back(std::uint64_t(s.binding) | std::uint64_t(std::uint32_t(s.layout)) << 32);
        key.push_back(s.serial);
        cacheable &= s.serial != 0;
    }
    for (const SamplerSlot& s : samplers) {
        key.push_back(std::uint64_t(s.binding) | (1ull << 63));
        key.push_back(s.serial);
        cacheable &= s.serial != 0;
    }
    return cacheable;
}

#ifndef NDEBUG
template <typename T>
bool SortedUnique(std::span<const T> slots) {
    for (std::size_t i = 1; i < slots.size(); ++i) {
        if (slots[i].binding <= slots[i - 1].binding) {
            return false;
        }
    }
    return true;
}
#endif

} // namespace

Cache::Cache(Backend& backend) : backend_{backend} {}

Cache::~Cache() {
    for (auto& [layout, data] : layouts_) {
        for (VkDescriptorPool pool : data.pools) {
            backend_.DestroyPool(pool);
        }
    }
}

void Cache::RegisterLayout(VkDescriptorSetLayout layout, std::uint32_t sampled_images, std::uint32_t samplers,
                           std::uint32_t sets_per_block) {
    Layout& data = layouts_[layout];
    data.images = sampled_images;
    data.samplers = samplers;
    data.per_block = std::max<std::uint32_t>(sets_per_block, 1);
}

Handle Cache::Get(VkDescriptorSetLayout layout, std::span<const ImageSlot> images,
                  std::span<const SamplerSlot> samplers, std::uint64_t record_tick, std::uint64_t hash) {
    assert(SortedUnique(images) && SortedUnique(samplers));
    thread_local std::vector<std::uint64_t> key;
    const bool cacheable = MakeKey(images, samplers, key);
    if (cacheable) {
        if (!hash) {
            hash = Mix(reinterpret_cast<std::uint64_t>(layout), key.size());
            for (const std::uint64_t k : key) {
                hash = Mix(hash, k);
            }
        }
        const auto [begin, end] = map_.equal_range(hash);
        for (auto it = begin; it != end; ++it) {
            Entry& e = entries_[it->second];
            if (e.layout == layout && e.key == key) {
                e.last_tick = std::max(e.last_tick, record_tick);
                ++stats_.hits;
                return {e.set, it->second};
            }
        }
    }
    const auto found = layouts_.find(layout);
    if (found == layouts_.end()) {
        return {};
    }
    Layout& data = found->second;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!data.free.empty()) {
        set = data.free.back();
        data.free.pop_back();
        ++stats_.reused;
    } else {
        if (!data.pools.empty()) {
            set = backend_.Allocate(data.pools.back(), layout);
        }
        if (!set) { // a new block
            const VkDescriptorPool pool = backend_.CreatePool(data.per_block, data.images, data.samplers);
            if (!pool) {
                return {};
            }
            data.pools.push_back(pool);
            set = backend_.Allocate(pool, layout);
            if (!set) {
                return {};
            }
        }
        ++stats_.allocated;
    }
    backend_.Write(set, images, samplers);
    ++stats_.written;
    std::uint32_t index;
    if (!free_entries_.empty()) {
        index = free_entries_.back();
        free_entries_.pop_back();
    } else {
        index = std::uint32_t(entries_.size());
        entries_.emplace_back();
    }
    Entry& e = entries_[index];
    e.set = set;
    e.layout = layout;
    e.hash = hash;
    e.last_tick = record_tick;
    e.key = key;
    e.alive = true;
    e.cached = cacheable;
    ++alive_;
    if (cacheable) {
        map_.emplace(hash, index);
        ++stats_.misses;
    } else {
        ++stats_.one_shots;
    }
    return {set, index};
}

void Cache::Touch(Handle handle, std::uint64_t record_tick) {
    if (handle.entry < entries_.size() && entries_[handle.entry].alive) {
        Entry& e = entries_[handle.entry];
        e.last_tick = std::max(e.last_tick, record_tick);
        ++stats_.touches;
    }
}

void Cache::Retire(std::uint64_t completed_tick, std::uint64_t keep_ticks) {
    for (std::uint32_t index = 0; index < entries_.size(); ++index) {
        Entry& e = entries_[index];
        if (!e.alive || e.last_tick > completed_tick ||
            (e.cached && completed_tick - e.last_tick < keep_ticks)) {
            continue;
        }
        if (e.cached) {
            const auto [begin, end] = map_.equal_range(e.hash);
            for (auto it = begin; it != end; ++it) {
                if (it->second == index) {
                    map_.erase(it);
                    break;
                }
            }
        }
        layouts_[e.layout].free.push_back(e.set);
        ++stats_.retired;
        e.alive = false;
        e.key.clear();
        free_entries_.push_back(index);
        --alive_;
    }
}

Cache::Stats Cache::TakeStats() {
    Stats s = stats_;
    s.alive = alive_;
    stats_ = {};
    return s;
}

} // namespace BbDescCache
