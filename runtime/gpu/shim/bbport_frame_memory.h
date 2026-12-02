// B4S BB_EARLY_LABEL: end-of-pipe labels that do not wait for the host copies of the current frame when
// every copy still pending reads guest memory the game rewrites only every third frame
// (docs/research/ndraw-native-feasibility.md §12).
//
// The game (Sengoku Basara 4 Sumeragi) keeps one frame in flight: its main thread submits frame N+1 only
// after the end-of-pipe label of frame N (EVENT_WRITE_EOP from 0xdbf800, frame number to sRender
// +0x11008c8), and the renderer writes that label only once the host copies of frame N (guest memory
// snapshots the recording thread takes later) are done ("blocked: host copies"). Once it sees label N,
// the game may rewrite what frame N read. But its per-frame memory rotates by frame number % 3: cDraw's
// blocks (sRender +0x678a0, three) and the dynamic vertex and index buffers (+0x10678e0, +0x10678f8,
// three each). The block frame N used is written again only from frame N+3 on, which begins after the
// game has seen label N+1. So label N may be written once the copies of frame N-1 are done, provided every
// copy of frame N that is still pending reads such memory. A copy from anywhere else (double-buffered
// command buffers; in battle about half the constant buffers, which are persistent: phone, 2026-12-02)
// is taken on the GPU command thread when the draw is decoded instead (as BB_DECODE_COPIES does for all
// copies), so nothing the game may rewrite at once is ever left pending.
//
//   BB_EARLY_LABEL unset or 0: off (nothing here runs).
//   BB_EARLY_LABEL=stats: classifies the copy sources and reports what the labels would do; waits as before.
//   BB_EARLY_LABEL=1: early labels; copies of other memory snapshotted at decode (up to BB_DECODE_COPIES_MAX,
//     larger ones on the copy threads, which every label waits for).
//   BB_EARLY_LABEL=strict: early labels only while no copy of other memory is pending (no snapshots; such
//     a copy keeps the full wait).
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

/// Where a host copy reads: Fixed (anything not known to rotate), or one of the game's per-frame regions.
enum Class : int { Fixed = 0, CDrawFrame = 1, DynamicVertices = 2, DynamicIndices = 3, NumClasses = 4 };

/// GPU command thread, at each flip: re-reads the regions and the frame label's address from the game's
/// sRender (cheap; they are fixed once the game has set them up).
void Refresh();

/// Whether an end-of-pipe write to `address` is the game's frame label (sRender +0x11008c8), the one its
/// main thread waits for; true while that address is not known yet (the safe side).
bool IsFrameLabel(std::uint64_t address);

/// The class of guest memory [address, address + size): a rotating one only when the range lies inside it.
Class Classify(std::uint64_t address, std::uint64_t size);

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

/// The stats window's line (videoout/driver.cpp, BB_FRAME_STATS): labels per frame by kind, the copy
/// sources per frame by class, and the largest fixed sources by MiB (candidates for more rotating memory).
void Report(double frames, double seconds);

} // namespace BbFrameMemory
