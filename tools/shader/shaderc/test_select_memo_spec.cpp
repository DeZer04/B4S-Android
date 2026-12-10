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
#include <cstdio>
#include <cstring>
#include <iterator>
#include <random>
#include <vector>

#include "bbport_select_memo_sharps.h"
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

Shader::StageSpecialization Spec(Stage& stage, const std::vector<u32>& flat) {
    stage.info.flattened_ud_buf = flat;
    Shader::RuntimeInfo runtime_info{};
    runtime_info.Initialize(Shader::HwStage::Fragment, Shader::SwStage::Fragment);
    static const Shader::Profile profile{};
    return Shader::StageSpecialization{stage.info, runtime_info, profile, Shader::Backend::Bindings{}};
}

BbSelectMemo::Key Hash(Stage& stage, const std::vector<u32>& flat) {
    stage.info.flattened_ud_buf = flat;
    BbSelectMemo::Hasher hasher{1};
    BbSelectMemo::HashStageSharps(hasher, stage.info);
    return hasher.Finish();
}
} // namespace

int main(int argc, char** argv) {
    const int stages = argc > 1 ? std::atoi(argv[1]) : 2000;
    std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
    long long pairs = 0, sound = 0, kept = 0, finer = 0, spec_changes = 0;
    for (int n = 0; n < stages; ++n) {
        Stage stage = MakeStage(rng);
        std::vector<u32> a;
        FillFlat(rng, stage, a);
        const auto spec_a = Spec(stage, a);
        const auto hash_a = Hash(stage, a);
        for (int m = 0; m < 40; ++m) {
            std::vector<u32> b = a;
            const u32 kind = rng() % 5;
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
            } else {
                FillFlat(rng, stage, b); // another draw altogether
            }
            if (kind == 2) {
                Sanitize(rng, stage, b, true); // a flip into a format the recompiler rejects: another format
            }
            const auto spec_b = Spec(stage, b);
            const auto hash_b = Hash(stage, b);
            const bool same_spec = spec_a == spec_b;
            ++pairs;
            spec_changes += !same_spec;
            if (hash_a == hash_b) {
                ++sound;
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
    std::printf("%s: %d stages, %lld pairs (%lld with another specialization); equal hashes %lld, all with equal "
                "specializations; %lld address/size-only changes kept the hash; %lld pairs with equal "
                "specializations hashed apart (key finer than the specialization); %lld checks, %d failures\n",
                failures ? "FAILED" : "passed", stages, pairs, spec_changes, sound, kept, finer, checks, failures);
    return failures ? 1 : 0;
}
