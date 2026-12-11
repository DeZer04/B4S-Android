# Release checklist: 1.2.0

The current release is **1.2.0 (versionCode 131)**: four APKs (Basara 4 Sumeragi and Basara 4 Sumeragi Lite, each
arm64 and ARMv8.0: `build_apk.ps1 -Edition both`, and `-Cpu v80`), signed with the release key; its own steps and
release text are in [1.2.0.md](1.2.0.md). The sections below were written for 0.1.4 and keep its numbers as the worked
example; their checks apply to 1.2.0 with its version, versionCode and file names.

How to cut Basara 4 Sumeragi 0.1.4 (versionCode 62) from the `static-recomp` branch. Commands run from the repository
root on the owner's PC: Git Bash for `.sh` and `.py`, PowerShell for `build_apk.ps1`. `G` is your own v1.02 game
folder with `eboot.bin`, outside the repository; never commit it or anything made from it.

```sh
G=F:/PS4/CUSA01159/uroot
```

State on 2026-12-07:
- HEAD `36df391`: the effect patch fix is committed.
- The two bundled `*-mobile-max.bin` files were made again in the working tree, not committed yet;
  `check_bundled.py` passes (31 writes, 440 B each). §1 says how to check or repeat that.
- dev36 (versionCode 61) built locally, not shipped.
- The last GitHub releases: `dev-0.1.3-dev18` (pre-release, asset `b4s-0.1.3-dev18.apk`) and `recomp-all6c`
  (asset `librecomp.so`).

## 0. Open decisions (owner)

1. **Version.** 0.1.4 / 62 (proposed). versionCode 61 went to dev36, so 62 is the next free code.
2. **Tag and release.**
   - The tag: `v0.1.4` (proposed; the earlier one was `dev-0.1.3-dev18`).
   - A full release or a pre-release.
   - Asset names as for dev18: `b4s-0.1.4.apk` and `b4s-0.1.4.apk.sha256`.
3. **Signing.** `build_apk.ps1` signs with this PC's **debug key** unless `-Signing <properties>` is given
   (`app/build.gradle`).
   - The key: `C=US, O=Android, CN=Android Debug`, certificate SHA-256
     `c0bebd106e80c41940cafcb46240fae96d25cf3b5048dc5eb02d647f22e63525`, in `%USERPROFILE%\.android\debug.keystore`
     (made 2026-11-21).
   - The dev18 GitHub build and dev35 carry it (checked with apksigner), so 0.1.4 signed the same way installs over
     the test builds.
   - A release key would make every tester uninstall once. The app's private files (settings, shader cache,
     `.pkg` index) go; `/sdcard/B4S`, saves included, stays. So switch now or not at all for this line of builds.
   - If a release key is chosen:
     - keep the keystore and its properties file out of git (`.gitignore` has `*.jks`, `*.keystore` and
       `signing*.properties` since 1.0);
     - `app/build.gradle` uses `b4s.keystorePassword` as the key password too, so the key needs the same password
       as the store.
   - A debug key is per PC: an APK built and signed on another PC does not install over this one.
4. **Module asset.** The APK bundles all6c-sr. The release asset `recomp-all6c` (which `fetch_deps.sh recomp`
   downloads) is older: it lacks the `--menu-res` and Super Ringan 360p variants. Builds from a clean clone then
   run those few functions under FEX: correct, only slower, at menu load and battle start. Neither module has a
   variant for `0x16b010`, the battle-start effect block of Ringan and Super Ringan. Options:
   - (a) leave `recomp-all6c` as it is and keep the README module note;
   - (b) publish all6c-sr as a new asset (for example `recomp-all6c-sr`), then update `fetch_deps.sh recomp()`
     (tag, SHA-256, the "112 MB" text), the README module note and DEVELOPMENT.md §4 and §9;
   - (c) wait for a module that also has a `0x16b010` variant. It must be lifted from the patch bytes that ship,
     made with the effect patch fix (36df391, §1).

   all6c-sr here: `build/recomp/all6c-sr/recomp.so`.

   | | value |
   |---|---|
   | size | 111,577,600 bytes |
   | md5 | `676542ab53db2c665e2d6f15f8b76ad5` |
   | SHA-256 | `a34e04d5de0ca6fee35c2df28e1d6d96b47d98a5be1777d556c4b9a8169b25e1` |

5. **Opt-in switches.** These stay off unless a phone run decides otherwise:
   - `B4S_PM4_STREAM_REUSE`, the candidate default after the Poco arms in cpu-per-draw-plan.md §5;
   - `B4S_STREAM_REUSE_SLOTS`, `B4S_CRUMB_EVERY`;
   - `B4S_MEM_ADAPT`, `B4S_MEM_PROFILE`.

   A flip is one default in the code plus one sentence each in CHANGELOG.md (Opt-in section), the release notes
   and DEVELOPMENT.md §8 ("Under test").
