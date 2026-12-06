// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06 (BB_TBR_DISCARD=1): depth and stencil stores that nothing reads, learned per pass
// and stored with VK_ATTACHMENT_STORE_OP_DONT_CARE. docs/research/gpu-time.md.
//
// The store op is fixed when a pass begins, and whether a later pass, sample or copy reads what the
// pass stored is only known later. The PM4 path cannot look ahead, so this learns it: each pass on a
// depth image is keyed by (image, view, its order among that image's passes in the frame). The fate
// of what a pass stored is the next thing that happens to the image on the GPU command thread:
//   - a pass that clears the aspect (LOAD_OP_CLEAR): the stored contents were dead;
//   - a pass that loads it (LOAD, a pass begun again, a resumed one), or any access that is not a
//     depth attachment access (sampled, copied, cleared or downloaded: Runtime::Transit): read.
// A key whose store was dead in `Threshold` frames in a row is stored DONT_CARE from then on. A read
// of contents stored DONT_CARE (the frame's pattern changed) is counted as a "late read" and blocks
// that key for the rest of the run: that frame may have drawn with undefined depth (one frame).
// Only depth and stencil: colour targets are what later passes sample.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <unordered_map>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::Tbr {

class DiscardPredictor {
public:
    /// Consecutive frames a key's store must be dead before it is skipped (~2 s at 30 fps).
    static constexpr u16 Threshold = 60;

    struct Decision {
        bool depth = false;   ///< store the depth aspect DONT_CARE
        bool stencil = false; ///< store the stencil aspect DONT_CARE
    };

    /// The depth attachment's view belongs to `image` (the rasterizer, before BeginRendering).
    /// Proxy and redirected views are not noted: their passes keep STORE.
    void NoteView(vk::ImageView view, vk::Image image) {
        std::scoped_lock lock{mutex};
        if (views.size() > 4096) {
            views.clear();
        }
        views[VkImageView(view)] = VkImage(image);
    }

    /// A pass begins with depth attachment `view`. Resolves what the image's last pass stored and
    /// returns this pass's store decision. `depth_clear`/`stencil_clear`: the aspect is begun with
    /// LOAD_OP_CLEAR (false for LOAD, a resumed pass included).
    Decision OnBegin(vk::ImageView view, bool has_depth, bool has_stencil, bool depth_clear,
                     bool stencil_clear, u32 frame) {
        std::scoped_lock lock{mutex};
        const auto found = views.find(VkImageView(view));
        if (found == views.end()) {
            ++window.unknown;
            return {};
        }
        const VkImage image = found->second;
        ImageState& state = images[image];
        if (state.depth_pending && has_depth) {
            Resolve(state, true, depth_clear ? Fate::Dead : Fate::Load);
        }
        if (state.stencil_pending && has_stencil) {
            Resolve(state, false, stencil_clear ? Fate::Dead : Fate::Load);
        }
        if (state.frame != frame) {
            state.frame = frame;
            state.occurrence = 0;
        }
        const Key key{image, VkImageView(view), state.occurrence++};
        Entry& entry = keys[key];
        if (frame - entry.last_frame > 2) {
            entry.depth_dead = entry.stencil_dead = 0; // not seen for a while: learn again
        }
        entry.last_frame = frame;
        Decision decision;
        decision.depth = has_depth && !entry.depth_blocked && entry.depth_dead >= Threshold;
        decision.stencil = has_stencil && !entry.stencil_blocked && entry.stencil_dead >= Threshold;
        state.key = key;
        state.depth_pending = has_depth;
        state.stencil_pending = has_stencil;
        state.depth_discarded = decision.depth;
        state.stencil_discarded = decision.stencil;
        window.depth_stores += has_depth ? 1 : 0;
        window.stencil_stores += has_stencil ? 1 : 0;
        window.depth_discarded += decision.depth ? 1 : 0;
        window.stencil_discarded += decision.stencil ? 1 : 0;
        return decision;
    }

    /// `image` is accessed other than as a depth attachment (Runtime::Transit): what its last pass
    /// stored is read.
    void OnRead(vk::Image image) {
        std::scoped_lock lock{mutex};
        const auto found = images.find(VkImage(image));
        if (found == images.end()) {
            return;
        }
        ImageState& state = found->second;
        if (state.depth_pending) {
            Resolve(state, true, Fate::Read);
        }
        if (state.stencil_pending) {
            Resolve(state, false, Fate::Read);
        }
    }

