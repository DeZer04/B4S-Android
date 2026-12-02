# B4S-Android: credits and notices

B4S-Android runs Sengoku Basara 4 Sumeragi (PS4, CUSA01159, update 01.02) on Android: the game's
x86-64 code under FEXCore, the PS4 system libraries re-implemented per function, the GPU commands
translated to Vulkan. No game files are included; the player uses a dump of their own copy.

It is built on other people's work. Files taken from them keep their original headers; where
B4S-Android changed them, the change is marked `B4S:` in the file, with the date and, for code
taken from another tree, its source commit.

## The work it is built on

| Work | Author | License | What B4S-Android uses |
|---|---|---|---|
| **Basara-4-Sumeragi-Native-PC** (commit `9fa72fd`, v2.1.2) | krixsan | GPL-2.0-or-later | the base: the runtime in `runtime/pcport/`, the renderer in `runtime/gpu/`, the game patch generator (`launcher/basara4_patches.py`, used by `tools/bbprobe/make_patches.py`) |
| **SpartanPort** (formerly `gow3_pc`), the PC runtime krixsan's port descends from | Felipe Prado | GPL-2.0-or-later | through krixsan's tree (loader, runtime, CPU checks) |
| **bloodborne_pc for Windows**, the fork SpartanPort comes from | Supermedo (Mohammed Albarghouthi) | GPL-2.0-or-later | through SpartanPort |
| **bloodborne_pc**, the original native port | deadinside28 | GPL-2.0-or-later | through bloodborne_pc for Windows |
| **shadPS4** video core: PS4 GPU commands and shader translation to Vulkan; header layouts used as a reference; its .pkg reader (`pkg.cpp`, `pfs.h`, `crypto.cpp`) as the reference for the launcher's | shadPS4 team | GPL-2.0-or-later | `runtime/gpu/shadps4/`; `app/.../pkg/`, `runtime/b4s/pkgfs.c` (written after it) |
| Video-core rendering fixes (blend, depth/stencil, image aliasing) in the SpartanPort lineage | cuesta4 | GPL-2.0-or-later | through krixsan's video core |
| **Basara 4 PC** (razzconnect/basara4-native-pc, commit `2101b12`) | Razz | GPL-2.0-or-later | see below |
| 60 FPS unlock idea for this game (PS-Game-Patch) | illusion | see its repository | the adb test loader's `--unlock-fps` (off on phones) |

### Razz's code

Taken directly (2026-12-01, from commit `2101b12`):
- `tools/bbprobe/make_patches.py`: the 2D effect position fix for GUI nodes (`e2d_node_pos_patch`) and the
  render sizes rounded to whole motion blur tiles (`render_size`), Razz's commits `22c4460`, `fc1ff3f`, `f0fff97`.
- `runtime/gpu/shadps4/video_core/texture_cache/overlap_resolution.h` and its use in `texture_cache.cpp`
  `FindImage` (the cutscene double picture, Razz's `3e2a466`).
- The `CopyImage` extent clamp in `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp` (Razz's `94ba6d1`).
- `runtime/pcport/runtime_ngs2_graph.c`: the Ngs2 sound graph from Razz's `src/runtime_offline.c`
  (`B4S_NGS2=graph`; the file lists what B4S changed).

Already in krixsan's tree, so also Razz's work:
- parts of `launcher/basara4_patches.py` (headed "by Razz & krixsan"), among them the frame limiter patch;
- the LibAtrac9 hardening against damaged streams (krixsan's copy dropped the "(Razz)" tags in its comments).

Not taken: Razz's AudioOut (B4S keeps its own queue logic), its launcher, overlay, cheats and the
GoldHEN cheat data (GPL-3.0, with its own attribution terms).

## Third-party components

| Component | License | Where |
|---|---|---|
| FEX-Emu (FEXCore) | MIT | `third_party/FEX` (B4S patches in `patches/fex`) |
| FEX's own dependencies built into FEXCore: fmt, xxHash, rpmalloc, jemalloc, cephes, SoftFloat-3e, vixl, unordered_dense | their own licenses | `third_party/FEX/External` |
| SDL3 | zlib | from `U3Wii-Android/third_party/deps/SDL` (read-only) |
| libadrenotools, linkernsbypass | BSD-2-Clause | from `U3Wii-Android/third_party/src/libadrenotools` (read-only) |
| Mesa Turnip (Vulkan driver for Adreno), the bundled build by Vauzi (Turnip-710 v4.6) | MIT | `third_party/drivers/vauzi-710-v4.6` (an asset in the APK) |
| Mesa Turnip builds from whitebelyash's AdrenoToolsDrivers (github.com/whitebelyash/AdrenoToolsDrivers), downloaded by the player on request (Pengaturan > Driver GPU > Unduh driver); not in the APK | MIT (Mesa) | `/sdcard/B4S/driver/<package>/` on the phone, with its meta.json |
| LibAtrac9 | MIT | from krixsan's tree (`third_party/LibAtrac9`) |
| Vulkan-Headers | Apache-2.0 / MIT | `third_party/deps/Vulkan-Headers` |
| Vulkan Memory Allocator | MIT | `third_party/deps/VulkanMemoryAllocator` |
| Boost | BSL-1.0 | `third_party/deps/boost` |
| robin-map | MIT | `third_party/deps/robin-map` |
| AMD FidelityFX (FSR-Vulkan) | MIT (see its NOTICE.md for the distribution boundary) | `runtime/gpu/third_party/fsr-vulkan` |
| Dear ImGui | MIT | `runtime/gpu/third_party/imgui` |
| sirit, SPIRV-Headers | their own licenses | `runtime/gpu/third_party/sirit` |
| xbyak | BSD-3-Clause | `runtime/gpu/third_party/xbyak` |
| miniz | MIT | `runtime/gpu/third_party/miniz` |
| magic_enum | MIT | `runtime/gpu/third_party/magic_enum` |
| half | MIT | `runtime/gpu/third_party/half` |
| DejaVu Sans font | Bitstream Vera / DejaVu license | `runtime/gpu/third_party/fonts` |
| LLVM libc++ (static, from the Android NDK) | Apache-2.0 with LLVM exceptions | the NDK |

Each component's own license file is in its folder (or in the folder it is used from).

## License of the combination

The PS4 runtime and renderer are GPL-2.0-or-later. PLAN.md records the plan to ship the combination as
GPL-3.0 (with the sibling ports' GPLv3 code) with its source published.
