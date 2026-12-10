// tools/shader/shaderc: B4S_SELECT_MEMO's per-stage key (runtime/gpu/shim/bbport_select_memo_sharps.h) against the real
// Shader::StageSpecialization of the runtime's shader recompiler, on the build host (docs/research/
// native-engine-2026-12-10.md §6.4). A stage with random buffer, image, sampler and FMask resources reads its sharps
// from a random flattened user-data buffer; the buffer is changed in the ways a game changes it between draws, and
// for every pair the test checks:
//   - soundness: equal memo hashes => equal specializations (a memo hit is never a permutation the selection would
//     not have picked);
//   - reuse: a change of buffer base addresses or of a bound buffer's size alone keeps the hash (a constant buffer
//     that moves through the game's per-frame memory still hits the next frame).
// It also counts pairs with equal specializations but different hashes: the key is finer than the specialization
// there (image and sampler sharps are hashed whole), which costs entries, not correctness.
// Round 2 (2026-12-10): the slot layout of B4S_NDRAW_NATIVE=m2/mesh as well. Each draw also has a front-end request
// (none, IRO A or IRO B: what RuntimeInfo::Initialize takes from Shader::slot_request) and the program's slot state
// (the Info's slot_iro_hash: none, A's or B's; slot_layout_failed), changed between draws like the sharps.
// HashStageSlot must refuse a draw whose state GetSlotState calls Unknown (the Info holds another IRO's table: such a
// specialization equals nothing, not even itself, so the selection translates a new permutation every time), and
// keyed draws must keep the soundness above.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <array>
#include <cstring>
#include <iterator>
#include <random>
#include <vector>

#include "bbport_select_memo_sharps.h"
#include "shader_recompiler/b4s_shader_flags.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/specialization.h"

