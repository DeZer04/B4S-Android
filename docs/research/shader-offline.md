# Offline shader translation (roadmap 3.2): status

Agent LIFT, 2026-12-02. Paused by the owner after the first round. Below: what is done, what is still open, and the next steps.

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

## Open
1. **A host CLI around the runtime's translator** (replay mode, no Vulkan): translate every recipe `.meta` with the BBGCN002 pack, time it, validate with spirv-val, and diff permutations of the same program to see which spec fields actually vary.
   - Build plan, from the dependency survey:
     - all of `shadps4/shader_recompiler/**`;
     - `video_core/amdgpu/pixel_format.cpp`;
     - `shim/common/{assert,logging/log}.cpp`;
     - `common/{io_file,path_util,error,string_util,thread,signal_context,decoder}.cpp`;
     - sirit, magic_enum, miniz, Boost headers (third_party/deps), fmt (FEX External), and xbyak on x86 or the `srt_vm` bytecode walker (`-DB4S_SRT_HOST_TEST`) to match the phone.
   - Stub or shadow: `shader_info_collection_pass.cpp`'s unused `buffer_cache.h` include, `runtime_disabled_optimizations`, `AmdGpu::BbNoMsaa`.
   - The host has clang 18, cmake, ninja, spirv-tools and Vulkan headers. It has no fmt, Boost or Zydis packages, so those must be vendored.
   - Not started (paused before the build).
2. **Translation cost** on the host, then on a phone core: is translating at Prepare cheap enough?
3. **Where permutations come from for a first run:** the recipe is recorded draw state.
   - Options:
     - (a) the player's own cache, which only helps after a first play;
     - (b) record a recipe on the player's PC;
     - (c) synthesize specializations from the package metadata (Shdr resource and input-usage tables → IRO) plus pass objects, InputLayouts and texture formats; needs DRAW's per-pass dump;
     - (d) translate at load time, when a package or pass is created, instead of at first draw.
   - (c)+(d) is the only route that covers a first run without shipping recorded data.

## Next (when resumed)
1. Build the CLI on rn4qsla (vendored deps, `~/ag/recomp/lift/shader/`) and run it over `pc_recipe.zip`. Report: shaders/s, failures, SPIR-V validity, and the fields that differ between permutations of one program.
2. Phone delivery design:
   - At the launcher's Prepare step, `spk_pack` logic (Java or a libmain helper) builds `gcn_shaders.bin` from the player's `nativePS4/sa/PS4`.
   - The runtime's existing `PrebuildFromRecipe` path then translates and creates pipelines during loading. Moving it from first start to Prepare needs a Vulkan device in the launcher process.
   - Pre-create the ~150 hot battle pipelines into the VkPipelineCache (`pipeline.bin`).
3. **With DRAW** (nDraw native front end, ndraw-native-design.md §9.1). Agreed: key = code hash + stage + InputLayout elements + IRO, with no guest pointers.
   - DRAW is adding per-pass records with code bytes to `B4S_NDRAW_DUMP`.
   - From those: an API-slot binding table per program (class, slot → binding, descriptor type) and vertex attribute locations by InputLayout element.
   - The IRO can probably be computed offline from the Shdr input-usage slots (Gnmx generateInputResourceOffsetTable). Check that against the dump.
   - Today all buffers are storage buffers in one push-descriptor set whose binding numbers accumulate across stages. A slot-addressed layout with dynamic-offset UBOs for the CB ring needs a change in the SPIR-V backend's binding assignment.