6. **Frame generation library.** No APK so far has carried `libbloodframe.so`, so the launcher's frame
   generation stays unavailable. `build_apk.ps1 -Mode stage` copies `build\bloodframe\libbloodframe.so` when it
   exists (it does on this PC). Decide whether 0.1.4 ships it, then fix the release notes' frame generation
   line. Bloodframe and its parts are MIT and zlib, already credited in NOTICE.md. `Lossless.dll` is never
   bundled.

## 1. Source state

- [ ] `git status`: only the release docs and the intended code changes.
  - On 2026-12-07 other sessions had uncommitted edits in `CrashReport.java`, `vk_instance.cpp` and
    `vk_swapchain.cpp`. Commit them or leave them out on purpose.
- [ ] **Make the two Ringan and Super Ringan files again.**
  - Why: 36df391 fixed the battle-start effect block in `make_patches.py`. It had dereferenced the `sEffect`
    pointer twice, and a dev35 tester's phone crashed there. The bundled `*-mobile-max.bin` still carry the old
    bytes.
  - Write them **into build/out under the preset names**, then sync.
  - `sync_assets.sh` copies every `build/out/patches-*.bin` into `app/src/main/assets/boot`.
  - On 2026-12-07 `build/out` still holds the older 28-write `*-mobile-max.bin` files, from before fog and
    effects were added (c68fef3). A plain sync would silently undo c68fef3.

  ```sh
  R="--resolution 480p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res"
  S="--resolution 360p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res"
  python -I tools/bbprobe/make_patches.py $G build/out/patches-480p-shadow512-mobile-max.bin $R --effect-volume medium --effect-cull-max 6000 --no-stage-fog --model-lod-scale 0.7 --actor-lod-scale 0.7
  python -I tools/bbprobe/make_patches.py $G build/out/patches-360p-shadow512-mobile-max.bin $S --effect-volume low --effect-cull-max 6000 --no-stage-fog --model-lod-scale 0.5 --actor-lod-scale 0.7
  bash tools/app/boottest/sync_assets.sh "$G"
  git status --short app/src/main/assets/boot     # only the two *-mobile-max.bin files may change
  ```

  These are the `-mapfx` commands of docs/research/map-effects-patches.md §4.1, written to the bundled names.
  Since dev41 (2026-12-07) they also carry the model LOD switches (docs/research/model-lod-patch.md): Ringan
  `df702ac3…` (40 writes, 508 B), Super Ringan `0e44897b…` (40 writes, 508 B). They need a module lifted with the LOD
  files (all6c-lod or the cheat module `ee3ee720`); with all6c-sr, `check_patches.py --module` fails them.
  `sync_assets.sh` has the owner's paths built in (`B=F:/basara_work/B4S-Android`).

## 2. Checks without a phone

```sh
python -I tools/app/boottest/check_bundled.py $G app/src/main/assets/boot
python -I tools/bbprobe/check_patches.py build/out/boot-linked.bin app/src/main/assets/boot/patches-*.bin \
    --module build/recomp/all6c-sr/recomp.so
```

Expected (run on 2026-12-07 with the bundled files of 578dcb3, before they are made again; afterwards the two
`*-mobile-max.bin` lines change only in their byte counts):

- **check_bundled.py:** exit 0.
  - 19 patch files, each write different from the game's bytes (longest equal run 7 B);
  - `import_names.txt`: 438 lines, 0 bad NIDs;
  - `content-nodlc.bin`: 32 B, no add-ons.

  The patch files hold only our replacement bytes, not game data.
- **check_patches.py:** exit **1** with exactly two FAIL lines, one each for
  `patches-360p-shadow512-mobile-max.bin` and `patches-480p-shadow512-mobile-max.bin`: `module functions without
  a variant: 0x16b010 (… 0 direct B/BL to its lift in the module, so every call runs the patch under FEX)`.
  - That is known (c68fef3): the effect block runs under FEX once per battle start.
  - Every other file ends in `OK`, with only the font canary `0xc328e0` under FEX.
  - Any other FAIL blocks the release.

## 3. Native libraries in build/app-native

The phone-test session also uses `build/app-native`: agree with it before changing that folder.

- `libmain.so` must be built from the release commit: locally (`-Mode build`, then `-Mode stage`) or on the build
  host ([tools/remote/README.md](../../tools/remote/README.md)), copied to
  `build/app-native/jniLibs/arm64-v8a/libmain.so`. Write down its md5.