    /// Prints the "TBR: BB_TBR_DISCARD" line every 5 s (the GPU command thread, at a pass begin).
    void Report(u32 frame) {
        std::scoped_lock lock{mutex};
        const auto now = std::chrono::steady_clock::now();
        if (!window_started) {
            window_started = true;
            window = Window{};
            window.frame = frame;
            window.since = now;
            return;
        }
        if (now - window.since < std::chrono::seconds(5)) {
            return;
        }
        const double frames = std::max<u32>(frame - window.frame, 1);
        const auto pf = [&](u64 n) { return double(n) / frames; };
        u64 learned = 0, blocked = 0;
        for (const auto& [key, entry] : keys) {
            learned += (entry.depth_dead >= Threshold || entry.stencil_dead >= Threshold) ? 1 : 0;
            blocked += (entry.depth_blocked || entry.stencil_blocked) ? 1 : 0;
        }
        std::printf("TBR: BB_TBR_DISCARD per frame: depth stores %.1f, stored DONT_CARE %.1f "
                    "(stencil %.1f of %.1f); what was stored then: dead (cleared next) %.1f, read "
                    "by a load %.1f, read by a sample/copy %.1f; late reads after DONT_CARE %.2f "
                    "(%llu in the run: frames that may have used undefined depth); passes on an "
                    "unknown view %.1f; keys %zu, %llu learned, %llu blocked\n",
                    pf(window.depth_stores), pf(window.depth_discarded),
                    pf(window.stencil_discarded), pf(window.stencil_stores), pf(window.dead),
                    pf(window.loads), pf(window.reads), pf(window.late),
                    static_cast<unsigned long long>(late_total), pf(window.unknown), keys.size(),
                    static_cast<unsigned long long>(learned),
                    static_cast<unsigned long long>(blocked));
        std::fflush(stdout);
        window = Window{};
        window.frame = frame;
        window.since = now;
        // Images and keys not seen for a minute (freed images; handles may be reused).
        if (keys.size() > 2048) {
            std::erase_if(keys, [&](const auto& item) { return frame - item.second.last_frame > 1800; });
        }
        if (images.size() > 1024) {
            std::erase_if(images, [&](const auto& item) { return frame - item.second.frame > 1800; });
        }
    }

private:
    enum class Fate { Dead, Load, Read };

    struct Key {
        VkImage image;
        VkImageView view;
        u32 occurrence;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key& key) const noexcept {
            const u64 a = reinterpret_cast<u64>(key.image);
            const u64 b = reinterpret_cast<u64>(key.view);
            return size_t((a * 0x9E3779B97F4A7C15ull) ^ (b * 0xC2B2AE3D27D4EB4Full) ^
                          (u64(key.occurrence) << 1));
        }
    };
    struct Entry {
        u16 depth_dead = 0;   ///< frames in a row the stored depth was dead
        u16 stencil_dead = 0;
        bool depth_blocked = false; ///< read after a DONT_CARE store: never skipped again
        bool stencil_blocked = false;
        u32 last_frame = 0;
    };
    struct ImageState {
        Key key{};
        u32 frame = ~0u;
        u32 occurrence = 0;
        bool depth_pending = false; ///< what the last pass stored has no fate yet
        bool stencil_pending = false;
        bool depth_discarded = false; ///< ... and it was stored DONT_CARE
        bool stencil_discarded = false;
    };
    struct Window {
        u64 depth_stores = 0, stencil_stores = 0, depth_discarded = 0, stencil_discarded = 0;
        u64 dead = 0, loads = 0, reads = 0, late = 0, unknown = 0;
        u32 frame = 0;
        std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    };

    void Resolve(ImageState& state, bool depth, Fate fate) {
        bool& pending = depth ? state.depth_pending : state.stencil_pending;
        const bool discarded = depth ? state.depth_discarded : state.stencil_discarded;
        pending = false;
        const auto found = keys.find(state.key);
        if (found == keys.end()) {
            return;
        }
        Entry& entry = found->second;
        u16& dead = depth ? entry.depth_dead : entry.stencil_dead;
        if (fate == Fate::Dead) {
            dead = dead < 0xffff ? dead + 1 : dead;
            window.dead += depth ? 1 : 0;
            return;
        }
        dead = 0;
        (fate == Fate::Load ? window.loads : window.reads) += depth ? 1 : 0;
        if (discarded) {
            (depth ? entry.depth_blocked : entry.stencil_blocked) = true;
            ++window.late;
            if (++late_total <= 16) {
                std::printf("TBR: BB_TBR_DISCARD: %s of image %p (view %p, pass %u of the frame) "
                            "stored DONT_CARE was then %s; that key keeps STORE from now on\n",
                            depth ? "depth" : "stencil", static_cast<void*>(state.key.image),
                            static_cast<void*>(state.key.view), state.key.occurrence,
                            fate == Fate::Load ? "loaded by a pass" : "sampled or copied");
            }
        }
    }

    std::mutex mutex;
    std::unordered_map<VkImageView, VkImage> views;
    std::unordered_map<VkImage, ImageState> images;
    std::unordered_map<Key, Entry, KeyHash> keys;
    Window window;
    bool window_started = false;
    u64 late_total = 0;
};

} // namespace Vulkan::Tbr
