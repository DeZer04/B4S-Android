# Blue/magenta flood at Nobunaga's Basara attack on a Mali (2026-12-09)

**Status:** the cause is narrowed from the video, the tester logs, the game's shader pack and the renderer source.
One step is suspected, not seen: that the effect's pixel shader exports NaN in blue, and that a Mali blends a NaN
as 1.0. The fix is `B4S_NAN_EXPORT` in libmain. It is built (no new warnings), host-tested and checked over the
PC recipe with spirv-val. It has not run on a phone.

## Short answer

- **What breaks.** Only the blue channel is wrong, and only where the effect's mesh covers the screen. It fades in
  and out with the effect (0.2 s each way). Red and green go on from the frames before and after. So this is
  not a red/blue swap, a stale or missing render target, or the widescreen margin.
- **Where it comes from (suspected).** The effect's pixel shader exports NaN in blue to the scene target
  (R8G8B8A8 UNORM). GCN's colour buffer turns a NaN exported to a UNORM/SNORM/SRGB target into 0 before it blends
  (the D3D rule), so on the PS4 blue goes dark: the dark red the PS4 shows. Adreno shows NaN black too (the
  Hanbei hair spots, [shader-offline.md](shader-offline.md)). Vulkan leaves NaN there undefined. A Mali that
  blends the NaN as 1.0 gives exactly the measured ramp to 255.
- **Not the setting combination.** Neither Ringan, widescreen nor the BC transcode is needed. A Mali-G925 tester
  (dev47) reported "pink areas for a few seconds" on Kualitas with shadows, full textures, no transcode (it came
  in dev49) and no widescreen layer. The device-independent part is the NaN itself, which every GPU computes from
  the same SPIR-V; only its conversion differs.
- **Fix, `B4S_NAN_EXPORT=auto` (default) | `on` | `off`.** The translator does GCN's conversion itself. Each
  component exported to a fixed-point target (UNORM, SNORM, SRGB, no number conversion) is 0 where it is NaN,
  with one IsNan and one select. Every other value is as before (the target clamps it as it did).
  - `auto` is on only on Arm GPUs (Vulkan vendor 0x13B5), and off while `B4S_SHADER_NANVIS=1` wants the raw
    exports.
  - Mali gets its own shader cache folder (`-nx`). Adreno and Xclipse: same SPIR-V, same folder, one new log line.

## 1. The video (verified)

Infinix GT 20 Pro (Mali-G610 MC6, PanVK faux123 v1.1.9). Settings: Ringan + no shadows + `wide 1080x480`, 60 fps
cap, `B4S_TEX_MEM=low`, BC transcode on. The recording is 1084x480 (13.5 s). Frames were taken with ffmpeg. Means
are over the scene area away from the HUD (frames scaled to 271x120, x 80-190, y 20-70).

| t (s) | R | G | B | share of pixels with B ≥ 240 |
|---|---|---|---|---|
| 4.30 | 191 | 56 | 66 | 0.00 (the red burst, correct) |
| 4.35 / 4.40 / 4.45 | 193 / 189 / 179 | 56 / 55 / 54 | 103 / 133 / 180 | ≤ 0.02 |
| 4.50 - 4.95 | 155 → 100 | 51 → 56 | 248 | 0.91-0.93 |
| 5.00 - 6.05 (camera cut, close-up, correct) | 51-72 | 28-32 | 26-30 | 0 |
| 6.10 | 58 | 20 | 248 | 0.93 |
| 6.10 - 11.96 | 57-229 | 20-93 | 248-249 | 0.90-0.93 |
| 12.01 / 12.06 / 12.11 / 12.16 / 12.21 | 61 / 66 / 68 / 78 / 84 | 49 / 53 / 56 / 64 / 71 | 213 / 163 / 97 / 67 / 50 | 0.12 → 0 |

- **Blue only.** Over the cut at 6.05 → 6.10, red goes 54 → 58 and green 29 → 20, while blue jumps 28 → 248.
  Inside the flood the pixels are (100, 83, 255), (30, 24, 255), (56, 56, 255), (220, 53, 255): red and green
  are a dark red/grey scene, and blue is clipped. With blue at 0 that is the PS4's dark red/purple/black look. A
  red/blue swap would move red as well.
- **A fade, not a switch.** The ramp at 4.35-4.50 and 12.01-12.21 fits `B = k·1.0 + (1-k)·B_scene`, with the
  effect's alpha k going 0 → 1 and back. Red and green dim slightly toward the effect's own colour as k grows.
- **The effect's mesh, not the screen.** Outside it the colours are normal, for example (75, 57, 48) and
  (50, 32, 16) at the left and right edges at 4.75 s, and a red strip at the right edge at 9.0 s. The borders are
  slanted and curved and move with the camera. They are not the 16:9 edge of the 1080-wide image.
- **The game's 3D pass.** The HUD drawn over the flood keeps its colours (the red HP bar at the top left).

