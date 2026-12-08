// SPDX-FileCopyrightText: Copyright 2026 B4S-Android
// SPDX-License-Identifier: GPL-2.0-or-later
//
// B4S B4S_TEX_MEM=auto|low|full (docs/research/mali-texture-memory.md): the low-memory texture mode.
// Drivers without BC hardware that accept BC formats anyway (Mesa PanVK on a Mali-G57, the "faux123"
// builds) keep such images decompressed, at 4-12x their size: a battle needed ~1.1 GB of images there
// for ~0.3 GB on an Adreno, and the phone swapped. In the low mode a BC texture only ever sampled with
// normalized coordinates, whose largest side is at least B4S_TEX_MEM_MIN (1024), is made without its top
// mip level(s): the Vulkan image's level 0 is the guest's level `skip`. A shader then reads the next
// level down: up close a little blurrier, never sharper (no aliasing). Everything about guest memory
// (ImageInfo, tracking, overlaps, the upload's source) keeps the guest's description; only the Vulkan
// image, its views, its barriers and the uploads into it use host levels (Image::mip_skip). An image
// that is wanted otherwise (written by the GPU, a render or storage target, texel loads or size queries,
// a copy) is replaced by a full one first (TextureCache::PromoteImage).
//
// B4S, 2026-12-08: B4S_BC_TRANSCODE=auto|off|eac|etc2|all|<list> (docs/research/mali-bc-transcode-2026-12-08.md):
// the same drivers keep BC decompressed but sample EAC and ETC2 in hardware. A BC texture only ever sampled with
// normalized coordinates, in its own format, gets an image in EAC/ETC2 instead (BC4/BC5 -> EAC R11/RG11, BC1 ->
// ETC2 RGB8A1, BC2/BC3/BC7 -> ETC2 RGBA8): the same bytes per 4x4 block, so the upload's copy regions stay the
// guest's, and TileManager::TranscodeImage converts the detiled blocks on the GPU before each upload. Such an image
// is, like a reduced one, never GPU-written, copied, read back or bound as a target or in another format
// (Image::SampledOnly, TextureCache::PromoteImage).
//
// B4S, 2026-12-09: B4S_XCLIPSE_BC=auto|off (docs/research/xclipse-bc-2026-12-09.md, bc_create.h): BC formats the
// driver refuses with the flags guest images are made with. auto (default) changes nothing where the driver takes
// them; where it refuses a BC format:
// - and can still sample and copy it (radv-xclipse: BC4-BC7, which it decodes itself), the image is made with fewer
//   flags it takes (no storage, no extended usage, no block texel views: Image::bc_plain);
// - and cannot sample it at all (Samsung's Xclipse driver: BC4-BC7), B4S_BC_TRANSCODE=auto makes it EAC/ETC2 for
//   every texture binding in its own format (texel loads and size queries too), and an image of it made in BC while
//   its transcode shader was not ready yet is made again in EAC/ETC2 once it is (TextureCache::FindImage).
// off: the images are made with the refused flags as before.
#pragma once

#include <algorithm>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/bc_create.h"

namespace Vulkan {
class Instance;
}

namespace VideoCore {
struct ImageInfo;
}

