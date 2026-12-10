// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-10 (agent NATIVE, docs/research/native-engine-2026-12-10.md §6): B4S_SELECT_MEMO, the graphics
// pipeline chosen by the identity of everything the selection reads, instead of deriving it again from the
// registers on every draw the draw-preparation workers did not prepare.
//
// What the GPU command thread does today for such a draw (PipelineCache::RefreshGraphicsKey): per stage the
// runtime info from the registers, the SRT walk, a StageSpecialization (every sharp read, the fetch shader
// parsed), the permutation search, then the 300-byte pipeline key filled, hashed and looked up. On the Poco X6
// that is ~3-4 us of a ~15 us draw (docs/research/gpu-thread-cost.md §2, cpu-per-draw-plan.md §1.2), on every
// draw of the presets without workers (Ringan and lighter: BB_PREP_WORKERS=0) and on the ~25 % of Kualitas draws
// the workers did not reach in time.
//
// The memo's key is exact by construction: a hash of
//   - the register state: every word of the context registers, the PS and VS program registers and the uconfig
//     block of the primitive type, except the draw parameters (index offset, base and size, draw initiator,
//     counts) and the user-data registers, whose selection-relevant content comes in through the next items;
//   - per stage: the program hash (from the code's footer, as the regular path keys programs), and every sharp
//     the stage's StageSpecialization reads, read the same way (BufferResource/ImageResource/SamplerResource/
//     FMaskResource::GetSharp on the flattened user data); buffer sharps with their base address replaced by
//     "is it null" (a constant buffer's address changes every frame, nothing in the selection reads it);
//   - the vertex stage's fetch shader (its parse, from code compared word for word with the copy it was parsed
//     from) and each attribute's V# read through the user-data pointer, base address treated as above;
//   - the slot-layout request (B4S_NDRAW_NATIVE=mesh) per stage.
// Only draws with the VS+PS stage configuration, direct, and without the motion-vector path are keyed; anything
// else takes the regular path. A hit gives the same pipeline the regular path would give (the same key); the
// regular path still runs on every miss and stores its result. B4S_SELECT_MEMO=check runs the regular path on
// hits as well, draws with its result, and counts and logs any difference (the phone validation arm).
//
// This header holds the parts that do not need the renderer (unit test: tools/ndraw/test/test_select_memo.cpp):
// the switch, the 128-bit hasher, the register-state hash kept up to date by comparing 32-word blocks with their
// last copy, the table, the counters and the stats line.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace BbSelectMemo {

enum class Mode : std::uint8_t {
    Off,   ///< unset, 0: the selection as before
    On,    ///< 1: a hit gives the pipeline
    Check, ///< check: a hit is compared with the regular path's result, which is drawn with
};

/// B4S_SELECT_MEMO's value: "1" or "on", "check"; anything else (or unset) is off.
inline Mode ParseMode(const char* value) {
    if (!value || !*value) {
        return Mode::Off;
    }
    if (std::strcmp(value, "check") == 0) {
        return Mode::Check;
    }
    if (std::strcmp(value, "1") == 0 || std::strcmp(value, "on") == 0) {
        return Mode::On;
    }
    return Mode::Off;
}

inline const char* ModeName(Mode mode) {
    return mode == Mode::On ? "1" : mode == Mode::Check ? "check" : "0";
}

struct Key {
    std::uint64_t a = 0, b = 0;
    bool operator==(const Key&) const = default;
};

/// MurmurHash3's finalizer: every input bit reaches every output bit.
inline std::uint64_t Fmix(std::uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}

