# Offline shader translation (roadmap 3.2): status

Agent LIFT, 2026-12-02. Round 1: shader sources and the runtime's key. Round 2: host translator, measurements, phone design.

Goal: no GCN parsing or SPIR-V generation while the game runs. Translate the shaders ahead of time and warm
the Vulkan pipelines up front. Everything derived from the game (GCN packs, recipes, SPIR-V) is made on the
player's device, or on the player's own PC. It never goes into git or the APK.

## Done

### Where the shaders are (checked against the data)
- **Location:** 100 shader-package archives, `nativePS4/sa/PS4/{briefing,root,m001..m525}.arc`
  (592 MB; 1.89 GB decompressed).
  - Each is ARC v7 with one zlib entry `sc\PS4\<name>`, type hash 0x02358e1a (`rShaderPackage`, magic `SPK\0`).
  - The game loads them per scene, trying `<name>_ex.arc` first (phone log 20261202-ndraw).
  - The asset arcs hold no other shader resource.
  - `nativePS4/BasaraShader/BasaraShaderPackage.mfx` holds the effect metadata only (no GCN code).
- **SPK header:**
  - +4: a u32 that must equal the .mfx value.
  - +0xc / +0xe / +0x10: u16 VS / PS / GS counts.
  - From +0x20: u64 offsets.
  - Each program record has an sce::Shader::Binary `Shdr` v7 block (resource and semantic names, input-usage slots), then the GCN code.
  - The code starts with `s_mov_b32 vcc_hi` (0xBEEB03FF) and ends with the `OrbShdr` footer (AmdGpu::BinaryInfo) at code + (imm+1)·8.
- **Identity:** the footer's 64-bit `shader_hash` is exactly what the renderer keys programs on (`regs_shader.h` GetParams; `program_cache`). The code span is the footer's `length`.
- **Counts** (`tools/shader/spk_pack.py` over all 100 packages, 10.5 s on rn4qsla):

  | Item | Count |
  |---|---|
  | Program records | 205,353 |
  | Unique programs | 64,899 |
  | Unique PS | 63,968 |
  | Unique VS | 928 |
  | Unique GS / GS copy / LS | 1 each |
  | Hash collisions with different code | 0 |

  - The unique programs total 177 MB of GCN code.
  - 25,443 programs are in one package only, and the most widely shared one is in 54.
  - Largest package: m019 with 141 VS and 8,129 PS.
  - Median program is 2.7 KB of code; the largest is 43.8 KB.
  - In a battle frame the renderer sees ~120 programs and 127-154 pipeline keys (ndraw-native-design.md).
- **How code reaches the GPU:** the game copies each program into 256-B-aligned GPU memory (in the package it is only 4-B aligned; PGM_LO holds addr>>8). Fetch shaders are generated at run time by Gnmx per (VS, InputLayout) (0xee5790, called from `rShaderPackage::load` 0xd54530).

### GCN pack tool
- `tools/shader/spk_pack.py <arc dir> --out gcn_shaders.bin [--index index.json]` writes the renderer's own `BBGCN002` pack. That is the `BB_GCN_SHADERS` input of `PipelineCache::PrebuildFromRecipe`; until now it had no generator in the repo.
- GS copy shaders (type 6) are kept apart, as the renderer expects.
- Pure Python with zlib. It could run on the phone at Prepare (Java Inflater) just as well.
- The full pack is in `~/ag/recomp/lift/shader/out/` on rn4qsla (179 MB), with `gcn_index.json` (per hash: type, size, packages).

### What the renderer's translation depends on (runtime/gpu/shadps4, file:line in the research notes)
- **Program:** the footer hash (code only).
  - Permutations of one program are numbered in the order they are first seen: `HashCombine(hash, perm_idx)`.
  - The SPIR-V of a permutation depends on the following.
- **RuntimeInfo (BuildRuntimeInfo):**
  - Per-program register fields: user SGPR count, VGPR counts, float modes, CS workgroup size and LDS.
  - Draw state:
    - VS: outputs, clip control, user clip planes.
    - PS: inputs, `ps_input_ena`, Z export, MRT mask, dual-source blend, and render-target formats, swizzle and export format per colour buffer.
    - GS and tessellation register state.
- **StageSpecialization:** the contents of every buffer, image and sampler descriptor the shader reads through user data and the SRT.
  - Buffers: stride, format, swizzle.
  - Images: view type, integer/sRGB, storage, cube, mip-array bindings.
  - Samplers: unnormalized coordinates, degamma.
  - The fetch shader's attributes (parsed from guest memory at translate time; per VS + InputLayout).
  - The binding counters at entry: the FS is bound first and set 0 is shared, so a VS permutation depends on the FS it was paired with.
- **Profile:** device features and driver workarounds, plus the env toggles BB_DIRECT_MEMORY_ACCESS and BB_NO_MSAA.
  - Any change wipes the cache (profile.bin).
  - SPIR-V made for a different GPU is therefore not reusable. This argues for generating on the phone.
