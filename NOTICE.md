# Basara 4 Sumeragi (formerly B4S-Android): credits and notices

Basara 4 Sumeragi is an unofficial fan port of Sengoku Basara 4 Sumeragi (PS4, Japan, CUSA01159, update
01.02) to Android: the game's x86-64 code recompiled ahead of time to arm64 (FEXCore runs what the module
leaves out), the PS4 system libraries re-implemented per function, the GPU commands translated to Vulkan.
No game files are included; the player uses the game files of their own copy. It is not affiliated with or
endorsed by Capcom or Sony Interactive Entertainment. "Sengoku BASARA" is a trademark of Capcom.

## License

The project as a whole is licensed under the GNU General Public License, version 2 or (at your option) any
later version (**GPL-2.0-or-later**). The full text is in [LICENSE](LICENSE).

Files that carry their own license header, or sit in a folder with its own license file, keep that license:
tools under another license (MIT, for example) and the third-party code, fonts and icons listed below.

It is built on other people's work. Files taken from them keep their original headers; where
Basara 4 Sumeragi changed them, the change is marked `B4S:` in the file, with the date and, for code
taken from another tree, its source commit.

## The work it is built on

| Work | Author | License | What Basara 4 Sumeragi uses |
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
| Snapdragon Game Super Resolution 1 (SnapdragonStudios/snapdragon-gsr @ `d926f07`), the presenter's "Penajam gambar" pass, compiled into libmain.so | BSD-3-Clause (below) | `third_party/deps/snapdragon-gsr` (fetched by `tools/deps/fetch_deps.sh deps`; made into its Vulkan variant by `runtime/gpu/compat/sgsr_vulkan.cmake`) |
| Dear ImGui | MIT | `runtime/gpu/third_party/imgui` |
| sirit, SPIRV-Headers | their own licenses | `runtime/gpu/third_party/sirit` |
| xbyak | BSD-3-Clause | `runtime/gpu/third_party/xbyak` |
| miniz | MIT | `runtime/gpu/third_party/miniz` |
| magic_enum | MIT | `runtime/gpu/third_party/magic_enum` |
| half | MIT | `runtime/gpu/third_party/half` |
| DejaVu Sans font | Bitstream Vera / DejaVu license | `runtime/gpu/third_party/fonts` |
| LLVM libc++ (static, from the Android NDK) | Apache-2.0 with LLVM exceptions | the NDK |
| Feather icons (Cole Bemis), the launcher's line icons (see below) | MIT | `app/src/main/res/drawable/ic_*.xml` |
| **Shippori Mincho B1** ExtraBold (The Shippori Mincho Project Authors, github.com/fontdasu/ShipporiMincho, from google/fonts), the launcher's display face, subset to the characters it shows | SIL OFL 1.1 (`app/src/main/assets/OFL-ShipporiMinchoB1.txt`) | `app/src/main/res/font/b4s_display.ttf` (`tools/app/make_fonts.py`); the same file in `site/fonts/` (the download page, with the licence text) |
| **M PLUS 2** (The M+ FONTS Project Authors, github.com/coz-m/MPLUS_FONTS, from google/fonts), the launcher's text face at 400/500/700, instanced from the variable font and subset | SIL OFL 1.1 (`app/src/main/assets/OFL-MPLUS2.txt`) | `app/src/main/res/font/b4s_body*.ttf` (`tools/app/make_fonts.py`); `b4s_body.ttf` and `b4s_body_bold.ttf` also in `site/fonts/` (the download page, with the licence text) |
| **Bloodframe** (ducvd89/bloodframe @ `c290275`): `libbloodframe.so` in the APK, the optional frame generation, loaded only when it is on; Lossless Scaling Frame Generation 3.1 on Vulkan, based on **lsfg-vk 1.0** by PancakeTAS via **GameNative's Android fork** (lsfg-vk-android) by Ragnarok93 | MIT (below) | `third_party/ext/bloodframe` (`tools/deps/fetch_deps.sh framegen`, built by `tools/framegen/build_bloodframe.sh`); the host side is B4S-Android's own `runtime/gpu/shim/b4s_framegen.cpp` |
| dxbc (in libbloodframe.so; from GameNative/dxbc @ `78ab59a`, PancakeTAS's repository being gone) | zlib (below) | `third_party/ext/bloodframe/thirdparty/dxbc` |
| pe-parse (in libbloodframe.so) | MIT (below) | `third_party/ext/bloodframe/thirdparty/pe-parse` |
| volk (in libbloodframe.so) | MIT (below) | `third_party/ext/bloodframe/thirdparty/volk` |

Each component's own license file is in its folder (or in the folder it is used from).

### Snapdragon Game Super Resolution

The APK carries Snapdragon GSR 1's fragment shader, compiled to SPIR-V. Its license:

```
Copyright (c) 2023, Qualcomm Innovation Center, Inc. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software
   without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
```

The shader file itself carries "Copyright (c) 2025, Qualcomm Innovation Center, Inc." under the same
license (SPDX BSD-3-Clause). Basara 4 Sumeragi is not endorsed by Qualcomm; "Snapdragon GSR" in the launcher
names the technique.

### Frame generation (Bloodframe) and Lossless Scaling

`libbloodframe.so` is loaded only when the player turns frame generation on and has imported their own
`Lossless.dll`. **Lossless Scaling and its `Lossless.dll` are not included and never redistributed**: the
player supplies the file from their own copy of Lossless Scaling (Steam app 993090); the launcher copies it
into the app's private storage after checking its headers, and the library reads the frame generation shaders
out of it as data, never running it. Basara 4 Sumeragi is not affiliated with Lossless Scaling (THS) or with lsfg-vk;
"Lossless Scaling" names the product the feature is compatible with. Licenses of what is in the library:

```
Bloodframe / lsfg-vk (MIT)
Copyright (c) 2025 lsfg-vk
Copyright (c) 2026 Cid (ducvd89), for the changes and additions of Bloodframe

pe-parse (MIT)
Copyright (c) 2013 Andrew Ruef

volk (MIT)
Copyright (c) 2018-2025 Arseny Kapoulkine

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

```
dxbc (zlib/libpng license)
Copyright (c) 2017 Philip Rebohle
Copyright (c) 2019 Joshua Ashton
Copyright (c) 2019 Robin Kertels
Copyright (c) 2023 Jeffrey Ellison

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

- The origin of this software must not be misrepresented; you must not
  claim that you wrote the original software. If you use this software
  in a product, an acknowledgment in the product documentation would be
  appreciated but is not required.

- Altered source versions must be plainly marked as such, and must not
  be misrepresented as being the original software.

- This notice may not be removed or altered from any source distribution.
```

### The launcher's look and the game's art

The launcher's theme (direction B "Zirah Emas", 2026-12-10) is drawn for this project: the B4S crest
(`app/src/main/res/drawable/b4s_crest.xml`), the armour-scale (kozane) band, the lace and the cut-corner plates
(`Shapes.java`) and the globe icon. The app's logo, the kabuto with the mitsudomoe crest (the launcher icon and the
emblem in the launcher; Basara 4 Sumeragi Lite's with its "lite" banner), is the project's own, made by the owner
(2026-12-11).
**No Capcom artwork, logo or character art is in the APK or in this repository.**
Pictures of the game (its key art, logo, warlords' faces, menu movie frames) are decoded at run time **from the
player's own game files** into the app's private storage and shown only on that phone; `tools/app/check_no_game_art.py`
keeps raster images and game containers out of `app/src/*/res` and `assets`, the logo's files (by sha256) aside. Sengoku Basara and its art are Capcom's;
Basara 4 Sumeragi is not affiliated with Capcom.

The two typefaces are under the SIL Open Font License 1.1, with no Reserved Font Name; the files in the APK are
subsets (the characters the launcher shows) of the families as published in google/fonts. Copyright 2021 The
Shippori Mincho Project Authors (https://github.com/fontdasu/ShipporiMincho); Copyright 2021 The M+ FONTS Project
Authors (https://github.com/coz-m/MPLUS_FONTS). The licence text is in `assets/OFL-ShipporiMinchoB1.txt` and
`assets/OFL-MPLUS2.txt` in the APK.

### Feather icons

The launcher's line icons `ic_home`, `ic_info`, `ic_sliders`, `ic_graphics`, `ic_performance`, `ic_gpu`,
`ic_folder`, `ic_tool` and `ic_share` in `app/src/main/res/drawable` are Feather's home, info, sliders, image,
activity, cpu, folder, tool and share-2 (<https://github.com/feathericons/feather>), written as Android vector
path data with the shapes unchanged (the same files as the sibling port U3Wii-Android's where it has them);
`ic_controls` and `ic_play` are drawn for the sibling port.

```
The MIT License (MIT)

Copyright (c) 2013-2023 Cole Bemis

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## License of the combination

The PS4 runtime and renderer it is built on are GPL-2.0-or-later, and so is the project as a whole
([LICENSE](LICENSE); see "License" at the top). The port plan ([docs/PLAN.md](docs/PLAN.md)) first meant to ship
the combination as GPL-3.0; the owner chose GPL-2.0-or-later on 2026-12-11. The source is published in this
repository.