/// Two independent 64-bit lanes (different multipliers, the second fed a rotated word), so a 128-bit key whose
/// lanes both collide by chance is out of reach for the few thousand states a session sees.
struct Hasher {
    std::uint64_t a, b;
    explicit Hasher(std::uint64_t seed = 0)
        : a{0x9E3779B97F4A7C15ull ^ Fmix(seed + 1)}, b{0xC2B2AE3D27D4EB4Full ^ Fmix(seed + 2)} {}
    void Add(std::uint64_t word) {
        a = (a ^ word) * 0x9E3779B97F4A7C15ull;
        a ^= a >> 29;
        b = (b ^ ((word << 23) | (word >> 41))) * 0xD6E8FEB86659FD93ull;
        b ^= b >> 32;
    }
    void AddWords(const std::uint32_t* words, std::size_t count) {
        std::size_t i = 0;
        for (; i + 2 <= count; i += 2) {
            Add(std::uint64_t(words[i]) | (std::uint64_t(words[i + 1]) << 32));
        }
        if (i < count) {
            Add(std::uint64_t(words[i]) | (std::uint64_t(0xA5A5A5A5u) << 32));
        }
        Add(count);
    }
    void AddBytes(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        std::size_t i = 0;
        for (; i + 8 <= size; i += 8) {
            std::uint64_t word;
            std::memcpy(&word, bytes + i, 8);
            Add(word);
        }
        if (i < size) {
            std::uint64_t word = 0;
            std::memcpy(&word, bytes + i, size - i);
            Add(word);
        }
        Add(size);
    }
    Key Finish() const {
        return {Fmix(a), Fmix(b ^ 0x5851F42D4C957F2Dull)};
    }
};

/// The register state's hash, kept up to date by comparing each tracked 32-word block with the copy it was last
/// hashed from: exact whatever wrote the registers (no dirty marks to trust). A block's part is a hash of its
/// number and its words (excluded words as 0); the state's hash is the XOR of the parts, so a changed block only
/// replaces its own part.
class StateHash {
public:
    static constexpr std::uint32_t BlockWords = 32;

    /// Tracks the blocks covering words [first, first + count) of the register array. Before the first Update.
    void Track(std::uint32_t first, std::uint32_t count) {
        if (count == 0) {
            return;
        }
        for (std::uint32_t index = first / BlockWords; index <= (first + count - 1) / BlockWords; ++index) {
            if (!Find(index)) {
                Block block{};
                block.index = index;
                block.keep = ~0u;
                block.mask.fill(~0u);
                std::size_t at = 0;
                while (at < blocks.size() && blocks[at].index < index) {
                    ++at;
                }
                blocks.insert(blocks.begin() + std::ptrdiff_t(at), block);
            }
        }
    }
    /// Leaves words [word, word + count) out of the hash (they hash as 0, and a change of them alone is not a
    /// change). Words outside the tracked blocks are ignored. Before the first Update.
    void Exclude(std::uint32_t word, std::uint32_t count = 1) {
        for (std::uint32_t w = word; w < word + count; ++w) {
            if (Block* block = Find(w / BlockWords)) {
                block->keep &= ~(1u << (w % BlockWords));
                block->mask[w % BlockWords] = 0;
            }
        }
    }
    /// Compares every tracked block of `regs` (the whole register array) with its copy; the ones that differ in a
    /// word that is not excluded are hashed again. Returns how many were.
    std::uint32_t Update(const std::uint32_t* regs) {
        std::uint32_t hashed = 0;
        for (Block& block : blocks) {
            const std::uint32_t* words = regs + std::size_t(block.index) * BlockWords;
            if (block.seen) {
                if (block.keep == ~0u) {
                    if (std::memcmp(words, block.copy.data(), sizeof(block.copy)) == 0) {
                        continue;
                    }
                } else {
                    std::uint32_t diff = 0;
                    for (std::uint32_t i = 0; i < BlockWords; ++i) {
                        diff |= (words[i] ^ block.copy[i]) & block.mask[i];
                    }
                    if (diff == 0) {
                        continue;
                    }
                }
            }
            std::array<std::uint32_t, BlockWords> masked;
            for (std::uint32_t i = 0; i < BlockWords; ++i) {
                block.copy[i] = words[i];
                masked[i] = words[i] & block.mask[i];
            }
            Hasher hasher{0x5E1EC7ull + block.index};
            hasher.AddWords(masked.data(), BlockWords);
            const Key part = hasher.Finish();
            value.a ^= block.part.a ^ part.a;
            value.b ^= block.part.b ^ part.b;
            block.part = part;
            block.seen = true;
            ++hashed;
        }
        return hashed;
    }
    /// The state's hash after the last Update.
    [[nodiscard]] Key Value() const {
        return value;
    }
    [[nodiscard]] std::size_t Blocks() const {
        return blocks.size();
    }
    /// The hash of `regs` computed from scratch (the test's reference; same parts, same combination).
    [[nodiscard]] Key Full(const std::uint32_t* regs) const {
        Key full{};
        for (const Block& block : blocks) {
            std::array<std::uint32_t, BlockWords> masked;
            for (std::uint32_t i = 0; i < BlockWords; ++i) {
                masked[i] = regs[std::size_t(block.index) * BlockWords + i] & block.mask[i];
            }
            Hasher hasher{0x5E1EC7ull + block.index};
            hasher.AddWords(masked.data(), BlockWords);
            const Key part = hasher.Finish();
            full.a ^= part.a;
            full.b ^= part.b;
        }
        return full;
    }

private:
    struct Block {
        std::uint32_t index;
        std::uint32_t keep; ///< bit i: word i is hashed
        bool seen;
        std::array<std::uint32_t, BlockWords> mask; ///< ~0 for a hashed word, 0 for an excluded one
        std::array<std::uint32_t, BlockWords> copy;
        Key part;
    };
    Block* Find(std::uint32_t index) {
        for (Block& block : blocks) {
            if (block.index == index) {
                return &block;
            }
        }
        return nullptr;
    }
    std::vector<Block> blocks;
    Key value{};
};

