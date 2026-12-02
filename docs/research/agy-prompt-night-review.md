# Review brief for agy (Gemini Neon): B4S-Android performance work, night of 2026-12-02

Answer in **Bahasa Indonesia**. You are a second opinion for a team of agents working on B4S-Android
(Sengoku Basara 4 Sumeragi, PS4, statically recompiled to arm64; shadPS4-derived Vulkan renderer; test phones
Poco X6 / Adreno 710 / Turnip and a Snapdragon 8 Elite / Adreno 830 / Qualcomm driver). The repository is
F:\basara_work\B4S-Android; read the docs named below (read-only; do not edit anything, run nothing that
changes files). Your earlier roadmap is docs/research/optimize-roadmap-agy.md.

## New results today (measured on the Poco X6, Free Battle Osaka, 540p, 512² shadows)

1. **Early end-of-frame label (`BB_EARLY_LABEL`, docs/research/ndraw-native-feasibility.md §12):** the game
   writes its frame label with an EOP; the renderer waited for the recorder's host copies before it. First
   hybrid version (copies from the game's frame % 3 memory deferred, the rest snapshotted at decode): every
   label early, steady windows 19.7–20.1 fps vs 18.4 baseline, BUT heavy visual corruption (coloured stripes on
   buildings, whole broken frames). Fix: defer only copies from the slot of the frame being decoded (slot =
   last label + 1); result: no corruption, 0 checksum changes, but 0 % early — every copy is classed "another
   frame's slot" (cDraw 3.8–9.8 k copies/frame, VB 140–200, IB 55–80). Suspected off-by-one in the frame/slot
   mapping; being checked against the disassembly. `BB_DECODE_COPIES=1` (snapshot everything at decode):
   11 MB/frame memcpy, 3.9–4.4 ms on the decode thread, the wait moves to recorder back-pressure (24–34 %),
   fps not better (16.0 vs 17.5 average).
2. **Render passes:** `BB_TBR_STATS` shows **281 render passes per frame**: 101 new attachments, **173 re-begun
   because of buffer copies** inside a 960x540 pass, 3.4 image barriers, 2.6 clears inside a pass. A fix that
   hoists or avoids those copies (`BB_TBR_HOIST`) is being written. Merge-after-clear, STORE_OP_NONE and barrier
   elision toggles exist but are not measured yet.
3. **Vulkan recording thread:** the critical path on the 8 Elite; on the Poco it becomes the limit once the
   label wait is gone. Old profile: per-copy notify (seq_cst store+load) 31 %, memcpy 22 %, driver 35 %.
   Toggles built: batched notifications (`BB_REC_NOTIFY`), redundant vertex-input/pipeline bind skipping.
4. **GPU idle ~16.8 ms/frame between submissions:** caused by the serial CPU chain (decode → wait for recorder
   → label → next frame), not by submission timing.
5. **Startup:** ~970 pipelines created serially from the cache at every start, 17–25 s; parallel warm-up on 4
   big cores built (`BB_WARMUP_THREADS`).
6. **Offline shaders:** the game has 64,899 unique GCN programs in 100 shader packages; a host translator
   (the runtime's own) reproduces 97 % of the PC recipe's permutations, valid SPIR-V, 1.1 s on 6 threads.
   SPIR-V depends on draw-time state and the device profile, so translation is planned on the phone at
   Prepare time (docs/research/shader-offline.md).
7. **Native Vulkan front end ("nDraw native", docs/research/ndraw-native-design.md):** a PM4 NOP marker per
   draw chunk keeps ordering; shadow mode compares the state synthesized from the game's objects with the
   decoded PM4 state draw by draw; viewport/scissor synthesis verified bit-exact against the game's x86 code.
   Next: Gnmx LCUE user-data synthesis, then native replay of full-screen post passes.
8. **Recompiled module all7d** (no flags at call boundaries, 13 % smaller): one crash in battle, a read with
   index −1 (a unit id < 100 whose category lookup returned 0x32) in g_22690 called from the job system; the
   lifted code matches x86 semantics on that path; A/B modules prepared (flags restored / label-sleep variants
   removed). all6c has never crashed.

## Questions

1. The early-label corruption: given MT Framework's frame structure (frame % 3 heaps, double-buffered command
   lists, persistent constant buffers), what other reasons could make deferred copies read rewritten memory,
   besides an off-by-one slot mapping? How do other emulators make early fences safe? Should we abandon early
   labels in favour of a different overlap scheme (e.g. two frames in flight with full snapshots only of the
   small persistent part, or GPU-side copies via buffer device address)?
2. 173 buffer-copy pass breaks per frame: best way on Vulkan/tiled GPUs to feed per-draw uploads without
   splitting the render pass (stream ring readable by shaders, copy-before-pass batching, vkCmdUpdateBuffer
   restrictions, push constants), and the pitfalls on Turnip vs the Qualcomm driver.
3. Recording thread: what else typically dominates a Vulkan recorder in emulators on Adreno, and what gives the
   biggest win (secondary command buffers, fewer state calls, descriptor strategy)?
4. The all7d crash: a rare game-state path or a race exposed by faster code/timing changes. How would you
   design a test to separate them quickly on a phone (e.g. a deterministic replay, sanity asserts on that
   unit id, running all6c and all7d for many battles)?
5. Given all of the above, reorder the next two weeks of work for the biggest fps gain on both phones, and say
   what to drop.

Give concrete, actionable recommendations; mark estimates as estimates; cite sources where you use them.