namespace {
int failures;
long long checks;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            if (++failures <= 20) {                                                                                    \
                std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)

std::array<u32, 16> g_user_data{};

template <typename T>
void SetFetch(Shader::SharpFetch<T>& fetch, u32 offset) {
    for (u32 i = 0; i < Shader::SharpFetch<T>::N; ++i) {
        fetch.offsets[i] = Shader::SharpLocation(offset + i);
        fetch.immediates[i] = 0;
    }
    fetch.load_mask = u8((1u << Shader::SharpFetch<T>::N) - 1);
}

struct Stage {
    Shader::Info info;
    std::vector<u32> buffer_at; ///< flat offset of each buffer sharp
    std::vector<u32> image_at;  ///< flat offset of each image and FMask sharp
    u32 flat_size = 0;
};

Stage MakeStage(std::mt19937& rng) {
    const Shader::ShaderParams params{.user_data = std::span<const u32, 16>{g_user_data}, .code = {}, .hash = 0x1234};
    Stage stage{Shader::Info{Shader::HwStage::Fragment, Shader::SwStage::Fragment, params}};
    auto& info = stage.info;
    u32 at = 16; // the user data first, as RefreshFlatBuf lays it out
    const u32 buffers = 1 + rng() % 10, images = rng() % 6, samplers = rng() % 5, fmasks = rng() % 2;
    for (u32 i = 0; i < buffers; ++i) {
        Shader::BufferResource desc{};
        SetFetch(desc.sharp_fetch, at);
        desc.buffer_type = Shader::BufferType::Guest;
        desc.is_formatted = rng() % 3 == 0;
        desc.is_written = rng() % 8 == 0;
        stage.buffer_at.push_back(at);
        info.buffers.push_back(desc);
        at += 4;
    }
    for (u32 i = 0; i < images; ++i) {
        Shader::ImageResource desc{};
        SetFetch(desc.sharp_fetch, at);
        desc.is_array = rng() % 4 == 0;
        desc.is_written = rng() % 6 == 0;
        stage.image_at.push_back(at);
        info.images.push_back(desc);
        at += 8;
    }
    for (u32 i = 0; i < samplers; ++i) {
        Shader::SamplerResource desc{};
        SetFetch(desc.sharp_fetch, at);
        info.samplers.push_back(desc);
        at += 4;
    }
    for (u32 i = 0; i < fmasks; ++i) {
        info.fmasks.push_back(Shader::FMaskResource{Shader::SharpLocation(at)});
        stage.image_at.push_back(at);
        at += 8;
    }
    stage.flat_size = at;
    return stage;
}

/// Formats a game's sharps carry (random words would include number formats the recompiler rejects: an assert).
constexpr u32 DataFormats[] = {1, 2, 3, 4, 5, 10, 12, 14};
constexpr u32 NumberFormats[] = {0, 1, 4, 5, 7}; // unorm, snorm, uint, sint, float

void Sanitize(std::mt19937& rng, const Stage& stage, std::vector<u32>& flat, bool keep) {
    for (u32 at : stage.buffer_at) {
        AmdGpu::Buffer sharp;
        std::memcpy(&sharp, &flat[at], sizeof(sharp));
        if (!keep || sharp.data_format == 0 || sharp.num_format == 6 || sharp.num_format == 2 || sharp.num_format == 3) {
            sharp.data_format = DataFormats[rng() % std::size(DataFormats)];
            sharp.num_format = NumberFormats[rng() % std::size(NumberFormats)];
        }
        std::memcpy(&flat[at], &sharp, sizeof(sharp));
    }
    for (u32 at : stage.image_at) {
        AmdGpu::Image sharp;
        std::memcpy(&sharp, &flat[at], sizeof(sharp));
        const u32 data = u32(sharp.data_format), num = u32(sharp.num_format);
        bool known = false, known_num = false;
        for (u32 f : DataFormats) {
            known |= f == data;
        }
        for (u32 f : NumberFormats) {
            known_num |= f == num;
        }
        if (!keep || !known || !known_num) {
            sharp.data_format = DataFormats[rng() % std::size(DataFormats)];
            sharp.num_format = NumberFormats[rng() % std::size(NumberFormats)];
        }
        std::memcpy(&flat[at], &sharp, sizeof(sharp));
    }
}

/// A sharp as the game makes them: buffers mostly valid (type 0) and bound, images mostly valid (type bit 3).
void FillFlat(std::mt19937& rng, const Stage& stage, std::vector<u32>& flat) {
    flat.resize(stage.flat_size);
    for (auto& word : flat) {
        word = rng();
    }
    for (u32 at : stage.buffer_at) {
        if (rng() % 8) {
            flat[at + 3] &= ~(3u << 30); // V# type 0: valid
        }
        if (rng() % 10 == 0) {
            flat[at + 2] = 0; // unbound
        }
    }
    Sanitize(rng, stage, flat, false);
}

/// The slot-layout side of a draw: the front end's request for this stage and the program Info's slot state.
struct Slot {
    int request = 0;   ///< 0 none (sequential layout), 1 IRO A, 2 IRO B
    int info_iro = 0;  ///< the Info's slot_iro_hash: 0 none, 1 A's, 2 B's
    bool failed = false;
};

const Shader::SlotLayout& Layout(int which) {
    static const std::array<Shader::SlotLayout, 2> layouts = [] {
        std::array<Shader::SlotLayout, 2> l{};
        std::array<u8, Shader::SlotLayout::IroBytes> iro{};
        for (u32 i = 0; i < iro.size(); ++i) {
            iro[i] = u8(i * 7 + 3);
        }
        l[0].Set(iro.data(), iro.size(), Shader::SlotStage(Shader::HwStage::Fragment));
        iro[0x22] ^= 0x5a; // another texture slot table
        l[1].Set(iro.data(), iro.size(), Shader::SlotStage(Shader::HwStage::Fragment));
        return l;
    }();
    return layouts[which - 1];
}

void Apply(Stage& stage, const std::vector<u32>& flat, const Slot& slot) {
    stage.info.flattened_ud_buf = flat;
    stage.info.slot_iro_hash = slot.info_iro ? Layout(slot.info_iro).iro_hash : 0;
    stage.info.slot_layout_failed = slot.failed;
}

Shader::StageSpecialization Spec(Stage& stage, const std::vector<u32>& flat, const Slot& slot) {
    Apply(stage, flat, slot);
    Shader::RuntimeInfo runtime_info{};
    runtime_info.Initialize(Shader::HwStage::Fragment, Shader::SwStage::Fragment);
    if (slot.request) {
        runtime_info.slot_layout = Layout(slot.request);
    }
    static const Shader::Profile profile{};
    return Shader::StageSpecialization{stage.info, runtime_info, profile, Shader::Backend::Bindings{}};
}

/// The memo's per-stage key (MemoKey's order: the slot part, then the sharps); false when not keyed.
bool Hash(Stage& stage, const std::vector<u32>& flat, const Slot& slot, BbSelectMemo::Key& key) {
    Apply(stage, flat, slot);
    BbSelectMemo::Hasher hasher{1};
    if (!BbSelectMemo::HashStageSlot(hasher, stage.info, slot.request ? &Layout(slot.request) : nullptr)) {
        return false;
    }
    BbSelectMemo::HashStageSharps(hasher, stage.info);
    key = hasher.Finish();
    return true;
}

Slot RandomSlot(std::mt19937& rng) {
    Slot slot;
    if (rng() % 3) { // two in three draws in the slot layout, as the native ones
        slot.request = 1 + int(rng() % 2);
        slot.info_iro = rng() % 5 ? slot.request : int(rng() % 3); // mostly the request's own table
    } else {
        slot.info_iro = int(rng() % 3);
    }
    slot.failed = rng() % 6 == 0;
    return slot;
}
} // namespace