/// Open addressing with linear probing, keyed by the 128-bit key. Grows to `max_entries`; a table that reaches it
/// is emptied (counted) and fills again from the regular path.
template <typename Value>
class Table {
public:
    explicit Table(std::uint32_t max_entries_ = 1u << 15) : max_entries{max_entries_ ? max_entries_ : 1} {
        slots.resize(1024);
    }
    Value* Find(const Key& key) {
        const std::size_t mask = slots.size() - 1;
        for (std::size_t i = Index(key); ; i = (i + 1) & mask) {
            Slot& slot = slots[i];
            if (!slot.used) {
                return nullptr;
            }
            if (slot.key == key) {
                return &slot.value;
            }
        }
    }
    /// Inserts, or replaces the value of an existing key.
    void Put(const Key& key, const Value& value) {
        if (Value* old = Find(key)) {
            *old = value;
            return;
        }
        if (used + 1 > max_entries) {
            Clear();
            ++clears;
        }
        if ((used + 1) * 2 > slots.size()) {
            Grow();
        }
        const std::size_t mask = slots.size() - 1;
        std::size_t i = Index(key);
        while (slots[i].used) {
            i = (i + 1) & mask;
        }
        slots[i] = Slot{key, value, true};
        ++used;
    }
    void Clear() {
        for (Slot& slot : slots) {
            slot.used = false;
        }
        used = 0;
    }
    [[nodiscard]] std::size_t Size() const {
        return used;
    }
    [[nodiscard]] std::uint64_t Clears() const {
        return clears;
    }
    [[nodiscard]] std::size_t Capacity() const {
        return slots.size();
    }

private:
    struct Slot {
        Key key{};
        Value value{};
        bool used = false;
    };
    std::size_t Index(const Key& key) const {
        return std::size_t(key.a ^ (key.b >> 17)) & (slots.size() - 1);
    }
    void Grow() {
        std::vector<Slot> old;
        old.swap(slots);
        slots.resize(old.size() * 2);
        const std::size_t mask = slots.size() - 1;
        for (const Slot& slot : old) {
            if (slot.used) {
                std::size_t i = Index(slot.key);
                while (slots[i].used) {
                    i = (i + 1) & mask;
                }
                slots[i] = slot;
            }
        }
    }
    std::vector<Slot> slots;
    std::size_t used = 0;
    std::uint32_t max_entries;
    std::uint64_t clears = 0;
};

