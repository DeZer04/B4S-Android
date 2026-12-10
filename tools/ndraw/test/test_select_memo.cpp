// tools/ndraw/test: runtime/gpu/shim/bbport_select_memo.h (B4S_SELECT_MEMO, docs/research/native-engine-2026-12-10.md
// §7) without the renderer:
//   - the switch's values;
//   - the 128-bit hasher (deterministic, sensitive to every word and to the length);
//   - the register-state hash kept by block compares: after any sequence of writes (tracked words, excluded words,
//     words outside the tracked blocks) it equals the hash computed from scratch, excluded and untracked words never
//     change it, and two register files that agree on the tracked, not excluded words hash alike;
//   - the table against a std::map model (finds, replacements, growth, the clear at its limit);
//   - the memo's contract on a model selection: with a key over everything the selection reads, every hit equals what
//     the selection computes (exact); with a selection that also reads an excluded word, the check finds the
//     differences (what B4S_SELECT_MEMO=check is for on the phone);
//   - the stats line.
#include "bbport_select_memo.h"

#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <vector>

namespace {
int failures, checks;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            ++failures;                                                                                                \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
        }                                                                                                              \
    } while (0)

using BbSelectMemo::Key;

void TestMode() {
    using BbSelectMemo::Mode;
    using BbSelectMemo::ParseMode;
    CHECK(ParseMode(nullptr) == Mode::Off);
    CHECK(ParseMode("") == Mode::Off);
    CHECK(ParseMode("0") == Mode::Off);
    CHECK(ParseMode("1") == Mode::On);
    CHECK(ParseMode("on") == Mode::On);
    CHECK(ParseMode("check") == Mode::Check);
    CHECK(ParseMode("2") == Mode::Off);
    CHECK(ParseMode("checks") == Mode::Off);
}