/// Round 3: B4S_SLOT_CB_CHECK=0 moves the shader cache to a folder of its own ("-ncb"); unset, the folder as before.
void CheckCbSuffix() {
    const u8 flags = Shader::B4sDefaultShaderFlags;
    unsetenv("B4S_SLOT_CB_CHECK");
    CHECK(!Shader::B4sSetSlotCbUnchecked());
    const std::string plain = Shader::B4sShaderCacheSuffix(flags);
    CHECK(plain.find("-ncb") == std::string::npos);
    setenv("B4S_SLOT_CB_CHECK", "1", 1);
    CHECK(!Shader::B4sSetSlotCbUnchecked());
    CHECK(Shader::B4sShaderCacheSuffix(flags) == plain);
    setenv("B4S_SLOT_CB_CHECK", "0", 1);
    CHECK(Shader::B4sSetSlotCbUnchecked());
    CHECK(Shader::B4sShaderCacheSuffix(flags) == plain + "-ncb");
    unsetenv("B4S_SLOT_CB_CHECK");
    CHECK(!Shader::B4sSetSlotCbUnchecked());
    std::printf("cache folder suffix: \"%s\" by default, \"%s-ncb\" with B4S_SLOT_CB_CHECK=0\n", plain.c_str(),
                plain.c_str());
}

int main(int argc, char** argv) {
    CheckCbSuffix();
    const int stages = argc > 1 ? std::atoi(argv[1]) : 2000;
    std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
    long long pairs = 0, sound = 0, kept = 0, finer = 0, spec_changes = 0, unkeyed = 0, slot_pairs = 0,
              slot_sound = 0;
    for (int n = 0; n < stages; ++n) {
        Stage stage = MakeStage(rng);
        std::vector<u32> a;
        FillFlat(rng, stage, a);
        Slot slot_a = RandomSlot(rng);
        for (int tries = 0; tries < 16; ++tries) { // a keyed draw to compare with
            BbSelectMemo::Key probe;
            if (Hash(stage, a, slot_a, probe)) {
                break;
            }
            slot_a = RandomSlot(rng);
        }
        BbSelectMemo::Key hash_a;
        if (!Hash(stage, a, slot_a, hash_a)) {
            continue;
        }
        const auto spec_a = Spec(stage, a, slot_a);
        for (int m = 0; m < 40; ++m) {
            std::vector<u32> b = a;
            Slot slot_b = slot_a;
            const u32 kind = rng() % 8;
            bool address_only = false;
            if (kind == 0 || kind == 1) {
                // a constant buffer elsewhere in frame memory: base address (dword 0, dword 1 bits 0-7) and, for
                // kind 1, a bound size changed to another bound size
                const u32 at = stage.buffer_at[rng() % stage.buffer_at.size()];
                b[at] = rng();
                b[at + 1] = (b[at + 1] & ~0xffu) | (rng() & 0xff);
                if (kind == 1 && b[at + 2] != 0) {
                    b[at + 2] = 1 + rng() % 0x10000;
                }
                address_only = true;
            } else if (kind == 2) {
                b[rng() % b.size()] ^= 1u << (rng() % 32); // one bit anywhere
            } else if (kind == 3) {
                const u32 at = stage.buffer_at[rng() % stage.buffer_at.size()];
                b[at + 2] = b[at + 2] ? 0 : 64; // bound <-> unbound
            } else if (kind == 4) {
                FillFlat(rng, stage, b); // another draw altogether
            } else if (kind == 5) {
                slot_b.request = int(rng() % 3); // another front-end request (or none), same sharps
            } else if (kind == 6) {
                slot_b.info_iro = int(rng() % 3); // the program's Info adopted another IRO's table
            } else {
                slot_b = RandomSlot(rng); // another slot state, and a bit of the sharps
                b[rng() % b.size()] ^= 1u << (rng() % 32);
                Sanitize(rng, stage, b, true);
            }
            if (kind == 2) {
                Sanitize(rng, stage, b, true); // a flip into a format the recompiler rejects: another format
            }
            const auto spec_b = Spec(stage, b, slot_b);
            BbSelectMemo::Key hash_b;
            if (!Hash(stage, b, slot_b, hash_b)) {
                // Not keyed: only an Unknown slot state, whose specialization equals nothing (itself included)
                ++unkeyed;
                CHECK(slot_b.request && slot_b.info_iro != slot_b.request);
                const auto again = Spec(stage, b, slot_b);
                CHECK(!(spec_b == again));
                continue;
            }
            const bool same_spec = spec_a == spec_b;
            ++pairs;
            spec_changes += !same_spec;
            const bool slot_pair = slot_a.request || slot_b.request;
            slot_pairs += slot_pair;
            if (hash_a == hash_b) {
                ++sound;
                slot_sound += slot_pair;
                CHECK(same_spec); // soundness
            } else if (same_spec) {
                ++finer;
            }
            if (address_only) {
                ++kept;
                CHECK(hash_a == hash_b); // reuse across frames
            }
        }
    }
    std::printf("%s: %d stages, %lld keyed pairs (%lld with another specialization; %lld with a slot-layout draw); "
                "equal hashes %lld (%lld with a slot-layout draw), all with equal specializations; %lld "
                "address/size-only changes kept the hash; %lld pairs with equal specializations hashed apart (key "
                "finer than the specialization); %lld draws not keyed (Unknown slot state, each unequal to itself); "
                "%lld checks, %d failures\n",
                failures ? "FAILED" : "passed", stages, pairs, spec_changes, slot_pairs, sound, slot_sound, kept,
                finer, unkeyed, checks, failures);
    return failures ? 1 : 0;
}
