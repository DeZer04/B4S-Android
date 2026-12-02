// B4S BB_EARLY_LABEL: end-of-pipe labels that do not wait for every host copy of the command buffer they end
// (docs/research/ndraw-native-feasibility.md §12; the protocol as verified in §12.9).
//
// The game (Sengoku Basara 4 Sumeragi) builds its lists one iteration ahead of their command buffer: in
// iteration k the frame begin 0xdbfb90 sets the frame number to k and wakes the render threads, which build
// the command buffer D(k-1) from the lists of frame k-1 (its frame end writes the label value k to sRender
// +0x11008c8); then sRender::render 0xdc2590 writes frame k's lists, constants and dynamic vertices into the
// slot k % 3 (cDraw block +0x678a0, dynamic VB +0x10678e0, IB +0x10678f8); then present 0xdbfdf0 waits for the
// label of the last command buffer submitted (D(k-2), label k-1) and submits D(k-1). So D(j) reads slot j % 3
// and its label is j+1; slot j % 3 is written again by render(j+3), right after present(j+2) has seen label
// j+1: D(j)'s own label. Its copies can therefore not stay pending past its label. The only slot a command
// buffer could leave pending is the next one, (L + 1) % 3 with L the label before it, and the game never reads
// it there (phone, 2026-12-02: all of them in L % 3). The command buffers (GfxContexts by parity) are rebuilt
// one label after their own, too.
//
// Dropped (2026-12-02): kept off by default, =stats as a diagnostic of the copy sources.
// So in this game the mode is safe but never early: BB_EARLY_LABEL=1 snapshots every copy at decode (like
// BB_DECODE_COPIES); a source in slot (L + 1) % 3 would be the only one left on the recording thread.
// The first rule deferred slot L % 3 and corrupted frames (phone, 2026-12-02); tools/ndraw/test/
// early_label_sim.py models both. The "Early labels:" line counts the sources by slot.
//
//   BB_EARLY_LABEL unset or 0: off (nothing here runs).
//   BB_EARLY_LABEL=stats: classifies the copy sources and reports what the labels would do; waits as before.
//   BB_EARLY_LABEL=1: early labels; copies of other memory snapshotted at decode (up to BB_DECODE_COPIES_MAX,
//     larger ones on the copy threads, which every label waits for).
//   BB_EARLY_LABEL=strict: early labels only while no copy of other memory is pending (no snapshots; such
//     a copy keeps the full wait).
//   BB_EARLY_LABEL_CHECK=1 (diagnostic, with any of the above): the source of every deferred copy is hashed
//     when the copy is queued and again when the recording thread runs it. A difference means the game
//     rewrote it in between. Changes are counted by class in the "Early labels:" line, and the first 40 are
//     logged ("BB_EARLY_LABEL_CHECK: ...") with the region, slot and frames.
// With BB_FRAME_STATS, one "Early labels:" line every stats window (videoout/driver.cpp); with
// BB_DECODE_COPIES alone a "Decode-time snapshots:" line (their cost on the GPU command thread).
#pragma once
#include <cstdint>

namespace BbFrameMemory {

enum class Mode : int { Off = 0, Stats = 1, Strict = 2, Early = 3 };
Mode GetMode();
inline bool Classifying() {
    return GetMode() != Mode::Off;
}

/// Where a host copy reads: Fixed (anything not known to rotate, and every slot but (L + 1) % 3), or slot
/// (L + 1) % 3 of one of the game's per-frame regions (L: the last frame label's value).
enum Class : int { Fixed = 0, CDrawFrame = 1, DynamicVertices = 2, DynamicIndices = 3, NumClasses = 4 };

/// GPU command thread, at each flip: re-reads the regions and the frame label's address from the game's
/// sRender (cheap; they are fixed once the game has set them up).
void Refresh();

/// Whether an end-of-pipe write to `address` is the game's frame label (sRender +0x11008c8), the one its
/// main thread waits for; true while that address is not known yet (the safe side).
bool IsFrameLabel(std::uint64_t address);

/// GPU command thread, at an end-of-pipe write of `value` to `address`: when it is the frame label (known),
/// L = value (the command buffer decoded next reads the lists of frame L, slot L % 3).
void NoteFrameLabel(std::uint64_t address, std::uint64_t value);

/// The class of guest memory [address, address + size): a rotating one only when the range lies inside slot
/// (L + 1) % 3. `count`: a range in a rotating region is counted by slot for the report (once per copy:
/// SmallGuestCopy).
Class Classify(std::uint64_t address, std::uint64_t size, bool count = false);

/// A host copy source was noted (Scheduler::NoteHostCopySource), for the report.
void NoteSource(Class cls, std::uint64_t address, std::uint64_t size);

/// What an end-of-pipe write did: Clean (no copy pending), Early (written while copies were pending;
/// `skipped` of them), Waited (a copy from fixed memory pending: the full wait). In Stats mode the same
/// classification, but every write waits as before. `frame_label`: the game's frame label.
enum class Label : int { Clean = 0, Early = 1, Waited = 2 };
void NoteLabel(Label kind, std::uint64_t skipped, bool frame_label);

/// A snapshot of guest memory taken on the GPU command thread when its draw was decoded (BB_DECODE_COPIES,
/// or a source of fixed memory with BB_EARLY_LABEL=1): bytes and the time it took (Ticks()), for the report.
void NoteSnapshot(std::uint64_t bytes, std::uint64_t ticks);
/// A cheap clock for that (the generic timer's counter on arm64).
std::uint64_t Ticks();

/// BB_EARLY_LABEL_CHECK: CheckDefer when a copy of rotating memory is queued (GPU command thread),
/// CheckRun right before it runs (the recording thread).
bool Checking();
struct Check {
    std::uint64_t hash;
    std::uint32_t flips;  // flips decoded so far
    std::int64_t label;   // the last frame label's value (-1 unknown)
};
Check CheckDefer(std::uint64_t address, std::uint64_t size);
void CheckRun(const Check& check, std::uint64_t address, std::uint64_t size);

/// The stats window's line (videoout/driver.cpp, BB_FRAME_STATS): labels per frame by kind, the copy
/// sources per frame by class, and the largest fixed sources by MiB (candidates for more rotating memory).
void Report(double frames, double seconds);

} // namespace BbFrameMemory
