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
- 4 threads share one dedup table.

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
- **Next:** from DRAW's per-pass dump, map each resource's sharp location (user SGPR or table dword) through the IRO to (class, API slot) and emit the binding table next to the SPIR-V. That is the step that removes binding-start permutations (74 of the 75 extra permutations above).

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
   - From its per-pass dump: map each resource's sharp location through the IRO to (class, API slot) and emit a binding table per program.
   - Check the IRO against what the Shdr input-usage slots predict.
   - Prepare the SPIR-V backend change for slot-addressed bindings (dynamic-offset UBOs for the CB ring instead of SSBOs in one push set).