- **Not translatable without draw data:** a program alone does not determine its SPIR-V. The translator reads descriptors from guest memory (or from `Info::replay` = a recorded flattened user-data buffer + fetch data + fetch V#s).
- **Variant count:** observed per frame, ~120 programs → 127-154 pipeline keys. Over the whole game, unknown.
  - The 63,968 unique PS are almost all material permutations. The scene's packages bound which can occur.

### Existing offline path in the renderer
- **Recipe prebuild:** `PipelineCache::PrebuildFromRecipe` (vk_pipeline_serialization.cpp:474) already translates *recorded* permutations at startup, once per recipe.
  - Inputs: a recipe zip of `.meta` files (spec + Info + flattened user data + fetch V#s per permutation) and `.key` files (pipeline keys), plus the BBGCN002 pack.
  - It writes the normal cache (`.spv` / `.meta` / `.key`) and creates the pipelines.
- **The PC release's recipe:** `Basara4_PC_release_v2.1.2/shaders/recipe.zip` has 2,655 `.meta` + 487 `.key` (copied to rn4qsla `~/ag/recomp/lift/shader/pc_recipe.zip` for tests only).
- **The phone's own cache:** the phone already writes the same `.meta`/`.key` files while playing (`files/gpu/cache/<serial>/`) and loads them at the next start (970 pipelines in the last phone log).

## Round 2: host translator and measurements

### The tool
- `tools/shader/shaderc/` is the runtime's own `shadps4/shader_recompiler` (all of it, unchanged) as an x86-64 CLI.
  - **Build:** CMake + Ninja, clang 18; deps vendored from the repo (sirit, miniz, magic_enum, xbyak, Boost and Vulkan-Headers from `third_party/deps`, fmt from FEX). It builds in ~1 min with 6 jobs on rn4qsla.
  - **Shims (tool-local only, nothing in runtime/ changed):**
    - `stub/Zydis/Zydis.h`: the SRT walker's disassembly dump and x86 fault patch only.
    - an empty `stub/video_core/buffer_cache/buffer_cache.h`: an unused include.
    - `stubs.cpp`: `runtime_disabled_optimizations`, `BbNoMsaa`, and the decoder.
  - The `.meta` (de)serialization is copied from vk_pipeline_serialization.cpp:951-1066.
- **Usage:** `b4s-shaderc --gcn gcn_shaders.bin --recipe recipe.zip [--out dir] [--profile turnip-a710|lavapipe] [--jobs N]`.
  - It replays every `.meta` exactly as `PipelineCache::PrebuildFromRecipe` does: `Info::replay` with the recorded flattened user data, fetch data and fetch V#s, then `TranslateProgram` + `EmitSPIRV`, then the same "same resources" acceptance check.
  - It writes `<pgm>_<perm>.spv` and `failures.txt`.
  - It reports per-stage times, permutations per program, which specialization parts differ, and the VS+PS pairs of the pipeline keys.
- **Profile presets:**
  - `turnip-a710`: the phone's driver is Turnip / Mesa 27-devel on Adreno 710, per the phone log. Its features are written from Turnip's support, not read from the phone.
  - `lavapipe`: the build host's own Vulkan device.

### Results on the PC release recipe (2,655 `.meta`, 487 `.key`) with the full game pack
| | |
|---|---|
| translated and accepted | 2,578 of 2,655 (97.1 %); 0 programs missing from the pack |
| rejected | 77, all PS: this runtime's translation has one storage buffer and two user-data registers fewer than the PC build that recorded them (a pointer read the PC build kept as a buffer). The phone's own PrebuildFromRecipe applies the same check, so these 77 compile at first draw there too. |
| spirv-val --target-env vulkan1.3 | 2,578 / 2,578 valid |
| deterministic | yes: a second run is byte-identical |
| profile dependence | turnip-a710 vs lavapipe: all 2,578 modules differ, so SPIR-V belongs to a device profile |
| time, 1 thread (rn4qsla, i7-10870H) | 4.0 s for 2,578. PS mean 1.69 ms (median 1.50, p95 3.6, max 82); VS mean 0.41 ms |
| time, 6 threads | 1.1 s wall |
| SPIR-V size | 78.6 MB (≈30 KB per module), gzip ≈ 3.8× |
| permutations | 2,580 programs: 2,521 with one permutation, 48 with 2, 8 with 3, 2 with 4, 1 with 6 |
| what differs between permutations | VS: binding start only (74; the FS bound first shifts set 0); PS: runtime info (1) |
| pipeline keys | 487 graphics, 364 distinct VS+PS permutation pairs; every key's stages are in the recipe |

**Validation:**
- No runtime-produced reference SPIR-V exists for these keys: the PC recipe ships without .spv, and the phone cache has not been pulled.
- The tool runs the same translator source and the same acceptance check as the device. Its output is valid and deterministic. Only the Profile has to match.

### Time on the phone
- **What the phone does today at every start:** the phone logs (`build/phone-logs/*`) show WarmUp creating pipelines from its own cache:
  - "Shaders: 970 pipelines loaded from the cache in 17.4-25.1 s", ~20 ms per pipeline;
  - "504 in 6.5-10.4 s".
  - This is serial (one `ForEachBlob` loop, vk_pipeline_serialization.cpp:858), with the 9.5 MB VkPipelineCache loaded.
  - The driver's pipeline creation, not translation, dominates the start.
- **Estimates for a mid phone (Poco X6: 4× Cortex-A78 2.4 GHz):**

  | Step | Single thread | 4 big cores |
  |---|---|---|
  | Translation (host 4.0 s; A78 assumed ~2.5× slower per thread) | ~10 s | ~3 s |
  | GCN pack, decompressing and scanning 1.9 GB of packages (rn4qsla Python: 10.5 s; native zlib on an A78 ~400 MB/s) | ~6 s | ~2 s |
  | Pipeline creation, 487 keys at the logged ~20 ms each | ~10 s | ~3 s (pipeline creation is thread-safe; the VkPipelineCache is internally synchronized) |
  | **Total** | **~25 s** | **~8 s** |

  Only programs a recipe names are needed: 2,580 programs ≈ 7 MB.

## Phone design: generate at Prepare, per device profile
1. **Inputs, all from the player:**
   - **GCN code:** from `nativePS4/sa/PS4/*.arc` (spk_pack logic).
   - **Recipe:** the permutations, from one of:
     - (a) the player's own cache. The runtime already writes `.meta`/`.key` while playing; a zip of `files/gpu/cache/<serial>/*.meta,*.key` is a recipe, so it can move to another device or survive a driver update that wipes the cache.
     - (b) a recipe the player imports, e.g. `shaders/recipe.zip` from the PC release they own.
     - (c) later, recipes built from DRAW's per-pass dumps (code hash + stage + InputLayout + IRO), which can cover passes before they are drawn.
   - No recipe or GCN data is shipped.
2. **Prepare step "Shaders"** (launcher, native helper in libmain; zlib and file I/O only):
   - Read the recipe's `.meta` names and `Info::pgm_hash`.
   - Inflate the shader packages and keep only those programs.
   - Write `files/gpu/shaders/gcn_shaders.bin` (BBGCN002) and `files/gpu/shaders/recipe.zip`.
   - Estimated ~2-6 s.
3. **Game start: the runtime's existing `PrebuildFromRecipe`,** with `BB_GCN_SHADERS` / `BB_SHADER_RECIPE` pointed at those files (GameActivity env).
   - It translates once per recipe and device profile: the `recipe.done` marker lives in the profile-keyed cache dir, and a driver update wipes cache and marker, so it re-runs.
   - It writes the normal `.spv`/`.meta`/`.key` cache and creates the pipelines into `pipeline.bin`.
   - From then on WarmUp loads instead of translating. No GCN parsing or SPIR-V generation happens during play for anything the recipe covers.
4. **Runtime changes worth making** (renderer owner):
   - (a) Run PrebuildFromRecipe's translation and WarmUp's pipeline creation on a pool of the 4 big cores. Today both are serial; this saves ~15 s → ~5 s at the first start and ~20 s → ~6 s at every start.
   - (b) Create the ~150 hot battle pipelines first, before the title screen; the rest in the background.
   - (c) Optional: run step 3 inside Prepare instead of the first start. That needs a Vulkan device and the renderer's Profile in the launcher process, so step 3 as is comes first.
5. **Moving SPIR-V between devices:** only between identical profiles. The Profile bytes are stored in the cache (`profile.bin`), and the recipe is the portable part.

## Prepare helper: concrete plan (for the launcher; the main session implements it)

**Native, in libmain.**
- JNI entry: `b4s_shader_prepare(recipe_zip, out_dir)`, called from the launcher's Prepare step.
- Why not Java:
  - the game's files may sit inside the PKG (`B4S_PKG_FDS` / `B4S_PKG_INDEX`, launcher-pkg.md);
  - `runtime/b4s/pkgfs.c` already reads them (AES-XTS, zlib, block cache);
  - it inflates the 100 shader archives (1.9 GB) about 2× faster than `java.util.zip.Inflater`.
- Port of `tools/shader/spk_pack.py`, about 150 lines of C:
  - ARC v7 entries;
  - one zlib inflate per package;
  - a scan for `s_mov_b32 vcc_hi` + the `OrbShdr` footer.
- Only the programs named in the recipe are kept. Their hashes come from each `.meta`'s `Info::pgm_hash` (the `.meta` names are permutation hashes).

**Files.** The GCN code and the recipe do not depend on the driver, so both driver dirs (`files/gpu`, `files/gpu-system`) share them.

| file | content |
|---|---|
| `files/shaders/gcn_shaders.bin` | BBGCN002 subset for the recipe (~7 MB for 2,580 programs) |
| `files/shaders/gcn_shaders.stamp` | sizes and mtimes of the source archives: rebuild only when the game files change |
| `files/shaders/recipe.zip` | the permutations (`*.meta`) and pipelines (`*.key`) to prebuild |

- GameActivity sets `BB_GCN_SHADERS` and `BB_SHADER_RECIPE` to these paths when both exist.
- The renderer then runs `PrebuildFromRecipe` at the next start, once per recipe and device profile.

**The player's own cache becomes a recipe.**
- The runtime already writes one `.meta` per permutation and one `g_<hash>.key` / `c_<hash>.key` per pipeline into `files/gpu[-system]/cache/<serial>/`.
- `PrebuildFromRecipe` reads exactly those names from a zip, so the export is a plain zip of `*.meta` and `*.key` (Java `ZipOutputStream`; no `.spv`).
- Phone metas are version 0x109 (arm64 walker bytecode). The recipe reader accepts them (`LoadShaderMeta` with sharps: 0x109, 9 and 8) and ignores the walker bytes.
- **When:**
  - at Prepare when a cache exists and is newer than `recipe.zip`;
  - and right before the launcher switches the GPU driver, so the other driver's first start prebuilds what this one already knew.
- Recipes merge by file name: a permutation hash names the same `.meta` everywhere. So an imported recipe (the PC release's) and the player's own recipe can be combined in one zip.

**What invalidates what.**
- **Driver or Profile change** (driver update, Turnip ↔ system driver, a different phone): the cache's `profile.bin` no longer matches.
  - WarmUp wipes the cache, `recipe.done` included.
  - `PrebuildFromRecipe` runs again at the next start and translates for the new profile.
  - Turnip and the system driver also have separate dirs (`gpu` / `gpu-system`).
- **New recipe:** the recipe id hashes the zip's entries and the binary/meta/key versions. A changed zip, or a runtime update that bumps a version, re-runs the prebuild.
- **Game update:** the stamp changes, so `gcn_shaders.bin` is rebuilt. Programs whose hash changed are no longer found ("not in game files"), and the prebuild skips them.

**Time (estimate for the Poco X6):**
- Prepare: ~2-6 s.
- First start after Prepare: translation ~3 s + pipeline creation ~3 s on 4 threads (`BB_WARMUP_THREADS=4`). With the serial default, ~10 + ~10 s.
- Every later start: WarmUp only. Today 17-25 s for ~970 pipelines; ~6 s expected with 4 threads (to be measured; A/B below).

**Warm-up threads (renderer, implemented):**
- `BB_WARMUP_THREADS=N` (1..8, default 1: unchanged serial loops) switches three things to N workers:
  - WarmUp's pipeline creation;
  - `PrebuildFromRecipe`'s translation;
  - `PrebuildFromRecipe`'s pipeline creation.
- Workers name themselves `bb:WarmupN` and keep to the fastest cores they may use (highest `cpuinfo_max_freq` within their affinity).
- The calling thread (the GPU command thread at start-up) only prepares and waits.
- `BB_WARMUP_FIRST=<file of hex program hashes>`: pipelines using those programs are created first. Today there are no hit counts in the cache; a GPU profile's hot list works.
- Logged as `warm-up: N pipelines in X ms on T threads (cache|recipe; prepare P ms, create C ms)`. The serial path logs `on 1 threads`, so A/B logs compare directly.
- The SRT walker buffer (one per process, written by translation and by cache loads) now takes a lock (flatten_extended_userdata_pass.cpp), so parallel translation cannot interleave walker code.
- A start that crashes during parallel translation leaves `recipe.attempt = "<id> parallel"`. The next start then translates one shader at a time, so the serial attempt marker can name the bad shader.

### Implemented: `runtime/b4s/shader_prepare.c` (libmain)

**C API.** `b4s_shader_prepare(game_root, cache_dir, out_dir, flags, summary, size)` (shader_prepare.h).

| Output file | Content |
|---|---|
| `recipe.zip` | the cache's `*.meta` + `*.key`, stored; kept when the cache has none or nothing newer |
| `recipe.programs` | the programs the cache has SPIR-V for (`<pgm>_<perm>_v9.spv` names) |
| `gcn_shaders.bin` | BBGCN002 of those programs (or all, flag 1) |
| `gcn_shaders.stamp` | archives' names and sizes plus the program list; nothing is rebuilt while it matches (flag 2 forces) |

- Reads `nativePS4/sa/PS4/*.arc` through pkgfs when it is active, else from `game_root`.
- 4 threads share one table of the programs already seen (each program once).

**JNI** (exported from libmain, checked with llvm-nm):

```java
package io.github.dezer04.b4s;
final class ShaderPrepare {   // to be added by the main session; no UI
    /** One-line summary, "error: ..." on failure. Seconds of work: call it off the UI thread. */
    static native String nativePrepare(String gameRoot, String pkgIndex, String pkgSources,
                                       String cacheDir, String outDir, int flags);
}
```

**How to call it:**
- **Arguments:**
  - `gameRoot`: the extracted game folder (`/sdcard/B4S/CUSA01159`), or `""` for a .pkg install.
  - `pkgIndex` / `pkgSources`: the values GameActivity puts into `B4S_PKG_INDEX` / `B4S_PKG_FDS`, with fds valid in the calling process, or `""`.
  - `cacheDir`: `files/gpu/cache/CUSA01159`, or `files/gpu-system/...` for the system driver.
  - `outDir`: `files/shaders`.
  - `flags`: 0.
- **Where:** in the game process, in GameActivity before the loader starts (libmain is already loaded there), on a background thread. Calling from the launcher's own process instead means `System.loadLibrary("main")` there; check first that libmain's load-time constructors are harmless in that process.
- **Afterwards:** when both files exist, set `BB_SHADER_RECIPE=files/shaders/recipe.zip` and `BB_GCN_SHADERS=files/shaders/gcn_shaders.bin`. Set `BB_WARMUP_THREADS=4` once measured.
- **Before a GPU driver switch:** call it once with the old driver's `cacheDir`, so the recipe keeps what that driver knew.

**Tests (rn4qsla; host build `-DB4S_NO_PKGFS -DB4S_SHADER_PREPARE_MAIN` with a CLI `main`; the game's 100 archives):**
- **All mode:** 64,899 programs, 179.2 MB.
  - Byte-identical to `spk_pack.py`'s pack.
  - 2.8 s on 4 threads (9.4 s on 1), 430 MB peak.
- **Second run:** "pack current" via the stamp.
- **Simulated player cache** (the PC recipe's 2,655 `.meta` + 487 `.key`, plus a `.spv` name per translated permutation):
  - `recipe.zip`: 3,142 files, 23 MB stored.
  - `recipe.programs`: 2,503 programs.
  - Subset pack: 4.8 MB in 2.5 s.
  - `b4s-shaderc` on the helper's own `recipe.zip` + pack translates 2,578 ok. The 77 without SPIR-V are "missing", as expected.
- **Phone estimate:** ~7 s from the folder; more through pkgfs (AES-XTS + zlib of the archives).

## Interface with DRAW (nDraw native front end)
- **Agreed key:** code hash (the OrbShdr hash) + stage + InputLayout elements + IRO; no guest pointers.
- The translator already gives everything except the slot-addressed layout: the per-permutation resource lists (`Info::buffers/images/samplers` with their sharp locations), the user-data mask, and the vertex attributes from the fetch data.
- **Done (M2, below):** each resource's sharp location is mapped through the IRO to (class, API slot), and the binding table is emitted with the SPIR-V. This removes the binding-start permutations.

## M2: the API-slot layout (2026-12-03; design doc `ndraw-native-design.md` §16)
Off by default. A stage opts in through its `RuntimeInfo::slot_layout` (the IRO of its Gnmx shader object). Every other stage is translated as before, byte for byte.

**Code** (`runtime/gpu/shadps4/shader_recompiler/`):
- `slot_layout.h`: the layout, `SlotLayout` (IRO bytes plus an FNV-1a hash; the hash 0 means off), `SlotBinding` (one row of the binding table), the fixed numbering and the push windows.
- `slot_layout.cpp` / `slot_layout_compute.h`: `ComputeSlotBindings` (called at the end of `TranslateProgram`), `SlotMode`, `GetSlotState`, the cache block, `AdoptSlotState`.
- The SRT flatten pass records where each flattened dword came from (`Info::srt_origins`: root user SGPR, pointer depth, dword). A sharp read through a table pointer is matched against the IRO by that origin.
- The SPIR-V backend places descriptors from the table, reads user data and buffer offsets from the stage's own push window, and bounds-checks CB reads.
- `third_party/sirit`: `OpArrayLength` added (the only change there).

**Layout.** Stage number: 0 for the VS object (VS, ES, LS), 1 for PS, 2 for GS, 3 for CS.

| | binding | what |
|---|---|---|
| set 0 | stage·64 + s | sampled image in texture (resource) slot s (0–15 read-only, 16–31 RW) |
| set 0 | stage·64 + 32 + s | sampler slot s |
| set 0 | stage·64 + 48 + n | sampled image / sampler that no IRO slot names |
| set 1 | stage·32 + s | constant buffer slot s, as a storage buffer; a read past the bound range returns 0 (`OpArrayLength` + select) |
| set 1 | stage·32 + 16 + n | every other buffer (resource-slot buffers, RW, the renderer's own: clip planes, flat buffer, ...) and every storage image |

- n counts in the translator's order (buffers, images, samplers).
- Set 0 holds only what DRAW can cache. Storage images go to set 1, as §16 asks. A feedback-loop or attached depth image is a per-draw decision of the binder, not the translator's.
- **Push data:** user-data registers at `ud_regs[UdBase(stage) + i]`: VS 0–5, PS 6–11, GS 12–15, CS 0–15. Buffer offsets at `buf_offsets[BufOffsetBase(stage) + buffer index]`: VS 0–15, PS 16–31, GS 32–39, CS 0–39.
- **When a stage does not fit**, `Info::slot_layout_failed` is set and its SPIR-V keeps the sequential layout. Reasons: more than 16 unnamed descriptors in a set, push data past its window, two resources in one binding, or a hull stage. Such a draw must go the PM4 way, with a runtime info without `slot_layout`. None of the dump's 262 permutations hits this.

**Contract for the binding code (DRAW for nDraw, GPU for PM4):**
1. **Opt in:** `rt.slot_layout.Set(iro, 0xdc, Shader::SlotStage(hw_stage))` after `Initialize`, in `BuildRuntimeInfo` or the nDraw equivalent.
2. **Check after `GetProgram`:** `Shader::SlotMode(*info, rt)` must be true. Then bind from `info->slot_bindings`: {cls, slot, set, binding, type, count, resource}.
   - `cls`/`slot` say where the descriptor comes from: the game's API slot for Texture/Sampler/ConstBuffer.
   - For OtherBuffer/OtherImage (slot 0xff), use `info->buffers/images/samplers[resource]`, as PM4 does now.
   - `set`/`binding`/`type` say where it goes.
   - The pipeline layout is the union of the stages' tables. Holes are fine.
3. **Set 1:** bind exact per-draw ranges, as GPU asked. With `needs_buffer_offsets`, bind from the aligned-down address and push the remainder in the stage's window; the in-shader check still ends at the bound range's end.
4. **Permutations:** under the slot layout `StageSpecialization` ignores the binding start. This is the stored `slot_state`, never a read of `info`.
   - A specialization whose Info lacks this IRO's table matches nothing.
   - `GetProgram` copies a newly compiled permutation's table into the program's Info and its `info_template`. A program binary has one IRO, as in the dump: no program had two.
   - Workers' Info copies made before that stay without the table and miss, so the GPU thread handles those draws.
5. **Cache:** the spec writes the RuntimeInfo bytes before `slot_layout`, exactly as before, so existing caches and the PC recipe (meta 9) load unchanged.
   - A slot-layout permutation's meta has version | 0x200 and ends in an `SLT1` block: the layout, IRO hash, failure flag and table.
   - Builds without M2 reject that version, so they can never take a slot-layout permutation for a sequential one.

**Validated** with `b4s-shaderc --passes` (the dump `build/phone-logs/20261203-t5-shadow/ndraw-passes-20261203-045236.bin`, extracted) over the PC recipe:
- **Default layout:**
  - 2,578 of 2,578 SPIR-V byte-identical to the pre-M2 build; `failures.txt` identical.
  - All 2,655 metas still read.
- **Dump coverage:**
  - 236 dump programs, none with more than one IRO across the 232 passes.
  - 214 have recipe permutations. 206 of them translate: 262 permutations. The other 8 are the known `resources-differ` failures, also in the default layout.
- **Slot layout:**
  - All 262 fit. `spirv-val --target-env vulkan1.3`: 262 valid.
  - All 134 permutations with a non-zero recorded binding start give the same SPIR-V with a zero start.
  - Distinct SPIR-V for these programs: 262 in the sequential layout, 207 in the slot layout.
- **Binding table against the game's bindings** (`pass<n>.txt`): 668 (permutation, pass) pairs.
  - Every slot the shader names is one the game bound, and every slot the game bound is named.
  - Descriptors: 1,006 CBs (set 1), 284 textures and 249 samplers (set 0), and 136 unnamed buffers. The unnamed ones are all the renderer's clip-plane buffer (VS with clip-distance emulation).

**Later, behind its own switch:** CBs as UBO-dynamic, when the CB ring gets dynamic offsets (§16: only once shader reads are shown never to pass their CB).

## Translator toggles for the Turnip visual bugs (2026-12-03; `shader_recompiler/b4s_shader_flags.h`)
The NaN rules are **on by default** (set 0x59) since the dev8 phone run with `B4S_SHADER_NANSAFE=1` and `B4S_FLOOR_BIAS=depthonly` fixed the three visual bugs: the hair black spots, the grass flicker and the prep-screen background flicker. The set sits in `Profile::b4s_shader_flags` (the struct's last padding byte, so its size is unchanged).
- **Cache folders:** the default set uses the plain cache folder `<serial>`. Any other set uses `<serial>-sh<2 hex digits>`, so two sets never share SPIR-V.
- **Same set everywhere:** the runtime and b4s-shaderc both get the set from `B4sShaderFlagsFromEnv()`.
- **Prepare:** the helper only exports the recipe (metas, keys) and packs GCN code. It writes no SPIR-V, so the set does not concern it. The runtime translates the recipe with its own set.

| part (bit) | default | what changes |
|---|---|---|
| legacy (0x01) | on | v_mac/v_mad_legacy multiply as v_mul_legacy (0·x = 0) |
| rsq (0x40) | on | v_rsq/v_rcp/v_log_clamp give ±max_float instead of ±Inf (a normalized zero vector stays 0); v_rsq/v_rcp_legacy ±0 |
| minmax (0x08) | on | v_min/max(3)/med3 return the non-NaN operand (IEEE_MODE 0): NMin/NMax |
| clamp (0x10) | on | the clamp modifier maps NaN to 0 (DX10_CLAMP) |
| cvt (0x20) | off | f32 → i32/u32 give 0 for NaN and saturate |
| NANVIS (0x02) | off | diagnostic: magenta in MRT0 when a float colour export is NaN or Inf |
| INVARIANT (0x04) | off | Position decorated Invariant; NoContraction on the translator's position fix-ups |
| A2M (0x80) | off | `B4S_A2M=1\|msaa\|dither`: GCN alpha-to-mask as a test in the pixel shader (section "Alpha-to-mask" below) |

**Env values:**
- `B4S_SHADER_NANSAFE`: unset or `1` = default; `0` = none (the pre-toggle translation, byte for byte); `all` = every part (the dev8 set, 0x79); or a list such as `rsq,minmax,clamp`.
- `B4S_SHADER_NANVIS=1` and `B4S_SHADER_INVARIANT=1` add to whatever set is selected.

**Cost on the GPU:** Turnip's ir3 for the Adreno 710 (chip id 0x07010000), Mesa main built on rn4qsla, run over the freedreno drm-shim. Each translated module was compiled into a pipeline with a generated partner stage, and the VK_KHR_pipeline_executable_properties statistics were read.

| set | all 2,326 recipe FS | all 252 recipe VS | 126 Osaka dump FS | 136 Osaka dump VS |
|---|---|---|---|---|
| minmax | ±0 | ±0 | ±0 | ±0 |
| clamp | −9 instructions | ±0 | ±0 | ±0 |
| cvt | +0.29 % (3 shaders, +27 % each) | ±0 | +8.7 % | ±0 |
| rsq | +6.7 % | +3.1 % | +1.4 % | +3.4 % |
| legacy | +12.6 % | +5.5 % | +3.0 % | +6.4 % |
| **default 0x59** | **+19.2 %** | **+8.9 %** | **+4.5 %** | **+10.4 %** |
| all 0x79 | +19.5 % | +8.9 % | +13.2 % | +10.4 % |

- **Occupancy:** with 0x59, 714 of the 2,326 recipe FS and 16 of the 126 Osaka FS lose waves.
- **minmax and clamp cost nothing on Turnip.** NMin/NMax lower to the same min.f/max.f as FMin/FMax; they only keep NIR from NaN-unsafe rewrites.
- **cvt is left out of the default:** it cannot make a colour NaN, and it is the costliest part in the Osaka set.
- **Not yet known:** whether legacy is needed for the hair. rsq alone covers the normalize-of-zero NaN. A phone A/B at Hanbei, `B4S_SHADER_NANSAFE=rsq,minmax,clamp` against the default, decides whether legacy can leave the default too.

**Verified:**
- **Shader modes:** every shader in the Osaka pass dump has DX10_CLAMP=1, IEEE_MODE=0 and FLOAT_MODE 0xc0, read from SPI_SHADER_PGM_RSRC1 in the Gnmx structs.
- **Translation without the NaN rules** (`B4S_SHADER_NANSAFE=0`, and every build before 2026-12-03):
  - `v_mac_legacy_f32` and `v_mad_legacy_f32` are translated as IEEE multiply-adds.
  - `v_rsq_clamp_f32` is a plain rsq, which gives Inf at 0.
  - min/max use FMin/FMax and the clamp modifier uses FClamp. Both leave NaN undefined.
- **Opcode use** over the recipe's and the dump's 2,602 programs:
  - `v_mac_legacy_f32`: 32,406 uses in 2,188 programs.
  - `v_mad_legacy_f32`: 24,637 uses in 1,905 programs.
  - `v_rsq_clamp_f32`: 16,203 uses in 2,188 programs.
  - `v_max_f32`: 43,113 uses.
  - The clamp modifier: 1,126 uses.
  - Not used: the rcp/rsq legacy forms, `v_log_clamp`, med3 and min3/max3.
- **Why it matters:** with rsq_clamp, GCN normalizes a zero vector to 0. Without the rules the translation gives 0·Inf = NaN, and FMax/FClamp do not remove it.
- **SPIR-V output:**
  - With `B4S_SHADER_NANSAFE=0` (all toggles off), all 2,578 SPIR-V files are byte-identical to the translation before the toggles.
  - The default, `NANSAFE=1`, `all` and lists give exactly the SPIR-V of the matching `--shader-flags`. The Prepare path (helper → recipe.zip + subset pack → b4s-shaderc) gives byte-identical SPIR-V to the full pack + PC recipe.
  - Files that differ from the pre-toggle translation: the full set 2,368, NANVIS 2,324, INVARIANT 252 (the VS).
  - spirv-val is clean with each toggle on and with all three, including the slot layout.
  - The full set and the default grow the SPIR-V by about 8% (78.6 → 84.6 MB; SPIR-V instructions +10.5%).

## Alpha-to-mask (B4S_A2M; agent A2M, 2026-12-03)
The grass looks "a bit odd" on the phone: harsh edges. Until now the renderer did not decode DB_ALPHA_TO_MASK
(context register 0x2DC) and never set `alphaToCoverageEnable`, so a draw that relies on alpha-to-mask wrote
every pixel its shader did not kill itself.

### Does the game use it?
**Verified in the eboot** (disassembly of `build/out/boot-linked.bin`; image offsets):
- **One writer.** The only SET_CONTEXT_REG of 0x2DC in the image is Gnm's `setAlphaToMaskControl` at 0xee78f0
  (`c0016900, 2dc, value`). Its only callers are the two sites in the nDraw state-set helper 0xdc0b10 (0xdc0b75,
  0xdc0d77). Both write the raw dword at `BlendState+0x2c` when the BlendState changes (ndraw-native-feasibility.md
  §11). No other packet (1-5 registers starting at 0x2DC) is built anywhere. Our HLE default state (`gnmdriver_init.h`)
  and `Regs::SetDefaults` leave it 0.
- **How the value is made.** The BlendState constructor 0xd0dcd0 builds `+0x2c` with Gnm's AlphaToMaskControl helpers:
  `init` (0xeead90) stores 0xaa00, `setEnabled` (0xeeada0) takes bit 0 of the blend description's first dword,
  the threshold setter (0xeeadb0) is called with 2,2,2,2, and the round setter (0xeeade0) with 0.
  - So every BlendState has DB_ALPHA_TO_MASK = **0xaa00 (off) or 0xaa01 (on)**: offsets 2,2,2,2, OFFSET_ROUND 0.
  - That is AMD's **non-dithered** setting (the same pair radeonsi uses without dithering; `si_state.c`). The game
    never asks for the dithered screen-door.
- **Which BlendStates turn it on.**
  - Six are built in code (0xa99940, 0xacebc0, four in 0xb3e500). Their description dwords are 0xa0802 / 0x8020202:
    bit 0 clear.
  - The rest come from `nativePS4/BasaraShader/BasaraShaderPackage.mfx`, loaded by 0xdd78c0. Its record type 4 is a
    BlendState; 5, 6, 3/10 and 9 are depth-stencil, rasterizer, sampler and input layout, per the loader's jump table.
  - Of the mfx's 140 BlendStates exactly one has bit 0 set: **`BSAlphaToCoverage`** (record 761, description
    `01 02 00 00 01 00 00 0f ...`): alpha-to-mask on, blending off, all channels written.
  - The mfx also has the shader fragments `FAlphaToCoverage` and `FAlphaToCoverageROP` next to the `FAlphaTest*` family.
- **DB_EQAA (0x201) and PA_SC_AA_CONFIG (0x2F8):** the same scan finds no packet of the game's code that writes
  them. So DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES likely stays at its clear-state value (0 in this renderer: one
  sample). The counter prints both, to confirm.

**Inferred, not verified:**
- `sGrass` has a bool property `mUseAlphaToCoverage` at +0x10c. It is registered at 0xda60f1 and set to false
  by the constructor 0xda4ae0.
- No instruction reads +0x10c of the grass system directly, so how the flag reaches a BlendState (data, or a
  technique choice) is not traced.
- How a technique's pass names `BSAlphaToCoverage` is not traced either:
  - neither its name, its mfx hash (0xf3bd9025) nor any CRC form appears in the eboot or the shader packages;
  - the mfx itself holds no index reference to the record.
- So grass is the likely user, but whether any battle draw has the bit on is for the counter below to settle.

**Counter (BB_FRAME_STATS=1, always on, with or without the toggle).** Every 5 s it prints one line, counted at
`Rasterizer::Draw` on the GPU command thread:

```
A2M: <n> draws/frame with DB_ALPHA_TO_MASK on (<n>/frame without a float COL0 alpha), <n>/frame disabled by
DB_SHADER_CONTROL; B4S_A2M=<mode> (<how>); seen: 0x<value> (offsets a,b,c,d round r, EQAA a2m samples n,
AA_CONFIG samples n, COL0 <format>, target samples n) <n>/frame; ...
```

- The first number answers "does the game use it" per scene.
- The values confirm 0xaa01.
- The sample counts show whether the PS4 would have run the mask at 2 samples: the target is the game's 2x MSAA
  surface, which `BB_NO_MSAA` draws with one host sample.

### The register model used
- **Field meanings.** These come from the AMD Southern Islands 3D register reference (rev. 1.0, Nov. 2011), ch. 14,
  DB_ALPHA_TO_MASK. Evergreen's reference is the same.
  - ENABLE bit 0: "the sample mask is ANDed with a mask produced from the alpha value".
  - ALPHA_TO_MASK_OFFSET0-3 (bits 9:8 … 15:14) are the "dither threshold for pixel (0,0), (0,1), (1,0), (1,1) in
    each quad". Use "2 for non-dithered, or a unique 0-3 value for dithered".
  - OFFSET_ROUND (bit 16): "0 for a non-dithered look, 1 for a dithered look".
  - Overridden by DB_SHADER_CONTROL.ALPHA_TO_MASK_DISABLE.
  - SPI_SHADER_COL_FORMAT.COL0 must have a non-integer alpha (32_AR, FP16_ABGR, UNORM16_ABGR, SNORM16_ABGR,
    32_ABGR).
  - DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES (bits 14:12) is "how many samples of quality are generated for A2M".
- **Threshold.** With N mask samples, sample s is covered when `alpha >= (s + 1 - offset/4 - round/8) / N`.
  - The `offset/4/N` term is the model Xenia uses for the same fields on Xenos. Its comment in `registers.h`
    (`RB_COLORCONTROL`) is based on hardware tests on an Adreno 200: "the offsets lower the thresholds by
    (offset / 4 / sample count)". It notes that this makes 2,2,2,2 symmetric, matching AMD's "2 = non-dithered".
  - **Inferred:** the `round/8` term (half an offset step). With it, AMD's documented dithered set (3,1,0,2 with
    round 1, used by radeonsi and RADV) is also unbiased over a quad.
  - Quad position: pixel (x, y) with OFFSET1 = (0,1) and OFFSET2 = (1,0), as Xenia reads the Evergreen reference
    (inferred; all four offsets are equal in this game).
  - NaN alpha is not covered.
- **For the game's 0xaa01 at one sample:** a pixel is kept when alpha >= 0.5, a plain cut. GCN gives no
  screen-door here.

### The emulation (off by default)
`B4S_A2M` selects the mode. The test is only translated when the toggle is on.

| B4S_A2M | mask | one host sample (BB_NO_MSAA, default) |
|---|---|---|
| unset / 0 | none | as before, byte for byte |
| 1 | the game's register: 2,2,2,2, round 0, DB_EQAA's sample count (1) | alpha < 0.5 is discarded |
| msaa | the game's register, with the target's sample count (the PS4's 2x surface) | alpha < 0.25 discarded, 0.25-0.75 kept on a checkerboard, ≥ 0.75 kept: the 2x resolve's average, spread over pixels |
| dither | enable bit only; offsets 3,1,0,2 and round 1 (radeonsi/RADV dithered) | thresholds 0.125/0.875/0.625/0.375 over each 2x2 quad: a 5-level screen-door |

- **One host sample** (`BB_NO_MSAA`, the default):
  - `PipelineCache::BuildRuntimeInfo` puts the draw's state in `RuntimeInfo::hw.fs.b4s_a2m`. This is a u16 holding
    the offsets, round bit, log2 of the mask samples and COL0 format, from `video_core/renderer_vulkan/b4s_a2m.h`.
    It fills the struct's 2 bytes of tail padding (offset 214 of 216), so the `.meta` bytes and the PC recipe's
    layout are unchanged; checked on x86-64 and arm64.
  - The translator (`frontend/translate/export.cpp`) takes MRT0's exported alpha before the colour buffer's
    conversion and swizzle, as the DB does. It reads it in the COL0 format the state holds, so this also works
    with no colour buffer 0 (depth only). It stores the alpha to a new IR attribute `B4sAlphaToMask` (value 10,
    unused until now).
  - The SPIR-V backend (`EmitB4sAlphaToMask` in `emit_spirv_context_get_set.cpp`) computes the threshold and
    demotes the invocation when alpha is below it.
    - With equal offsets and one mask sample (the game's case) it is one compare against a constant.
    - Otherwise it reads the host `gl_FragCoord` (not the attribute path, which scales reduced targets) for the
      quad offset and, for N > 1, a 4x4 Bayer index (s = its top log2 N bits).
- **The game's MSAA on** (`BB_NO_MSAA=0`): no shader change. `GraphicsPipelineKey::b4s_alpha_to_coverage` sets
  Vulkan's `alphaToCoverageEnable`, only when the fragment shader writes MRT0. It is a bit in the key's existing
  depth bitfield, 0 unless the toggle is on.
- **Cache:** the toggle adds `B4sA2m` (0x80) to `Profile::b4s_shader_flags`, so its cache folder is `<serial>-shd9`
  (`-sh80` with `NANSAFE=0`). All three modes share it: the offsets and sample count are part of each permutation's
  runtime info. The first start with the toggle recompiles, as with NANSAFE.
- **Cost on the GPU:** the default case adds one compare and a demote, but only for draws with alpha-to-mask. A
  demote turns off early depth (LRZ on Turnip) for those pipelines. GCN's DB does the same for A2M unless
  DEPTH_BEFORE_SHADER. Not measured with ir3.

### Validation (b4s-shaderc on rn4qsla, PC recipe + full GCN pack, `~/ag/a2m`)
`b4s-shaderc --a2m VALUE[:LOG2]` (test only) gives every pixel shader the state a draw with that register would
get. It is applied to 2,390 of the recipe's 2,403 FS permutations; 13 have no float COL0 alpha.

| check | result |
|---|---|
| default flags (0x59), translator before vs after | 2,578 SPIR-V + failures.txt byte-identical |
| `--shader-flags 0` before vs after | byte-identical |
| flag 0xd9 without state; state without flag (`--a2m 0xaa01`, 0x59) | byte-identical to the default |
| `--a2m 0xaa01` (the game), `0xaa01:1` (N=2, msaa), `0x18701` (dither), `0x18701:2` (dither, N=4), and with flags 0x80 | `spirv-val --target-env vulkan1.3`: 2,655 of 2,655 valid each |

- With the state on, the 77 permutations that fail the "same resources" check by default pass.
  - Their exported alpha is computed from a buffer read, but this translation never stores it to the host target
    (checked on one: RT0's swizzle does not take export component 3). So by default the read is dead and the
    buffer is missing.
  - The alpha-to-mask test keeps the read alive, as the PC build that recorded them did, for whatever reason.
  - The state changes nothing else, so this holds for all 77.
  - Their alpha reaches no host target: a candidate set of alpha-to-mask users (inferred).
- libmain with these changes: sha256 `0be2c876bc0ddb24c671c296b4e0d6363298ac359b8e4dce99fa01b0025f9d4f`
  (`~/ag/a2m/out/libmain.so`, the merged tree with the other agents' work of the moment, built 2026-12-03 16:08).

### Phone test
1. **Counter only (no visual change):** `BB_FRAME_STATS=1`.
   - Play a battle on a grassy stage and read the `A2M:` lines.
   - Expect draws/frame > 0 with `0xaa01 (offsets 2,2,2,2 round 0 …)` if the grass uses it.
   - Note the AA_CONFIG and target sample counts.
   - A 0 in every scene means the game never turns it on, and the harsh grass has another cause.
2. **Emulation:** add one of `B4S_A2M=1`, `B4S_A2M=msaa`, `B4S_A2M=dither` (first start recompiles).
   - Same spot, screenshot each, and look at the grass blade edges and tree leaves.
   - `1` should cut the cards' transparent parts at alpha 0.5 (hard edges, no fringe).
   - `msaa` should give a checkerboard fringe, the PS4's 2x look at one sample.
   - `dither` should give a finer 2x2 screen-door.
   - Check that the `A2M:` line says `test in the shader`, and that nothing else got holes.
3. If one looks right, keep it in env.txt until it is made a default.

## Next
1. **Prepare helper** (launcher / libmain; owner to assign):
   - Recipe → program list.
   - Inflate `nativePS4/sa/PS4/*.arc` → subset `gcn_shaders.bin` (format and parser in `tools/shader/spk_pack.py`).
   - Set `BB_GCN_SHADERS` / `BB_SHADER_RECIPE` in GameActivity.
   - Recipe sources: the player's own cache zip, or an imported one.
2. **Renderer** (owner to assign):
   - Run PrebuildFromRecipe's translation loop and WarmUp's pipeline creation on 4 threads.
   - Create the hot battle pipelines first.
3. **Exact profile:**
   - Read the phone's `profile.bin` from its cache dir (next phone session) and make `turnip-a710` exact.
   - Then compare the tool's SPIR-V with the phone's cached `.spv` for the same permutations. This gives a byte-for-byte reference.
4. **With DRAW:**
   - Wire the slot layout into nDraw (contract above), then PM4's `BindResources` (GPU).
   - Check the IRO against what the Shdr input-usage slots predict.
   - UBO-dynamic CBs behind their own switch, once the CB ring has dynamic offsets.
