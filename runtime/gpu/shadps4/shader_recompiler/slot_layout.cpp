// B4S (LIFT, 2026-12-03): the stage's descriptors under the API-slot layout (slot_layout.h).
#include "common/logging/log.h"
#include "common/serdes.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/slot_layout_compute.h"

namespace Shader {

namespace {

/// Where a sharp's first dword comes from: a user SGPR, or dword `dword` behind the pointer in user SGPR
/// `sgpr` (the SRT flatten pass's origins). False when it is an immediate, nested or dynamically indexed.
template <typename Fetch>
bool SharpOrigin(const Info& info, const Fetch& fetch, bool& in_sgpr, u32& sgpr, u32& dword) {
    if (!(fetch.load_mask & 1) || fetch.offsets[0] == UNKNOWN_LOCATION) {
        return false;
    }
    const u32 k = fetch.offsets[0];
    if (k < NUM_USER_DATA_REGS) {
        in_sgpr = true;
        sgpr = k;
        dword = 0;
        return true;
    }
    const u32 i = k - NUM_USER_DATA_REGS;
    if (i >= info.srt_origins.size()) {
        return false;
    }
    const SrtOrigin& o = info.srt_origins[i];
    if (o.depth != 1 || o.sgpr == 0xff || o.dword == 0xffff) {
        return false;
    }
    in_sgpr = false;
    sgpr = o.sgpr;
    dword = o.dword;
    return true;
}

} // namespace

bool ComputeSlotBindings(Info& info, const RuntimeInfo& runtime_info) {
    info.slot_bindings.clear();
    info.slot_layout_failed = false;
    const SlotLayout& layout = runtime_info.slot_layout;
    info.slot_iro_hash = layout.iro_hash;
    if (!layout.Enabled()) {
        return true;
    }
    const u32 stage = SlotStage(info.hw_stage);
    // set 1's free range (stage·32 + 16 + n) holds the per-draw descriptors no CB slot names: other
    // buffers and storage images; set 0's (stage·64 + 48 + n) the images and samplers no slot names
    u32 other1 = 0, other0 = 0;
    const auto find = [&](SlotClass cls, const auto& fetch) -> int {
        bool in_sgpr = false;
        u32 sgpr = 0, dword = 0;
        if (!SharpOrigin(info, fetch, in_sgpr, sgpr, dword)) {
            return -1;
        }
        return layout.FindSlot(cls, in_sgpr, sgpr, dword);
    };
    for (u32 i = 0; i < info.buffers.size(); ++i) {
        const auto& buffer = info.buffers[i];
        const bool guest = buffer.buffer_type == BufferType::Guest;
        const int cb = guest ? find(SlotClass::ConstBuffer, buffer.sharp_fetch) : -1;
        // a buffer in a resource slot (Buffer<>, RW buffers): named for the table, bound per draw
        const int res = guest && cb < 0 ? find(SlotClass::Texture, buffer.sharp_fetch) : -1;
        SlotBinding b{};
        b.set = 1;
        b.type = SlotDescriptor::StorageBuffer;
        b.count = 1;
        b.resource = u16(i);
        if (cb >= 0) {
            b.cls = SlotClass::ConstBuffer;
            b.slot = u8(cb);
            b.binding = u16(SlotCbBinding(stage, u32(cb)));
        } else {
            b.cls = res >= 0 ? SlotClass::Texture : SlotClass::OtherBuffer;
            b.slot = res >= 0 ? u8(res) : u8(0xff);
            b.binding = u16(SlotOtherBufferBinding(stage, other1++));
        }
        info.slot_bindings.push_back(b);
    }
    for (u32 i = 0; i < info.images.size(); ++i) {
        const auto& image = info.images[i];
        const int slot = find(SlotClass::Texture, image.sharp_fetch);
        SlotBinding b{};
        b.type = image.is_written ? SlotDescriptor::StorageImage : SlotDescriptor::SampledImage;
        b.count = u16(image.NumBindings(info));
        b.resource = u16(i);
        b.cls = slot >= 0 ? SlotClass::Texture : SlotClass::OtherImage;
        b.slot = slot >= 0 ? u8(slot) : u8(0xff);
        if (image.is_written) {
            // storage images are per-draw state (set 1), never in the cached set 0 (design §16)
            b.set = 1;
            b.binding = u16(SlotOtherBufferBinding(stage, other1));
            other1 += b.count;
        } else if (slot >= 0) {
            b.set = 0;
            b.binding = u16(SlotTextureBinding(stage, u32(slot)));
        } else {
            b.set = 0;
            b.binding = u16(SlotOtherImageBinding(stage, other0));
            other0 += b.count;
        }
        info.slot_bindings.push_back(b);
    }
    for (u32 i = 0; i < info.samplers.size(); ++i) {
        const auto& sampler = info.samplers[i];
        const int slot = find(SlotClass::Sampler, sampler.sharp_fetch);
        SlotBinding b{};
        b.set = 0;
        b.type = SlotDescriptor::Sampler;
        b.count = 1;
        b.resource = u16(i);
        if (slot >= 0) {
            b.cls = SlotClass::Sampler;
            b.slot = u8(slot);
            b.binding = u16(SlotSamplerBinding(stage, u32(slot)));
        } else {
            b.cls = SlotClass::OtherImage;
            b.slot = 0xff;
            b.binding = u16(SlotOtherImageBinding(stage, other0++));
        }
        info.slot_bindings.push_back(b);
    }
    // what the fixed numbering cannot hold: more than 16 unnamed descriptors in a set, a sampled image
    // with several descriptors in a texture slot (it would run into the next slot), more user data or
    // buffers than the stage's push windows, a tessellation hull stage (no number of its own), and two
    // resources in one binding (two sharps the IRO puts in the same slot)
    bool ok = other1 <= 16 && other0 <= 16 && info.ud_mask.NumRegs() <= SlotUdCount(stage) &&
              info.buffers.size() <= SlotBufOffsetCount(stage) && info.hw_stage != HwStage::Hull;
    for (size_t a = 0; a < info.slot_bindings.size() && ok; ++a) {
        const auto& x = info.slot_bindings[a];
        if (x.set == 0 && x.cls == SlotClass::Texture && x.count != 1) {
            ok = false;
        }
        for (size_t b = a + 1; b < info.slot_bindings.size() && ok; ++b) {
            const auto& y = info.slot_bindings[b];
            if (x.set == y.set && x.binding < y.binding + y.count && y.binding < x.binding + x.count) {
                ok = false;
            }
        }
    }
    if (!ok) {
        LOG_ERROR(Render_Recompiler,
                  "Shader {:#x}: does not fit the slot layout ({} buffers, {} images, {} samplers, {} unnamed in "
                  "set 1, {} unnamed in set 0, {} user data registers)",
                  info.pgm_hash, info.buffers.size(), info.images.size(), info.samplers.size(), other1, other0,
                  info.ud_mask.NumRegs());
        info.slot_bindings.clear();
        info.slot_layout_failed = true;
    }
    return ok;
}

bool SlotMode(const Info& info, const RuntimeInfo& runtime_info) {
    return runtime_info.slot_layout.Enabled() && info.slot_iro_hash == runtime_info.slot_layout.iro_hash &&
           !info.slot_layout_failed;
}

const SlotBinding* FindSlotBinding(const Info& info, SlotDescriptor kind, u32 resource) {
    for (const auto& b : info.slot_bindings) {
        const bool buffer = b.type == SlotDescriptor::StorageBuffer || b.type == SlotDescriptor::UniformBuffer;
        const bool image = b.type == SlotDescriptor::SampledImage || b.type == SlotDescriptor::StorageImage;
        const bool match = kind == SlotDescriptor::StorageBuffer ? buffer
                           : kind == SlotDescriptor::SampledImage ? image
                                                                  : b.type == SlotDescriptor::Sampler;
        if (match && b.resource == resource) {
            return &b;
        }
    }
    return nullptr;
}

SlotState GetSlotState(const Info& info, const RuntimeInfo& runtime_info) {
    if (!runtime_info.slot_layout.Enabled()) {
        return SlotState::Off;
    }
    if (info.slot_iro_hash != runtime_info.slot_layout.iro_hash) {
        return SlotState::Unknown;
    }
    return info.slot_layout_failed ? SlotState::Failed : SlotState::Fixed;
}

void SerializeSlotState(Serialization::Archive& ar, const Info& info, const RuntimeInfo& runtime_info) {
    Serialization::Writer w{ar};
    w.Write(SlotMetaMagic);
    w.Write(runtime_info.slot_layout);
    w.Write(info.slot_iro_hash);
    w.Write(u32{info.slot_layout_failed});
    w.Write(u64{info.slot_bindings.size()});
    for (const auto& b : info.slot_bindings) {
        w.Write(b);
    }
}

bool DeserializeSlotState(Serialization::Archive& ar, Info& info, RuntimeInfo& runtime_info) {
    if (ar.IsEoS()) {
        return false;
    }
    Serialization::Reader r{ar};
    u32 magic{};
    r.Read(magic);
    if (magic != SlotMetaMagic) {
        return false;
    }
    SlotLayout layout{};
    u64 iro_hash{}, count{};
    u32 failed{};
    r.Read(layout);
    r.Read(iro_hash);
    r.Read(failed);
    r.Read(count);
    if (count > 3 * 128) {
        return false;
    }
    std::vector<SlotBinding> bindings(count);
    for (auto& b : bindings) {
        r.Read(b);
    }
    runtime_info.slot_layout = layout;
    info.slot_iro_hash = iro_hash;
    info.slot_layout_failed = failed != 0;
    info.slot_bindings = std::move(bindings);
    return true;
}

void AdoptSlotState(Info& program_info, const Info& translated) {
    program_info.srt_origins = translated.srt_origins;
    program_info.slot_bindings = translated.slot_bindings;
    program_info.slot_layout_failed = translated.slot_layout_failed;
    program_info.slot_iro_hash = translated.slot_iro_hash;
}

} // namespace Shader
