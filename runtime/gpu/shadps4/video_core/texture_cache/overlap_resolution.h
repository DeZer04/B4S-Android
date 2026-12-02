// SPDX-License-Identifier: GPL-2.0-or-later
// Basara 4 PC: TextureCache::FindImage's overlap resolution loop (tests/test_overlap_loop.cpp).
//
// Rule (cutscene double picture): the view FindImage returns
// describes where the request lies in the image it returns, whatever order the page table lists
// the overlapping images in. Before, the loop reset the view at every iteration and kept only the
// last iteration's: a request found at mip 1 of a chain was drawn into level 0 whenever a stale
// image in the same address range was listed after the chain (a random double picture).
//
// B4S, 2026-12-01: from razzconnect/basara4-native-pc (Razz), commit 2101b12 (the fix is its
// commit 3e2a466 of 2026-11-15), GPL-2.0-or-later. Taken without the render trace observation
// fields (legacy_*, found_*, KeptView/LostView): this tree has no render trace. The loop itself is
// unchanged.
#pragma once

#include <span>
#include <tuple>
#include <utility>

#include "common/types.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {

struct OverlapLoopResult {
    ImageId image_id{};
    s32 view_mip = -1;
    s32 view_slice = -1;
};

/// resolve(cache_id, merged_image_id) -> {image id, view mip, view slice}, as
/// TextureCache::ResolveOverlap: a later iteration resolves the cached image against the image
/// found so far (merged), so its -1 view means "no new location", never "level 0 of the request".
/// locate(image_id) -> {mip, slice} of the request in that image (ImageInfo::MipOf/SliceOf, as
/// ResolveOverlap's right overlap), or {-1, -1} when the request is not one of its subresources.
///
/// - An iteration that keeps the image (none returned, or the same image without a location)
///   keeps the request's location in it.
/// - An iteration that returns another image takes that image's location.
/// - The returned location is the request's own location in the final image when it is one of
///   its subresources; otherwise the location carried with the final image.
template <typename Resolve, typename Locate>
OverlapLoopResult RunOverlapLoop(std::span<const ImageId> image_ids, Resolve&& resolve,
                                 Locate&& locate) {
    OverlapLoopResult r;
    for (const ImageId cache_id : image_ids) {
        const auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
            resolve(cache_id, r.image_id);
        if (overlap_image_id &&
            (overlap_image_id != r.image_id || overlap_view_mip >= 0 || overlap_view_slice >= 0)) {
            r.image_id = overlap_image_id;
            r.view_mip = overlap_view_mip;
            r.view_slice = overlap_view_slice;
        }
    }
    if (r.image_id) {
        const auto [mip, slice] = locate(r.image_id);
        if (mip >= 0 && slice >= 0) {
            r.view_mip = mip;
            r.view_slice = slice;
        }
    }
    return r;
}

} // namespace VideoCore