- **Staging gotcha.** `-Mode stage` and `-Mode all` delete `build\app-native` and take `librecomp.so` from
  `-Recomp`, else from `build\librecomp\librecomp.so`.
  - On this PC that folder does not exist (the old all6c would come from `fetch_deps.sh recomp`).
  - Without `-Recomp` the APK has no module and runs all of the game's code under FEX.
  - Stage with:

    ```
    powershell -NoProfile -ExecutionPolicy Bypass -File tools/app/build_apk.ps1 -Mode stage -Recomp build\recomp\all6c-sr\recomp.so
    ```
- Stage also bundles the Turnip driver (`third_party/drivers/vauzi-710-v4.6`) and, when present,
  `libbloodframe.so` (decision 6).

## 4. Build the APK

```
powershell -NoProfile -ExecutionPolicy Bypass -File tools/app/build_apk.ps1 -Mode apk -Version 0.1.4 -Code 62
```

`-Mode apk` packages what is in `build/app-native` (Gradle offline). It prints
`built …\build\apk\b4s-0.1.4-android-arm64.apk (… MB) sha256 …`.

## 5. Verify the APK

```sh
A=build/apk/b4s-0.1.4-android-arm64.apk
F:/android-sdk/build-tools/35.0.0/aapt2.exe dump badging $A | head -1
#   package: name='io.github.dezer04.b4s' versionCode='62' versionName='0.1.4' ...
unzip -l $A | grep -E '\.so$'
#   libmain, librecomp, the four adrenotools hooks, assets/gpu_driver/libvulkan_freedreno.so (+ libbloodframe if chosen)
unzip -p $A lib/arm64-v8a/librecomp.so | md5sum                 # 676542ab53db2c665e2d6f15f8b76ad5 (all6c-sr)
unzip -p $A lib/arm64-v8a/libmain.so | md5sum                   # the md5 written down in §3
unzip -p $A assets/gpu_driver/libvulkan_freedreno.so | sha256sum # 6fbfce0e086e5f0ba4e33bbf1d000a0f4abb9f308f80adb7a154c3cf644f6723
for f in app/src/main/assets/boot/*; do unzip -p $A assets/boot/${f##*/} | cmp -s - $f || echo "differs: $f"; done
unzip -p $A assets/NOTICE.md | cmp - NOTICE.md && echo NOTICE ok
sha256sum $A
```

Signature (JDK 17+ on PATH, e.g. `JAVA_HOME=E:\Installers\andr\jbr`):

```
F:\android-sdk\build-tools\35.0.0\apksigner.bat verify --print-certs -v build\apk\b4s-0.1.4-android-arm64.apk
```

Expected:
- `Verified using v2 scheme (APK Signature Scheme v2): true`;
- one signer, `CN=Android Debug`, certificate SHA-256 `c0bebd10…e63525` (or the release key of decision 3).

## 6. Phone smoke test (the phone-test session, not part of this checklist's tools)

- Install over dev35 with `adb install --no-streaming -r`. Settings and saves must stay.
- **Launcher:** Beranda shows 0.1.4; Setelan disarankan › Terapkan.
- **Menus:** main menu ~30 fps.
- **Battle:** Ringan and Super Ringan each to the battle and a fight. This covers the effect block and its fix.
- **Pengaturan › Data game › Save data:** Backup Save (a zip in Download), Reset Save, then Impor Save ›
  Backup otomatis….
- **Kirim Log:** the zip has `game.log`, `savedata.log` and `env.txt`.

## 7. Finish the docs

- **CHANGELOG.md:**
  - "not released yet" → the release date;
  - the effect-fix line under Fixes and its HTML comment: keep the line only if §1's files are in the APK, then
    drop the comment;
  - the opt-in sentences for any default that flipped (decision 5).
- **docs/release/0.1.4.md:** the download link, size, SHA-256, libmain md5, commit, date and signing line; the
  frame generation line (decision 6); the effect-fix line and its comment, as in the CHANGELOG.
- **README.md:** the status header says 0.1.4; the module note stays unless decision 4 (b) is taken.

## 8. Tag and publish (owner)

```sh
C=<release commit>
git tag -a v0.1.4 -m "Basara 4 Sumeragi 0.1.4" $C
git push origin v0.1.4
cp build/apk/b4s-0.1.4-android-arm64.apk build/release/b4s-0.1.4.apk
(cd build/release && sha256sum b4s-0.1.4.apk > b4s-0.1.4.apk.sha256)
# part B of docs/release/0.1.4.md, placeholders filled, saved as build/release/notes-0.1.4.md
gh release create v0.1.4 -R PotatoRecomp/B4S-Android --title "Basara 4 Sumeragi 0.1.4 (build 62)" \
    --notes-file build/release/notes-0.1.4.md [--prerelease] build/release/b4s-0.1.4.apk build/release/b4s-0.1.4.apk.sha256 \
    recompa.json
```