namespace VideoCore::TexMem {

/// Top levels to leave out of a texture of width x height with `levels` levels: none when its largest
/// side is below `min_side`, else one, and more while the largest side is still above `cap_side`. At
/// least one level is always kept.
constexpr u32 SkipLevels(u32 width, u32 height, u32 levels, u32 min_side, u32 cap_side) {
    const u32 side = std::max(width, height);
    if (levels < 2 || min_side == 0 || side < min_side) {
        return 0;
    }
    u32 skip = 1;
    while (skip + 1 < levels && (side >> skip) > cap_side) {
        ++skip;
    }
    return std::min(skip, levels - 1);
}

struct LevelRange {
    u32 base;
    u32 count;
};

/// The host levels of guest levels [base, base + count) of an image made without its top `skip`
/// levels (`host_levels` left). Guest levels above the kept ones read the largest kept level (host 0):
/// a view of the guest's level 0 alone shows the guest's level `skip`.
constexpr LevelRange HostLevelRange(u32 base, u32 count, u32 skip, u32 host_levels) {
    if (host_levels == 0) {
        return {0, 0};
    }
    const u32 last = base + std::max(count, 1u) - 1;
    const u32 host_base = std::min(base > skip ? base - skip : 0u, host_levels - 1);
    const u32 host_last = std::min(std::max(last > skip ? last - skip : 0u, host_base), host_levels - 1);
    return {host_base, host_last - host_base + 1};
}

/// An image view's minimum LOD (absolute levels, VK_EXT_image_view_min_lod) in host levels.
constexpr float HostMinLod(float min_lod, u32 skip) {
    return min_lod > float(skip) ? min_lod - float(skip) : 0.0f;
}

/// The mode, the driver probe and one log line (B4S_TEX_MEM, B4S_TEX_MEM_MIN, B4S_TEX_MEM_CAP).
/// The texture cache calls it once, before it makes any guest image.
void Init(const Vulkan::Instance& instance);

/// The low mode is on.
bool Low();

/// Top levels a new image made for a plain sampled binding leaves out (0: all of them); only 2D BC
/// textures with one layer and a mip chain qualify.
u32 SkipFor(const ImageInfo& info);

/// Accounting, driver sizes: a reduced image was made or freed (`full_bytes`: its size with every
/// level, `bytes`: its size), or one was replaced by a full image (`why`: what needed it).
void NoteMade(u64 full_bytes, u64 bytes);
void NoteFreed(u64 full_bytes, u64 bytes);
void NotePromoted(const ImageInfo& info, const char* why);

/// B4S, 2026-12-08 (B4S_BC_TRANSCODE): the Vulkan format a new image made for a plain sampled binding gets in place
/// of its guest BC format, or eUndefined (no transcode: the mode is off for that format, the driver lacks the EAC/
/// ETC2 format, or the image is not a single-sample 2D (array) BC texture).
vk::Format TranscodeFor(const ImageInfo& info);

/// The transcode is on for at least one BC format.
bool TranscodeOn();

/// B4S, 2026-12-08 (docs/research/permanent-freeze-2026-12-08.md): the guest BC format is transcoded at all (the mode
/// and the driver's EAC/ETC2 formats: TranscodeFor's format part), so its shader is made ahead of use.
bool TranscodesFormat(vk::Format format);

/// Accounting, driver sizes: a transcoded image was made or freed (`bc_bytes`: the same image's size in its BC
/// format, 0 when the driver has no BC; `bytes`: its size), replaced by a BC image (`why`: what needed it), or
/// uploaded (`blocks` 4x4 blocks transcoded).
void NoteTranscodeMade(u64 bc_bytes, u64 bytes);
void NoteTranscodeFreed(u64 bc_bytes, u64 bytes);
void NoteTranscodePromoted(const ImageInfo& info, const char* why);
void NoteTranscodeUpload(u64 blocks);

/// B4S, 2026-12-09: B4S_XCLIPSE_BC is not off (read once, from the environment).
bool XclipseBcOn();

/// B4S, 2026-12-09 (B4S_XCLIPSE_BC): `format` is a BC format the driver cannot sample, and the transcode makes it
/// EAC/ETC2 (TranscodeFor): every texture binding of it in its own format takes a transcoded image.
bool MustTranscode(vk::Format format);

/// B4S, 2026-12-09 (B4S_XCLIPSE_BC): a BC image refused with the usual flags (`flags`, `usage`) was made as `choice`
/// (Plain, or Refused: as asked); `sampleable`: the driver samples the format at all. Logged once per format and
/// image type.
void NoteBcCreate(vk::Format format, vk::ImageType type, vk::ImageCreateFlags flags, vk::ImageUsageFlags usage,
                  const BcCreate::Choice& choice, bool sampleable);

/// B4S, 2026-12-09 (B4S_XCLIPSE_BC): a BC image made in a format the driver refuses with every flag set it was asked
/// (not transcoded): counted, the first ones logged.
void NoteBcRefusedImage(const ImageInfo& info);

/// B4S, 2026-12-09 (B4S_XCLIPSE_BC): an image of a format MustTranscode made in BC (its transcode shader was not
/// ready) made again in EAC/ETC2: counted, the first ones logged.
void NoteBcRemade(const ImageInfo& info);

/// Once a second from the texture collector: a line every 10 s while the low mode or the transcode is on.
void Report(u64 second);

} // namespace VideoCore::TexMem