## 2. What it is not (verified unless marked)

- **Partial colour exports.** The game's 63,968 pixel shaders were scanned (the full GCN pack on rn4qsla). All 63,263 MRT0 exports are compressed with all four components (`en=0xF`). There are 19
  R-only f32 exports and no MRT1-7. So no component is left undefined by the translation.
- **Unsupported formats.** PanVK lacks A2B10G10R10 SNORM sampling and rendering, R5G5B5A1, and others (the start
  warnings). But the renderer logs every image it makes in a refused format (`image format ... is not
  supported`), and the GT 20 Pro logs (102 + 7 min) have none.
- **The 1x1 fallback images** (`no usable Vulkan format ... 1x1 fallback`, screen-sized 8 bpp): these appear in 290
  of the 324 tester logs, on every GPU. They are not a Mali signal. (Side note: that 1x1 image is never written,
  so its contents are undefined; it is unrelated here.)
- **The BC transcode.** EAC/ETC2 keep every channel's meaning (BC4 → R11, BC5 → RG11, BC1/2/3/7 → ETC2), at
  ~41-50 dB ([mali-bc-transcode-2026-12-08.md](mali-bc-transcode-2026-12-08.md)). An encoding error cannot clip
  one channel over a whole mesh and fade it with the effect. The G925 report has no transcode.
- **Ringan's skipped filters** (DOF, bokeh, bloom, god rays, motion blur). A target they no longer write would be
  stale everywhere it is read. It would not fade with the effect, and it would not keep red and green. The G925
  report is Kualitas.
- **Widescreen.** The flood ends at the mesh, not at the 16:9 margin (section 1).
- **log2(0) on Mali.** `v_log_f32` (pow) is in 56,215 of the 63,968 pixel shaders (306,585 uses). If a Mali got
  `pow(0, y)` wrong, every black texel under a gamma curve would show it all the time.

## 3. The mechanism (suspected) and the fix

- **GCN.** Every shader in the Osaka dump runs with DX10_CLAMP and IEEE_MODE 0 ([shader-offline.md](shader-offline.md)).
  The colour buffer converts a fixed-point export with NaN → 0 before it blends.
- **B4S's NaN rules.** They already copy GCN inside the shader (legacy multiply, rsq/rcp clamp, min/max, clamp
  modifier), but not this conversion at the export. NaN from an IEEE 0·Inf, Inf-Inf or sqrt(<0) in a shader's own
  arithmetic is NaN on GCN too. The colour buffer hides it there, and Adreno happens to as well.