`recompa.json` (repository root) is the port's entry in the Recompa catalog (https://recompa.app/recompa-agent.md): Recompa
reads it from the **latest** release, so every release carries it. Check it first when it changed:
`check-jsonschema --schemafile https://recompa.app/schema/recompa.json recompa.json`. Recompa trusts the first signing
key it saw (the release key, `5cdf4c03…`): never publish a debug-signed APK on GitHub.

Then upload the tester build to Pixeldrain and put its link into part A of the release notes.

## 9. What `fetch_deps.sh` downloads (checked 2026-12-07)

Every URL answered 200, and every tag still points at the pinned commit (`git ls-remote`, annotated tags peeled).

| Part | What | From | Pinned |
|---|---|---|---|
| `fex` (default) | FEX-Emu, 8 submodules, `patches/fex/*.patch` | github.com/FEX-Emu/FEX | tag `FEX-2611.1` → `4f9c1f1` |
| `deps` (default) | Vulkan-Headers, VMA, robin-map | GitHub | `v1.4.367` → `9fbc2a7`, `v3.5.0` → `0f1a757`, `v1.4.1` → `bd14e68` |
| `deps` | Boost 1.88.0 headers | archives.boost.io `boost_1_88_0.tar.gz` | SHA-256 `3621533e…` |
| `deps` | Snapdragon GSR 1 shader and LICENSE | raw.githubusercontent.com, SnapdragonStudios/snapdragon-gsr | commit `d926f07`, SHA-256 per file |
| `ext` (default) | krixsan's PC port; SDL 3.4.4 tarball; libadrenotools | GitHub | `9fa72fd`; `SDL3-3.4.4.tar.gz` SHA-256 `ee712dbe…`; `8fae8ce` |
| `driver` (default) | Turnip for Adreno 710/720/722 | Vauzi-17/710 release `4.6`, `Turnip-710-720-722-v4.6.zip` | zip and `.so` SHA-256 |
| `deflate` (default) | libdeflate | github.com/ebiggers/libdeflate | tag `v1.25` → `c8c56a2`, tree SHA-256 |
| `k11` | the adb tests' fallback Turnip | K11MCH1/AdrenoToolsDrivers `v26.0.0-rc08`, `Turnip_v26.0.0_R8.zip` | zip and `.so` SHA-256 |
| `framegen` | Bloodframe with dxbc (from GameNative/dxbc), pe-parse, volk | GitHub | `c290275`, tree SHA-256 |
| `recomp` | `librecomp.so` | `gh release download recomp-all6c -R PotatoRecomp/B4S-Android -p librecomp.so` | SHA-256 `0a2bf574…64cd` |

- **The asset names match:**
  - `recomp-all6c` has `librecomp.so` (111,553,392 bytes) and `librecomp.so.sha256`;
  - `dev-0.1.3-dev18` has `b4s-0.1.3-dev18.apk` and its `.sha256`.
- **Private repository:** `git clone` and `fetch_deps.sh recomp` need a GitHub login with access to
  PotatoRecomp/B4S-Android (`gh auth login`).

## 10. Clean clone: what a builder other than the owner hits

None of these stop the build, but each needs a flag or a step:
- **Tool paths.**
  - `build_apk.ps1` and `tools/fex/build_fexcore.sh` default to the owner's paths: the NDK in
    `E:\Installers\andr_1\…`, CMake and Ninja from `F:\basara_work\U3Wii-Android\third_party`, the JBR in
    `E:\Installers\andr`, and Gradle's wrapper folder hash.
  - Elsewhere pass `-Ndk`, `-Cmake`, `-Ninja`, `-JavaHome`, `-Gradle` (or `NDK=`, `CMAKE=`, `NINJA=`), or put
    the tools on PATH (DEVELOPMENT.md §3).
- **PowerShell policy.** A fresh Windows may refuse to run the script: use
  `powershell -NoProfile -ExecutionPolicy Bypass -File …`. The README quick start uses `powershell -File`.
- **Android SDK.** Gradle needs `sdk.dir` in `local.properties` (gitignored) or `ANDROID_HOME`.
- **The module.** `-Mode all` without `-Recomp` bundles `fetch_deps.sh recomp`'s all6c, not all6c-sr
  (decision 4).
- **Owner-only scripts.** `tools/app/boottest/sync_assets.sh` has `B=F:/basara_work/B4S-Android` built in.
  Other phone scripts default to the owner's phone serial and adb path (`SERIAL=`, `ADB=` override them).
