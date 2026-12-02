You are doing web research for B4S-Android, a planned Android port of the Capcom game Sengoku Basara 4 Sumeragi (戦国BASARA4 皇). The current plan (`PLAN.md` in this folder) ports the PS4 version. Before committing, we want to know whether porting the **PS3 version** is the better choice.

Our team already ships Android ports of Wii Sengoku Basara games built by static recompilation: PowerPC → C++ → ARM64, with an HLE runtime and a Vulkan renderer. The low-end target phone is a Poco X6 5G:
- Snapdragon 7s Gen 2: 4× Cortex-A78 @ 2.4 GHz + 4× A55
- Adreno 710, stock driver Vulkan 1.1 only
- 12 GB RAM, Android 16

Research the questions below on the web.

Rules:
- Give a source URL for every factual claim.
- Mark anything you could not verify as UNVERIFIED.
- Never invent serials, numbers, repo names or URLs.
- If a page fails to load, say so.
- Do not edit or create any files. Only research and report.

## Questions

1. **The PS3 version itself:**
   - Serials: we believe BLJM61248 (disc) and NPJB00688 (PSN). Confirm them.
   - Release date.
   - Rendering resolution and frame rate on PS3 vs PS4 (Digital Foundry, Japanese press, or other measurements).
   - Install/disc size.
   - Which MT Framework version the game uses.
2. **RPCS3 status:**
   - Current compatibility status for both serials, from the RPCS3 compatibility list and forum threads.
   - Known issues, such as BGM stopping or freezes at dialogue (reported for the Sengoku Basara series).
   - Recommended settings, especially SPU-related ones.
   - How CPU-heavy, and especially SPU-heavy, the game is in RPCS3.
3. **PS3 emulators on Android (aPS3e, RPCSX-ui-android, ARMSX3, any others):**
   - Their status as of late 2026.
   - Any reports of Sengoku Basara 4 or Sumeragi running on them.
   - Performance on Snapdragon 7-series / Adreno 7xx devices.
   - Vulkan driver requirements.
4. **Static recompilation for PS3:**
   - "PS3Recomp" (press coverage June 2026): repo URL, author, license, current status, which games it supports.
   - How it handles the PPU, the SPUs, RSX graphics and HLE (lv2 syscalls, cell libraries).
   - Any other PS3 static-recompilation projects.
   - XenonRecomp/UnleashedRecomp as the reference for PPC64 + VMX recompilation: what carried over to PS3 efforts.
5. **Capcom MT Framework on PS3:**
   - How the engine uses the SPUs: SPURS job system? Animation, physics, audio, culling, or post-processing on SPU?
   - Look for GDC, CEDEC or 4Gamer talks and interviews.
   - What this implies for statically recompiling the SPU code.
6. **RSX → Vulkan renderer options:**
   - The structure of RPCS3's RSX backend and shader decompilers, and how reusable it is.
   - RPCS3's exact license (GPL-2.0-only or GPL-2.0-or-later?), and whether that is compatible with GPLv3 code.
   - Any lighter alternatives.
7. **Feasibility verdict:**
   - For a Poco X6-class phone at 30–60 fps, compare:
     - (a) a PS3-version static recompilation;
     - (b) the PS4 version running its x86-64 code through FEX (the x86-64→ARM64 translator) embedded in the app.
   - Give the main risks of each option and which one you would pick, with reasons.

## Output format

Markdown, with one section per question, plus:
- a "Key takeaways" list at the top;
- a "Sources" list at the end.