- **The Mali.** Vulkan does not define a NaN reaching a UNORM attachment. "Blends as 1.0" is the reading that fits
  section 1 (a smooth ramp to 255 with the effect's alpha). It also fits the G925's pink: a red scene plus full
  blue.

**Change** (`B4S_NAN_EXPORT`, in `shader_recompiler/b4s_shader_flags.h`):

- `Translator::ExportRenderTarget` (`frontend/translate/export.cpp`): when the switch is on and the target's number
  format is UNORM, SNORM or SRGB with no number conversion (`B4sNanExportFixedPoint`), each exported component is
  `IsNan(x) ? 0 : x`. That is applied before the swizzle's number conversion and the self-scale square.
- `PipelineCache` (`vk_pipeline_cache.cpp`) decides the switch from the GPU vendor before the cache folder is
  named (`B4sSetNanExport`) and logs one line:
  `Shaders: NaN in fixed-point colour exports becomes 0 as on GCN (B4S_NAN_EXPORT=auto; an Arm GPU), cache folder suffix -nx`.
- `B4sShaderCacheSuffix` adds `-nx` while it is on, so the two translations never share SPIR-V. While it is off,
  the folder name and the SPIR-V are unchanged.
- `b4s-shaderc` (`tools/shader/shaderc/main.cpp`) takes the same switch. Its profiles are Adreno's, so `auto` is
  off there; use `B4S_NAN_EXPORT=on` for a Mali's translation.
- `docs/DEVELOPMENT.md`: the row in the flags table.

## 4. Checks

- **Host test** `tools/bench/nan_export_test.sh` (clang++-18 on rn4qsla, `-Wall -Wextra`, no warnings, all pass).
  It covers:
  - the env words (`auto`/`otomatis`, `on`/`1`/`nyala`, `off`/`0`/`mati`);
  - `auto` on Arm only, and off with NANVIS;
  - the fixed-point predicate, against the enum values in `pixel_format.h`;
  - the cache folder suffix: empty while off on Adreno, `-nx`, `-nfsg-nx`;
  - a colour-buffer model of the video's blue ramp: NaN blended as 1.0 climbs to 255, while GCN's rule and the
    export's select both darken to 0, and non-NaN values are unchanged.
- **libmain and the SPIR-V over the PC recipe:** section 6.

## 5. Risk

- **Mali, first start after the update:** the `-nx` folder is empty, so the warm-up loads nothing and pipelines
  compile as the game meets them (stutter during the first scenes, as after any translation change). The old
  folder stays on disk. `B4S_NAN_EXPORT=off` goes back to it.
- **Cost:** at most two ALU instructions per exported component (four components on MRT0). That is the only
  change on a Mali.
- **Picture:** only a NaN changes. It now gives what the PS4 gives. Float and integer targets keep their bits
  (GCN keeps NaN there too).
- **Adreno, Xclipse:** nothing changes (same SPIR-V, same cache folder).
- **If the flood is not a NaN** (for example a +Inf only the Mali computes), the switch does not change it. NANVIS
  tells which (section 7).

## 6. Build and validation results

- **libmain** (rn4qsla, `~/ag/flood`, NDK r28c, the 1.0.4 cmake line, under `b4s-ps4.buildlock`):
  - 615/615 steps; 280 warnings, the same as `~/ag/depth`'s 1.0.4 build, with 0 lines only in this build and none
    in the touched files.
  - Stripped `libmain.so`: 21,118,912 bytes, SHA-256 `3bfba7c198f76187d6d5bc72e1b107424a271288fd7088d67b67c4ec4e207d2a`
    (md5 `7a05602a29500d4c57b30ad9bc62ac37`).
  - The base files on rn4qsla were checked against e4fd06c (md5) before the three runtime files were copied over
    them byte for byte (CRLF kept).
- **b4s-shaderc** from this tree (clang 18): the PC recipe (2,578 modules) against the full GCN pack, with
  `B4S_NAN_EXPORT=off` and `on`.
  - **off:** suffix "". The export's code path is the old one (no instruction is added while off). This was not
    compared byte for byte with a pre-change build.
  - **on:** suffix `-nx`. 2,312 modules differ. All are pixel shaders, and each has more `OpIsNan` (an IsNan +
    select before each `frag_color` store).
  - **Unchanged:** the 252 vertex shaders and 14 pixel shaders without a fixed-point colour export.
  - `spirv-val --target-env vulkan1.3`: 0 failures in either set. The 5 `failed:resources-differ` recipe entries are
    the same in both runs (they predate this change).
- **Method notes:**
  - The export scan of section 2 decoded every program in the pack (CI encodings, EXP target/en/compr) with a
    60-line script.
  - The video numbers come from ffmpeg frames and PIL means.
  - Both scripts are in the session scratchpad, not in the repository (they read game-derived data).

## 7. What the tester should try (GT 20 Pro; also the G925 owner)

1. **New libmain, no env.txt lines.** `game.log` must have `Shaders: NaN in fixed-point colour exports becomes 0
   as on GCN (B4S_NAN_EXPORT=auto; an Arm GPU), cache folder suffix -nx`. Expect stutter at first (shaders
   rebuilt). Do Nobunaga's Basara attack again and record it.
   - **Expected:** dark red/purple, no blue/magenta flood.
2. **A/B:** in `/sdcard/B4S/env.txt` put `B4S_NAN_EXPORT=off` and repeat. The flood should come back. Remove the
   line afterwards.
3. **Only if step 1 still floods:** in env.txt put `B4S_SHADER_NANVIS=1` and repeat.
   - If the effect area turns flat, pure magenta (no scene detail): the export is NaN or Inf. Then step 1 not
     helping means +Inf: send the video.
   - If the flood looks the same: not NaN/Inf. Next is `B4S_BC_TRANSCODE=off`, then "Mode aman" (all code under
     FEX).
   - Remove the line afterwards.
4. **Optional, the owner on the Poco X6:** `B4S_SHADER_NANVIS=1` at the same attack. Magenta there too means the
   NaN is computed on every GPU and only the Mali shows it.

Widescreen and the preset need no A/B (section 2). If the tester wants to, Kualitas without Layar lebar on the old
libmain should still flood.

## 8. Later the same day: the Oda device loss is not this switch

A POCO X7 Pro (Mali-G720, JimVulkan r10) on 1.1 (108) lost the device twice "while playing Oda" (kbase exception
0x88, GPU_SHAREABILITY_FAULT). [mali-0x88-native-surface-2026-12-09.md](mali-0x88-native-surface-2026-12-09.md) clears
`B4S_NAN_EXPORT`:

- The fault was an **atomic** memory access. The switch adds exactly 4 `OpIsNan` and 4 `OpSelect` to each changed
  module (2,312 of the 2,578 recipe modules). There is no memory operation in either set, and spirv-val is clean.
- The game's shader pack has no atomics at all.
- The same fault hit a Mali-G925 on dev47, before this switch existed.
- The trigger was the "Resolusi layar HP" surface: 6 of 6 r10 sessions at the screen's size lost the device. The fix
  is `B4S_MALI_SURFACE`.

The flood fix stays on.
