# Phase 0 results (2026-11-25)

## Game data

| Item | Location |
|---|---|
| Game folder used by every tool (v1.02 `eboot.bin` + base data) | `F:\PS4\CUSA01159\uroot` |
| Original v1.00 `eboot.bin` and `sce_discmap.plt` | `F:\PS4\CUSA01159-base-v1.00\` |
| v1.02 update as extracted | `F:\PS4\CUSA01159-patch-v1.02\` |
| PC port release v2.1.2, checksum verified | `F:\basara_work\Basara4_PC_release_v2.1.2\Basara4_Sumeragi_PC_v2.1.2\` |

- **Extraction:** the PKGs were unpacked with LibOrbisPkg PkgTool 0.2.231 (`third_party/pkgtool-0.2.231`).
- **`sce_sys`:** `param.sfo` (v1.02, `APP_VER 01.02`), the icons and the trophy file came from PKG entries. The base `param.sfo` is kept as `param.base.sfo`.
- **`sce_module`:** the game ships `libc.prx`, `libSceFios2.prx` and seven camera and tracking modules the PC port doesn't use.
- **Missing from the game:** the firmware modules `ulobjmgr`, `libSceFiber`, `libSceUlt`, `libSceAjm` and `libSceNgs2`.

## Finding 1: no PS4 firmware needed

The official launcher refuses to build unless all 7 modules are present, five of which are PS4 firmware files. The game itself doesn't need them:

- **Only Ngs2 is imported directly:** the game imports 12 `libSceNgs2` functions and nothing from Fiber, Ult, Ajm or ulobjmgr. Those four are only dependencies of the firmware Ngs2 module.
- **Ngs2 has a stand-in:** the PC port has HLE for all 12 (`runtime_ngs2.inc`, plus `runtime_ajm.c` with LibAtrac9).
- **Everything resolves:** `basara_pc.exe --list-imports` on our boot image reports **453 runtime + 87 native, 0 unresolved** (`build/list-imports.txt`).
- **For B4S-Android:** players won't need to dump firmware, only the game. Audio uses the HLE path. The PC port prefers native Ngs2 for quality, so check audio quality later.

## Finding 2: the private pre-link scripts are replaced

Open replacements in `tools/bbprobe/`, written from the loader (`src/probe.c`) and linker (`scripts/link_modules.py`) sources:

| Script | Replaces | What it does |
|---|---|---|
| `prepare.py` | private `prepare.py` | SELF → `BBPROBE2` (`out/boot.bin`) |
| `link_libc.py` | private `link_libc.py` | `encode_id`, which `link_modules.py` imports |
| `gen_import_names.py` | private `gen_import_names.py` | NID → name for `--import-names`, by hashing names found in the PC port source |
| `build_boot.py` | the launcher's `--prepare-only` | runs `prepare.py`, then the repo's unchanged `link_modules.py` with `libc.prx` + `libSceFios2.prx` |
| `audit_memory.py` | — | address audit of a `basara_pc.exe` log |

- **Validation:** the entry point comes out as `0x9c3c60`, the address the upstream HANDOFF gives as the game's boot point. `content.bin` comes ready-made with the release.
- **Rebuild:** `python -I tools/bbprobe/build_boot.py F:/PS4/CUSA01159/uroot <PC port repo> build/out`, then `python -I tools/bbprobe/gen_import_names.py <PC port repo> build/out`.

## Finding 3: the import map

Two views of the same thing:

- `tools/ps4imports/ps4_imports.py` → `docs/research/import-map/` is static and needs no game run. It lists 657 unique imports: 105 provided by the game's own modules, 523 with PC-port HLE. The 29 with no match by NID or name are all online/social (live streaming, IME, invitations, matchmaking). `basara_pc.exe` still resolves them, through generic stubs.
- `build/list-imports.txt` comes from the real runtime: 540 imports, all resolved.

Both use the PS4 NID formula: SHA-1(name + `518D64A635DED8C1E6B039B1C3E55230`), first 8 bytes reversed, base64 with `+` and `-`.

## Finding 4: address audit, it fits in 39 bits

`basara_pc.exe` ran for 3 minutes on this PC (RTX 3060 Ti): boot, intro movie, ATRAC9 audio, 24,300 presented frames. Every guest mapping (`audit_memory.py build/audit-run.log`):

| Kind | Maps | Total | Range |
|---|---|---|---|
| Direct memory | 8 | 2.99 GiB | 64.0 – 67.0 GiB |
| Flexible memory | 1 | 3 MiB | 64.0 GiB |

- **No fixed addresses:** the game asks for no fixed high addresses; every address comes from the runtime's first-fit search starting at 64 GiB.
- **Highest address:** 67 GiB, well below Android's 512 GiB limit.
- **Pools:** about 3 GiB is reserved at boot in large pools, including 2 GiB of GPU-visible memory.
- **For B4S-Android:** a guest window of about [32 GiB, 128 GiB) is plenty, covering the low image region plus the PS4 user range.

**Caveat:** this covers boot and the title/intro only; there was no input, so no stage was loaded. MT Framework allocates its pools up front, so stage loads should stay inside them. Recheck with a gameplay session.

## Notes

- **This PC:** the C: drive has 3.7 GB free, so the runtime backed guest memory with a 6 GB temporary file instead of the pagefile. It worked and removed the file afterwards.
- **`basara.ini` in the release folder:** set to windowed mode, `telemetry_upload=never` and no cheats for the test runs. The original is `basara.ini.orig`.
- **Never commit or share:** `build/` holds `boot-linked.bin`, which contains the game's code. It's in `.gitignore`.