/// Counters of one reporting period (GPU command thread only).
struct Stats {
    std::uint64_t prepared = 0;   ///< selections a prepared draw served (the memo is not asked)
    std::uint64_t asked = 0;      ///< selections that came to the memo
    std::uint64_t hits = 0;       ///< of them, served by the memo (mode 1) or compared (check)
    std::uint64_t misses = 0;     ///< keyed, not in the memo: the regular path
    std::uint64_t unkeyed = 0;    ///< no key: a program not translated yet, other stages, indirect, motion vectors
    std::uint64_t stale = 0;      ///< an entry whose programs or pipeline no longer matched: taken as a miss
    std::uint64_t stored = 0;     ///< regular results put into the memo
    std::uint64_t compared = 0;   ///< check: hits compared with the regular path
    std::uint64_t differed = 0;   ///< check: of them, a different pipeline
    std::uint64_t blocks = 0;     ///< register blocks hashed again (over all keyed selections)
    std::uint64_t hit_ticks = 0;  ///< time from asking the memo to returning its pipeline, on hits (mode 1)
    std::uint64_t key_ticks = 0;  ///< time spent making keys (hits and misses)
    std::uint64_t regular_ticks = 0; ///< time of the regular path after the memo was asked (misses, unkeyed)
    std::uint64_t regular = 0;    ///< regular selections timed in regular_ticks
    // B4S, 2026-12-10 (round 2):
    std::uint64_t slot_unknown = 0;    ///< of `unkeyed`: a stage whose Info holds another IRO's table (HashStageSlot)
    std::uint64_t native_compared = 0; ///< of `compared`: nDraw native draws (B4S_NDRAW_NATIVE)
    std::uint64_t native_differed = 0; ///< of `differed`: nDraw native draws
    std::uint64_t native_left = 0;     ///< native draws not asked (B4S_SELECT_MEMO_NATIVE=0): the regular selection
};

/// The 5-second line (BB_FRAME_STATS=1). `frames`: frames in the period; `ticks_per_us`: the timer's rate.
inline std::string FormatLine(const Stats& s, double frames, double ticks_per_us, std::size_t entries,
                              std::uint64_t clears, Mode mode) {
    const double f = frames > 0.0 ? frames : 1.0;
    const auto us = [&](std::uint64_t ticks, std::uint64_t n) {
        return n && ticks_per_us > 0.0 ? double(ticks) / ticks_per_us / double(n) : 0.0;
    };
    const std::uint64_t keyed = s.hits + s.misses + s.stale;
    const double hit_share = s.asked ? 100.0 * double(s.hits) / double(s.asked) : 0.0;
    char line[900];
    std::snprintf(line, sizeof(line),
                  "Selection memo (B4S_SELECT_MEMO=%s): per frame %.1f pipeline selections; %.1f from a prepared "
                  "draw; %.1f asked the memo: %.1f hits (%.1f %%) at %.2f us, %.1f misses, %.1f stale, %.1f without "
                  "a key; regular path %.2f us a selection after the memo; key %.2f us; %.1f stored; register "
                  "blocks hashed again %.2f a key; %zu entries (emptied %llu times); check: %.1f compared, %llu "
                  "differed; native draws (nDraw): check %.1f compared, %llu differed, %.1f not asked "
                  "(B4S_SELECT_MEMO_NATIVE=0); %.1f without a key for a slot state of another IRO",
                  ModeName(mode), double(s.prepared + s.asked + s.native_left) / f, double(s.prepared) / f,
                  double(s.asked) / f, double(s.hits) / f, hit_share, us(s.hit_ticks, mode == Mode::On ? s.hits : 0),
                  double(s.misses) / f, double(s.stale) / f, double(s.unkeyed) / f, us(s.regular_ticks, s.regular),
                  us(s.key_ticks, keyed), double(s.stored) / f, keyed ? double(s.blocks) / double(keyed) : 0.0,
                  entries, static_cast<unsigned long long>(clears), double(s.compared) / f,
                  static_cast<unsigned long long>(s.differed), double(s.native_compared) / f,
                  static_cast<unsigned long long>(s.native_differed), double(s.native_left) / f,
                  double(s.slot_unknown) / f);
    return line;
}

} // namespace BbSelectMemo