void TestHasher() {
    std::mt19937_64 rng(7);
    std::set<std::pair<std::uint64_t, std::uint64_t>> seen;
    std::set<std::uint64_t> lane_a, lane_b;
    std::vector<std::uint32_t> words(40);
    std::uint64_t collisions = 0;
    for (int n = 0; n < 20000; ++n) {
        for (auto& w : words) {
            w = std::uint32_t(rng());
        }
        // single-bit changes of one base vector, and random vectors
        if (n % 2) {
            words[n % words.size()] ^= 1u << (n % 32);
        }
        BbSelectMemo::Hasher h{3};
        h.AddWords(words.data(), words.size());
        const Key k = h.Finish();
        collisions += !seen.insert({k.a, k.b}).second;
        lane_a.insert(k.a);
        lane_b.insert(k.b);
    }
    CHECK(collisions == 0);
    CHECK(lane_a.size() == 20000 && lane_b.size() == 20000);
    // deterministic; seed, order, length matter
    const std::uint32_t w4[4] = {1, 2, 3, 4};
    const std::uint32_t w4r[4] = {4, 3, 2, 1};
    const std::uint32_t w5[5] = {1, 2, 3, 4, 0};
    BbSelectMemo::Hasher a{1}, b{1}, c{2}, d{1}, e{1};
    a.AddWords(w4, 4);
    b.AddWords(w4, 4);
    c.AddWords(w4, 4);
    d.AddWords(w4r, 4);
    e.AddWords(w5, 5);
    CHECK(a.Finish() == b.Finish());
    CHECK(!(a.Finish() == c.Finish()));
    CHECK(!(a.Finish() == d.Finish()));
    CHECK(!(a.Finish() == e.Finish()));
    BbSelectMemo::Hasher f{1}, g{1};
    const unsigned char bytes[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    f.AddBytes(bytes, 9);
    g.AddBytes(bytes, 8);
    CHECK(!(f.Finish() == g.Finish()));
}

void TestStateHash() {
    constexpr std::uint32_t Words = 0x1000;
    std::mt19937 rng(11);
    std::vector<std::uint32_t> regs(Words);
    for (auto& w : regs) {
        w = rng();
    }
    BbSelectMemo::StateHash state;
    state.Track(0x100, 0x200);  // 16 blocks
    state.Track(0x308, 0x58);   // part of blocks 0x18-0x1a
    state.Track(0x150, 0x10);   // already tracked
    state.Exclude(0x102);       // inside
    state.Exclude(0x30c, 16);   // a run inside
    state.Exclude(0xf00, 4);    // outside: ignored
    CHECK(state.Blocks() == 16 + 3);
    std::uint32_t hashed = state.Update(regs.data());
    CHECK(hashed == 19);
    CHECK(state.Value() == state.Full(regs.data()));
    CHECK(state.Update(regs.data()) == 0); // nothing changed

    const auto tracked = [&](std::uint32_t w) {
        return (w >= 0x100 && w < 0x300) || (w >= 0x300 && w < 0x360);
    };
    const auto excluded = [&](std::uint32_t w) { return w == 0x102 || (w >= 0x30c && w < 0x31c); };
    int changed_value = 0, real_changes = 0, steps = 0, excluded_only = 0;
    for (int step = 0; step < 20000; ++step) {
        const Key before = state.Value();
        const std::vector<std::uint32_t> was = regs;
        const int writes = 1 + int(rng() % 4);
        bool any_tracked_write = false;
        for (int i = 0; i < writes; ++i) {
            std::uint32_t w;
            switch (rng() % 4) {
            case 0: w = 0x102; break;              // excluded
            case 1: w = 0x30c + rng() % 16; break; // excluded run
            case 2: w = rng() % Words; break;      // anywhere
            default: w = 0x100 + rng() % 0x260; break;
            }
            const std::uint32_t value = (rng() % 3 == 0) ? regs[w] : rng(); // sometimes the same value
            any_tracked_write |= tracked(w) && !excluded(w);
            regs[w] = value;
        }
        bool real_change = false; // a tracked, not excluded word differs after the step (writes may undo others)
        for (std::uint32_t w = 0x100; w < 0x360 && !real_change; ++w) {
            real_change = !excluded(w) && regs[w] != was[w];
        }
        state.Update(regs.data());
        ++steps;
        CHECK(state.Value() == state.Full(regs.data()));
        if (real_change) {
            ++real_changes;
            changed_value += !(state.Value() == before);
        } else {
            CHECK(state.Value() == before);
            excluded_only += !any_tracked_write;
        }
    }
    // every real change changed the value (a 128-bit collision would be needed otherwise)
    CHECK(real_changes > 0 && changed_value == real_changes);
    std::printf("state hash: %d steps, %d with a real change (%d changed the value), all matched the full hash, "
                "%d with only excluded or outside writes kept the value\n",
                steps, real_changes, changed_value, excluded_only);

    // a block restored to its old words gives the old value back (XOR of parts)
    const Key saved = state.Value();
    const std::uint32_t old = regs[0x1ff];
    regs[0x1ff] ^= 0x10;
    state.Update(regs.data());
    CHECK(!(state.Value() == saved));
    regs[0x1ff] = old;
    CHECK(state.Update(regs.data()) == 1);
    CHECK(state.Value() == saved);

    // two register files agreeing on the tracked, not excluded words hash alike
    std::vector<std::uint32_t> other = regs;
    other[0x102] ^= 0xffff;
    other[0x310] ^= 1;
    other[0x0ff] ^= 1;  // outside
    other[0x400] ^= 1;  // outside
    BbSelectMemo::StateHash second;
    second.Track(0x100, 0x200);
    second.Track(0x308, 0x58);
    second.Exclude(0x102);
    second.Exclude(0x30c, 16);
    second.Update(other.data());
    CHECK(second.Value() == state.Value());
    other[0x2ff] ^= 1; // tracked
    second.Update(other.data());
    CHECK(!(second.Value() == state.Value()));
}

void TestTable() {
    BbSelectMemo::Table<std::uint64_t> table(3000);
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> model;
    std::mt19937_64 rng(5);
    std::vector<Key> keys;
    for (int i = 0; i < 2500; ++i) {
        keys.push_back({rng(), rng()});
    }
    keys.push_back({0, 0}); // the all-zero key is a key like any other
    for (int op = 0; op < 60000; ++op) {
        const Key& key = keys[rng() % keys.size()];
        if (rng() % 3 == 0) {
            const std::uint64_t value = rng();
            table.Put(key, value);
            model[{key.a, key.b}] = value;
        } else {
            const std::uint64_t* found = table.Find(key);
            const auto it = model.find({key.a, key.b});
            CHECK((found != nullptr) == (it != model.end()));
            if (found && it != model.end()) {
                CHECK(*found == it->second);
            }
        }
    }
    CHECK(table.Size() == model.size());
    CHECK(table.Clears() == 0);
    CHECK(table.Capacity() >= 2 * table.Size());
    // the limit: a full table empties itself, then takes the new key
    BbSelectMemo::Table<int> small(4);
    for (int i = 0; i < 4; ++i) {
        small.Put({std::uint64_t(i + 1), 0}, i);
    }
    CHECK(small.Size() == 4 && small.Clears() == 0);
    small.Put({2, 0}, 20); // a replacement does not count
    CHECK(small.Size() == 4 && small.Clears() == 0 && *small.Find({2, 0}) == 20);
    small.Put({9, 0}, 9);
    CHECK(small.Size() == 1 && small.Clears() == 1);
    CHECK(small.Find({9, 0}) && *small.Find({9, 0}) == 9);
    CHECK(!small.Find({1, 0}));
}

/// A model of PipelineCache::GetGraphicsPipeline with the memo: `Select` reads some register words and a "sharp" word
/// with an address part; the memo keys on the state hash plus the sharp with its address part cleared.
struct ModelSelection {
    bool reads_excluded = false; ///< a selection that (wrongly) depends on an excluded word
    std::uint64_t Select(const std::vector<std::uint32_t>& regs, std::uint32_t sharp) const {
        std::uint64_t v = regs[0x120] * 31 + regs[0x1f0] * 7 + (sharp >> 20) * 3 + (sharp != 0);
        if (reads_excluded) {
            v += regs[0x102];
        }
        return v;
    }
};

int TestModel(bool reads_excluded) {
    ModelSelection model{reads_excluded};
    std::vector<std::uint32_t> regs(0x400, 0);
    BbSelectMemo::StateHash state;
    state.Track(0x100, 0x100);
    state.Exclude(0x102);
    BbSelectMemo::Table<std::uint64_t> memo;
    std::mt19937 rng(17);
    int hits = 0, differed = 0;
    for (int draw = 0; draw < 50000; ++draw) {
        // a game-like stream: a few states repeat, the excluded word changes every draw, addresses rotate
        regs[0x120] = rng() % 6;
        regs[0x1f0] = rng() % 3;
        regs[0x102] = rng();                                   // base vertex: every draw
        const std::uint32_t sharp = ((rng() % 4) << 20) | (rng() & 0xfffff); // format bits | address bits
        state.Update(regs.data());
        BbSelectMemo::Hasher h{state.Value().a ^ state.Value().b};
        h.Add(state.Value().a);
        h.Add(state.Value().b);
        h.Add((sharp & ~0xfffffu) | (sharp != 0)); // the address cleared, "is it null" kept
        const Key key = h.Finish();
        const std::uint64_t regular = model.Select(regs, sharp);
        if (const std::uint64_t* found = memo.Find(key)) {
            ++hits;
            differed += *found != regular; // what check mode counts
        }
        memo.Put(key, regular);
    }
    std::printf("model selection (%s): 50000 draws, %d hits, %d differed from the regular selection\n",
                reads_excluded ? "reads an excluded word" : "reads only keyed inputs", hits, differed);
    CHECK(hits > 45000);
    return differed;
}

void TestLine() {
    BbSelectMemo::Stats s{};
    s.prepared = 1500;
    s.asked = 500;
    s.hits = 450;
    s.misses = 30;
    s.stale = 0;
    s.unkeyed = 20;
    s.stored = 30;
    s.blocks = 2400;
    s.hit_ticks = 450 * 24; // 24 ticks a hit at 24 ticks/us: 1 us
    s.key_ticks = 480 * 12;
    s.regular_ticks = 50 * 96;
    s.regular = 50;
    const std::string line = BbSelectMemo::FormatLine(s, 10.0, 24.0, 812, 0, BbSelectMemo::Mode::On);
    std::printf("%s\n", line.c_str());
    CHECK(line.find("Selection memo (B4S_SELECT_MEMO=1): per frame 200.0 pipeline selections; 150.0 from a prepared "
                    "draw; 50.0 asked the memo: 45.0 hits (90.0 %) at 1.00 us, 3.0 misses") != std::string::npos);
    CHECK(line.find("2.0 without a key; regular path 4.00 us") != std::string::npos);
    CHECK(line.find("key 0.50 us; 3.0 stored; register blocks hashed again 5.00 a key; 812 entries") != std::string::npos);
    const std::string check = BbSelectMemo::FormatLine(s, 10.0, 24.0, 812, 2, BbSelectMemo::Mode::Check);
    CHECK(check.find("B4S_SELECT_MEMO=check") != std::string::npos);
    CHECK(check.find("hits (90.0 %) at 0.00 us") != std::string::npos); // no hit time: the regular path ran
    CHECK(check.find("emptied 2 times") != std::string::npos);
    // round 2: native draws counted apart (check differences, B4S_SELECT_MEMO_NATIVE=0, Unknown slot states)
    BbSelectMemo::Stats n = s;
    n.native_left = 30;
    n.compared = 400;
    n.differed = 2;
    n.native_compared = 100;
    n.native_differed = 2;
    n.slot_unknown = 5;
    const std::string native = BbSelectMemo::FormatLine(n, 10.0, 24.0, 812, 0, BbSelectMemo::Mode::Check);
    std::printf("%s\n", native.c_str());
    CHECK(native.find("per frame 203.0 pipeline selections; 150.0 from a prepared draw; 50.0 asked") != std::string::npos);
    CHECK(native.find("check: 40.0 compared, 2 differed; native draws (nDraw): check 10.0 compared, 2 differed, 3.0 not "
                      "asked (B4S_SELECT_MEMO_NATIVE=0); 0.5 without a key for a slot state of another IRO") !=
          std::string::npos);
}
} // namespace

int main() {
    TestMode();
    TestHasher();
    TestStateHash();
    TestTable();
    CHECK(TestModel(false) == 0);
    CHECK(TestModel(true) > 0);
    TestLine();
    std::printf("%s: %d checks, %d failures\n", failures ? "FAILED" : "passed", checks, failures);
    return failures ? 1 : 0;
}
