/*
 * Basara 4 Sumeragi download page: which APK fits this phone. Pure logic, no DOM and no network: site/app.js reads the
 * browser (WebGL / WebGPU GPU name, User-Agent Client Hints, the User-Agent string) and passes the values in; this file
 * decides. It runs in the browser as window.B4SDetect and in Node (module.exports) for site/detect.test.mjs.
 *
 * Everything here mirrors the app; the sources are cited at each rule:
 *   app/build.gradle                              minSdk 30 (Android 11), abiFilters 'arm64-v8a'
 *   app/src/main/java/io/github/dezer04/b4s/DeviceInfo.java
 *                                                 the GPU name parsing (isAdreno, adrenoModel, isMali, maliModel,
 *                                                 maliCores, bifrostMali, potatoGpu, smallMali, bigNewMali,
 *                                                 xclipseModel) and gpuProblem's "too old" rule (Adreno below 600);
 *                                                 cpuMissing (LSE "atomics", and "lrcpc" on Samsung's own cores)
 *   app/src/main/java/io/github/dezer04/b4s/Recommendation.java
 *                                                 forDevice (table 4: the first driver per GPU and its status;
 *                                                 the SoC rule only for the phones oldKernelPhone knows),
 *                                                 normalPreset / shadows
 *   app/src/main/java/io/github/dezer04/b4s/AppFiles.java
 *                                                 recommendedPreset / litePreset (Lite: one step lighter)
 *   app/src/main/java/io/github/dezer04/b4s/DriverManager.java
 *                                                 turnipZKnows
 *   app/src/main/res/values/strings.xml           launch_cpu_v80_text, launch_cpu_rcpc_text (the CPUs that need the
 *                                                 ARMv8.0 APK), rec_warn_* (the warnings)
 *   docs/research/armv80-2026-12-10.md            ARMv8.0 = no LSE atomics (Cortex-A73/A53: Snapdragon 460-685)
 *   docs/research/rcpc-2026-12-10.md              no LRCPC on Samsung's own cores (Exynos 9810/9820/9825/990)
 *   docs/research/lite-edition-2026-12-09.md, docs/release/lite-1.1.md
 *                                                 what Lite is (a separate app, /sdcard/B4S-Lite, minimal HUD)
 *
 * The GPU names below are what the app's GLES query returns, which is also what Chrome's WebGL renderer string gives
 * on Android (seen in the testers' device.txt, F:/log sumeragi/tester): "Adreno (TM) 610", "Mali-G57 MC2",
 * "Mali-G76" (Samsung's Exynos names carry no core count; MediaTek's carry "MCn"), "Mali-G925-Immortalis MC11",
 * "PowerVR B-Series BXM-8-256", "ANGLE ((Samsung Xclipse 960) on Vulkan 1.4.304)". Chrome may also wrap the name
 * in ANGLE ("ANGLE (Qualcomm, Adreno (TM) 610, OpenGL ES 3.2)"); the parsing here looks for the GPU's own words
 * so the wrapper does not matter.
 */
(function (root, factory) {
  'use strict';
  const api = factory();
  if (typeof module === 'object' && module && module.exports) module.exports = api;
  else root.B4SDetect = api;
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  // --- presets (AppFiles.PRESET_*: the indexes of AppFiles.PRESET_NAMES) -------------------------------------------
  const PRESET = { KUALITAS: 0, SEIMBANG: 1, RINGAN: 2, TINGGI: 4, SUPER_RINGAN: 5, ULTRA_RINGAN: 6, KENTANG: 9 };

  // --- the GPU name ------------------------------------------------------------------------------------------------

  /**
   * The GPU behind a name: {raw, vendor: 'adreno'|'mali'|'xclipse'|'powervr'|'other'|'', model, cores, series, name}.
   * model: the number (610 for "Adreno (TM) 610", 57 for "Mali-G57 MC2", 960 for "Xclipse 960"), 0 when the name has
   * none. cores: the "MCn" / "MPn" count of an Arm GPU, 0 when absent. series: 'midgard' / 'utgard' (old Malis),
   * 'rogue' / 'sgx' / 'b' / 'c' / 'd' (PowerVR generations), '' otherwise. name: a short name to show.
   */
  function parseGpu(raw) {
    const s = String(raw == null ? '' : raw).replace(/\s+/g, ' ').trim();
    const l = s.toLowerCase();
    const g = { raw: s, vendor: '', model: 0, cores: 0, series: '', name: s };
    if (!s) return g;
    let m;
    if (l.indexOf('adreno') >= 0) {
      // DeviceInfo.adrenoModel takes the first 3-4 digit number of the GLES name; an ANGLE wrapper can put another
      // number first ("Vulkan 1.1.128 (Adreno (TM) 610 ...)"), so take the one after "Adreno".
      g.vendor = 'adreno';
      m = /adreno[^0-9a-z]*(?:\(tm\)[^0-9]*)?(\d{3,4})(l?)/.exec(l);
      if (m) g.model = parseInt(m[1], 10);
      g.name = g.model ? 'Adreno ' + g.model + (m[2] ? 'L' : '') : 'Adreno';
      return g;
    }
    if (l.indexOf('xclipse') >= 0) { // DeviceInfo.isXclipse / xclipseModel
      g.vendor = 'xclipse';
      m = /xclipse\s*(\d{3})/.exec(l);
      if (m) g.model = parseInt(m[1], 10);
      g.name = g.model ? 'Xclipse ' + g.model : 'Xclipse';
      return g;
    }
    if (l.indexOf('mali') >= 0 || l.indexOf('immortalis') >= 0) {
      g.vendor = 'mali';
      // DeviceInfo.maliModel: the number after "Mali-G"; armGpuModel: after "Immortalis-G" when "Mali" is absent.
      m = /mali-?\s?g(\d{1,4})/.exec(l) || /immortalis-?\s?g(\d{2,4})/.exec(l);
      if (m) g.model = parseInt(m[1], 10);
      // DeviceInfo.maliCores reads "MCn"; Samsung's marketing names say "MPn" (a WebGL name rarely does).
      m = /\bm[cp](\d{1,2})\b/.exec(l);
      if (m) g.cores = parseInt(m[1], 10);
      if (!g.model) {
        if (/mali-?\s?t\d{3}/.test(l)) g.series = 'midgard'; // T6xx-T8xx: Vulkan 1.0 at most
        else if (/mali-?\s?[2-4][05]0\b/.test(l) || /mali-?\s?470\b/.test(l)) g.series = 'utgard'; // Mali-400/450/470: no Vulkan
      }
      m = /(mali-?\s?[gt]\d{1,4}(?:-immortalis)?(?:\s?m[cp]\d{1,2})?|immortalis-?\s?g\d{2,4}(?:\s?m[cp]\d{1,2})?)/i.exec(s);
      g.name = m ? m[1] : s;
      return g;
    }
    if (l.indexOf('powervr') >= 0 || /\b(ge8\d{3}|gm9\d{3}|gx6\d{3}|g6\d{3}|bxm|bxe|bxs|cxt|cxm|dxt|dxs)\b/.test(l)) {
      g.vendor = 'powervr';
      if (/\bsgx\b/.test(l)) g.series = 'sgx';
      else if (/rogue|\bge8\d{3}\b|\bgm9\d{3}\b|\bgx\d{4}\b|\bg6\d{3}\b|\bgt\d{4}\b/.test(l)) g.series = 'rogue';
      else if (/b-series|\bbx[mes]\b|\bbx[mes]-/.test(l)) g.series = 'b';
      else if (/c-series|\bcx[tm]\b|\bcx[tm]-/.test(l)) g.series = 'c';
      else if (/d-series|\bdx[tsd]\b|\bdx[tsd]-/.test(l)) g.series = 'd';
      m = /powervr[^,()]*/i.exec(s);
      g.name = m ? m[0].trim() : s;
      return g;
    }
    g.vendor = 'other';
    return g;
  }

  // --- the app's own GPU rules (DeviceInfo.java), on the raw name -----------------------------------------------------

  /** DeviceInfo.bifrostMali: G31, G51, G52, G71, G72, G76. */
  function bifrostMali(g) {
    const m = g.vendor === 'mali' ? g.model : 0;
    return m === 31 || m === 51 || m === 52 || m === 71 || m === 72 || m === 76;
  }

  /** DeviceInfo.potatoGpu: Bifrost Malis, the Mali-G57 with 1-2 cores, the Adreno 600-629 (Kentang in both editions). */
  function potatoGpu(g) {
    if (bifrostMali(g)) return true;
    if (g.vendor === 'mali' && g.model === 57) return g.cores >= 1 && g.cores <= 2;
    return g.vendor === 'adreno' && g.model >= 600 && g.model < 630;
  }

  /** DeviceInfo.smallMali: a G-number below 100 with 0-3 cores, or any Mali with 1-2 cores. */
  function smallMali(g) {
    if (g.vendor !== 'mali') return false;
    return (g.model > 0 && g.model < 100 && g.cores <= 3) || (g.cores > 0 && g.cores <= 2);
  }

  /** DeviceInfo.bigNewMali: a Mali-G720 or newer with 6 cores or more. */
  function bigNewMali(g) {
    return g.vendor === 'mali' && g.model >= 720 && g.cores >= 6;
  }

  /** Recommendation.normalPreset: the normal edition's suggestion, -1 for none. */
  function normalPreset(g) {
    if (potatoGpu(g)) return PRESET.KENTANG;
    if (g.vendor === 'mali' && g.model > 0) {
      if (smallMali(g)) return PRESET.SUPER_RINGAN;
      return bigNewMali(g) ? PRESET.SEIMBANG : PRESET.RINGAN;
    }
    if (g.vendor === 'adreno') {
      if (g.model >= 630 && g.model < 730) return PRESET.RINGAN;
      if (g.model >= 730 && g.model < 740) return PRESET.SEIMBANG;
      if (g.model >= 740) return PRESET.KUALITAS;
    }
    return -1;
  }

  /** AppFiles.litePreset: B4S Lite suggests one step lighter, among the presets Lite shows. */
  function litePreset(normal) {
    switch (normal) {
      case PRESET.TINGGI:
      case PRESET.KUALITAS: return PRESET.SEIMBANG;
      case PRESET.SEIMBANG: return PRESET.RINGAN;
      case PRESET.RINGAN: return PRESET.SUPER_RINGAN;
      case PRESET.SUPER_RINGAN:
      case PRESET.ULTRA_RINGAN: return PRESET.ULTRA_RINGAN;
      case PRESET.KENTANG: return PRESET.KENTANG;
      default: return -1;
    }
  }

  /** DriverManager.turnipZKnows. */
  function turnipZKnows(adreno) {
    switch (adreno) {
      case 702: case 704: case 710: case 720: case 722: case 725: case 730: case 735: case 740: case 750: case 753:
      case 810: case 829: case 830: case 840:
        return true;
      default:
        return adreno >= 600 && adreno < 700;
    }
  }

  // --- the driver table -------------------------------------------------------------------------------------------

  /**
   * Table 4's SoC rule (DeviceInfo.oldMaliKernelSoc: malisx2 cannot start on the Dimensity 8000/8100, MT6895, Mali-G610
   * MC6, nor the 9000/9000+, MT6983, Mali-G710 MC10; their Mali kernel driver is too old) needs the SoC, which a browser
   * cannot read; the client hints' model code stands in for the phones known to carry those chips: the Xiaomi 12T
   * 22071212AG (a tester's device.txt: "Mediatek MT6895Z_B/TCZA"), the xaga family 22041216G / UG / I / UI / C / UC
   * (POCO X4 GT, X4 GT Pro, Redmi K50i, K50i Pro, Redmi Note 11T Pro, Note 11T Pro+: Dimensity 8100), the Redmi K50
   * 22041211AC (Dimensity 8100) and K50 Pro 22011211C (Dimensity 9000). Not 22021211RC / RG (Redmi K40S / POCO F4:
   * Snapdragon 870, Adreno 650). Returns 'd8100' | 'd9000' | null.
   */
  function oldKernelPhone(model) {
    const m = String(model || '').trim().toUpperCase();
    if (/^(22071212AG|22041216(G|UG|I|UI|C|UC)|22041211AC)$/.test(m)) return 'd8100';
    if (/^22011211C$/.test(m)) return 'd9000';
    return null;
  }

  /**
   * The first driver Beranda › Rekomendasi suggests for this GPU, with its status, and the row's warning.
   * Mirror of Recommendation.forDevice, table 4 (TABLE = 4, 2026-12-11); update together. `model`: the phone's model
   * code (oldKernelPhone), '' when unknown (then as on a SoC the table does not know).
   * kind: 'auto' (the bundled Turnip, "Otomatis"), 'download' (the app downloads it), 'import' (a .zip the player
   * imports), 'system' (the phone's own driver). status: 'tested' | 'try' | 'fallback' | 'not-advised' | 'cannot'.
   * Returns {family, driver: {name, kind, status} | null, warning: code | null}.
   */
  function tableRow(g, model) {
    const row = (family, name, kind, status, warning) =>
      ({ family, driver: name ? { name, kind, status } : null, warning: warning || null });
    if (g.vendor === 'adreno') {
      const a = g.model;
      if (a >= 800) return row('adreno-8xx', 'Turnip Gen8 V37', 'download', 'tested');
      if (a >= 600) {
        if (a === 642) return row('adreno-642l', 'auto', 'auto', 'try', 'hot-642l');
        if (turnipZKnows(a) && (a === 650 || a < 620)) {
          return row(a < 620 ? 'adreno-610-619' : 'adreno-650', 'TurnipZ v0.5.0', 'download', 'tested');
        }
        if (a >= 730 && a < 740) {
          return row('adreno-730-739', 'Mainline Turnip v32 sync', 'download', a === 730 ? 'tested' : 'try', 'hot-8gen1');
        }
        return row(a < 630 ? 'adreno-620-629' : a < 730 ? 'adreno-630-729' : 'adreno-740-799', 'auto', 'auto', 'tested');
      }
      // The app treats an Adreno without a number as one below the 600 (adrenoModel 0); a web browser may hide the
      // number, so the page says nothing about the driver then.
      if (a > 0) return row('adreno-old', 'system', 'system', 'cannot');
      return row('adreno', null);
    }
    if (g.vendor === 'xclipse') {
      const tested = g.model >= 950;
      return row(tested ? 'xclipse-950+' : 'xclipse', 'radv-xclipse v1.9.0', 'download', tested ? 'tested' : 'try',
        tested ? null : 'xclipse-untested');
    }
    // Recommendation.forGpu's Mali branch runs on names with "Mali" (DeviceInfo.isMali), as here.
    if (g.vendor === 'mali' && /mali/i.test(g.raw)) {
      const m = g.model;
      // PanVK faux123 v1.1.9 is a download since table 4 (faux123's own release; before, import-only).
      if (bifrostMali(g)) return row('mali-bifrost', 'PanVK faux123 v1.1.9', 'download', 'tested', 'bifrost-slow');
      if (m === 925) return row('mali-g925', 'PanVK G925 v0.003', 'download', 'tested');
      const v9 = m === 57 || m === 68 || m === 77 || m === 78;
      const v10 = m === 310 || m === 510 || m === 610 || m === 710;
      const v11 = m === 615 || m === 715;
      const v12 = m === 620 || m === 720;
      const old = oldKernelPhone(model);
      if ((v9 || v10 || v11 || v12) && old) {
        return row((v9 ? 'mali-v9' : v10 ? 'mali-v10' : v11 ? 'mali-v11' : 'mali-v12') + '-' + old, 'PanVK faux123 v1.1.9', 'download', 'try');
      }
      if (v9 || v10 || v11 || v12) {
        const status = m === 57 || m === 68 || m === 610 ? 'tested' : 'try';
        return row(v9 ? 'mali-v9' : v10 ? 'mali-v10' : v11 ? 'mali-v11' : 'mali-v12', 'malisx2 0.7.0', 'download', status);
      }
      if (m >= 600) return row('mali-6xx+', 'JimVulkan mali-panvk r10', 'download', 'try');
      if (g.series === 'midgard' || g.series === 'utgard') return row('mali-old', null);
      return row('mali-other', 'PanVK faux123 v1.1.9', 'download', 'try', 'gpu-untested');
    }
    if (g.vendor === 'powervr') return row('powervr', 'system', 'system', 'try', 'powervr-slow');
    if (!g.raw) return row('unknown-name', 'auto', 'auto', 'try');
    return row('other', 'auto', 'auto', 'try', 'gpu-untested');
  }

  // --- the phone (User-Agent Client Hints, the User-Agent string) ---------------------------------------------------

  /**
   * {os: 'android'|'ios'|'desktop', android: major version or null, model: '' or the model, arch32: bool, reduced: bool}.
   * input: {ua, platform (navigator.platform), maxTouchPoints, uaData: {platform, platformVersion, model,
   * architecture, bitness, mobile} or null}.
   * Chrome's reduced User-Agent says "Android 10; K" on every phone, so its version and model mean nothing; the
   * client hints (getHighEntropyValues) give the real ones. Firefox keeps the real Android version, without a model.
   */
  function parseClient(input) {
    const ua = String((input && input.ua) || '');
    const platform = String((input && input.platform) || '');
    const d = (input && input.uaData) || {};
    const out = { os: 'desktop', android: null, model: '', arch32: false, reduced: false };
    const hintsAndroid = /^android$/i.test(d.platform || '');
    if (/iPhone|iPad|iPod/.test(ua) || (/^MacIntel$/.test(platform) && (input.maxTouchPoints || 0) > 1)) out.os = 'ios';
    else if (/Android/i.test(ua) || hintsAndroid) out.os = 'android';
    if (out.os !== 'android') return out;

    out.reduced = /Android 10; K\)/.test(ua);
    const pv = String(d.platformVersion || '');
    if (/^\d+/.test(pv)) out.android = parseInt(pv, 10);
    else if (!out.reduced) {
      const m = /Android (\d+)/.exec(ua);
      if (m) out.android = parseInt(m[1], 10);
    }
    let model = String(d.model || '').trim();
    if (!model && !out.reduced) {
      const m = /Android [\d.]+;(?: [a-z]{2}[-_][a-z]{2};)? ([^;)]+?)(?: Build\/[^;)]*)?[;)]/i.exec(ua);
      if (m && !/^(K|Mobile|Tablet|wv|U)$/i.test(m[1].trim())) model = m[1].trim();
    }
    out.model = model;
    // app/build.gradle abiFilters 'arm64-v8a': no 32-bit Android. "armv7l" is what a 32-bit kernel reports (a 32-bit
    // browser on a 64-bit kernel reads "armv8l"), so only that counts; the client hints' bitness describes the
    // browser, not the phone, and is not used.
    if (/\barmv7l\b/i.test(platform) || /\barmv7l\b/i.test(ua)) out.arch32 = true;
    return out;
  }

  // --- the CPU: normal arm64 APK or the ARMv8.0 APK ------------------------------------------------------------------

  /**
   * The Samsung chip behind a model code ("SM-G975F"), for the CPU question: 'exynos9810' | 'exynos9820' |
   * 'exynos990' | 'exynos-a73' (ARMv8.0) | 'exynos-ok' | 'snapdragon' (normal APK) | null (not on this list).
   * The flagships' suffix decides the chip: F, FD, B, DS and (Galaxy S9 / S10 / Note10) N are Exynos; U, U1, W, 0
   * (SM-G9730...), and the Korean S20 / Note20 (N) are Snapdragon. The mid-range Exynos 9610/9611/7884/7904 models
   * are Exynos everywhere. Strings: launch_cpu_rcpc_text (Exynos 9820/9825/990 in the Galaxy S10, Note10 and S20).
   */
  function samsungChip(model) {
    const m = /^(?:SAMSUNG[ -])?SM-([A-Z])(\d{3})(\d?)([A-Z0-9]*)/i.exec(String(model || '').trim());
    if (!m) return null;
    const code = m[1].toUpperCase() + m[2];
    const china = m[3] !== ''; // SM-G9730, SM-N9750: Snapdragon in China
    const suffix = m[4].toUpperCase();
    const exynosSuffix = (allowN) => !china && (/^(F|FD|FN|B|DS|BD)/.test(suffix) || (allowN && /^N/.test(suffix)));
    const pick = (chip, allowN) => (exynosSuffix(allowN) ? chip : 'snapdragon');
    // Galaxy S9 / S9+ / Note9 (Exynos 9810: Samsung M3 cores without LSE) and Note10 Lite (also 9810).
    if (/^(G960|G965|N960)$/.test(code)) return pick('exynos9810', true);
    if (code === 'N770') return 'exynos9810';
    // Galaxy S10e / S10 / S10+ / S10 5G (Exynos 9820), Note10 / Note10+ / Note10+ 5G (Exynos 9825): no LRCPC.
    if (/^(G970|G973|G975|G977)$/.test(code)) return pick('exynos9820', true);
    if (/^(N970|N971|N975|N976)$/.test(code)) return pick('exynos9820', true);
    // Galaxy S20 / S20+ / S20 Ultra, Note20 / Note20 Ultra (Exynos 990 outside Korea, the US and China): no LRCPC.
    if (/^(G980|G981|G985|G986|G988|N980|N981|N985|N986)$/.test(code)) return pick('exynos990', false);
    // Galaxy S20 FE: SM-G780F is Exynos 990; SM-G780G and the 5G SM-G781x are Snapdragon 865.
    if (code === 'G780') return suffix.startsWith('F') ? 'exynos990' : 'snapdragon';
    if (code === 'G781') return 'snapdragon';
    // Exynos 9610/9611 and 7884/7885/7904: Cortex-A73/A53, ARMv8.0 (no LSE). A50, A50s, A51, M21, M30s, M31, M31s,
    // F41, Tab S6 Lite; A20, A30, A30s, A40, M20, M30, A8 / A8+ (2018).
    if (/^(A505|A507|A515|M215|M307|M315|M317|F415|P610|P615|A205|A305|A307|A405|M205|M305|A530|A730)$/.test(code)) {
      return 'exynos-a73';
    }
    // Exynos 980 (Galaxy A51 5G, A71 5G): Cortex-A77/A55, the normal APK.
    if (/^(A516|A716)$/.test(code)) return 'exynos-ok';
    return null;
  }

  const V80_CHIPS = { 'exynos9810': 1, 'exynos9820': 1, 'exynos990': 1, 'exynos-a73': 1 };

  /**
   * {cpu: 'arm64' | 'armv8.0', sure, why}. The ARMv8.0 APK is for cores without LSE atomics (ARMv8.0: Cortex-A73/A53,
   * docs/research/armv80-2026-12-10.md) or without LRCPC (Samsung's own cores, docs/research/rcpc-2026-12-10.md;
   * DeviceInfo.cpuMissing). The browser cannot read /proc/cpuinfo, so the chip is inferred from the GPU, and from the
   * Samsung model code where the GPU name is ambiguous:
   *   Adreno 610            Snapdragon 460/662/665/680/685 (Cortex-A73/A53)            ARMv8.0 (launch_cpu_v80_text)
   *   other Adreno 6xx-8xx  Kryo cores with Cortex-A55 or newer                         normal
   *   Mali-G71/G72/G51      Exynos 8890/8895/9810/9610/9611/7884/7904, Kirin 710/960/970, Helio P23/P30/P60/P70:
   *                         Cortex-A73/A53 or Samsung M1-M3 cores                       ARMv8.0
   *   Mali-G76 MP12         Exynos 9820/9825 (Samsung M4 cores, no LRCPC)               ARMv8.0 (launch_cpu_rcpc_text)
   *   Mali-G76 without MCn  Samsung names have no core count: Exynos 9820/9825 (ARMv8.0) or Exynos 980/880 (normal):
   *                         the model code decides, unsure without it
   *   Mali-G76 MC4 / other  Helio G90T/G95 (Cortex-A76/A55), Kirin 980/990              normal
   *   Mali-G77 MP11 / no MC Exynos 990 (Samsung M5 cores, no LRCPC)                     ARMv8.0 (launch_cpu_rcpc_text)
   *   Mali-G77 MC7/MC9      Dimensity 1000-1200                                         normal
   *   Mali-G31, G52 MC6     TV boxes and handhelds (A53 or A55), Kirin 810 / Amlogic S922X  unsure
   *   other Malis, Xclipse, PowerVR B/C/D-Series                                        normal
   *   no GPU name           the Samsung model code, else unsure
   * "unsure" recommends the normal APK with the hint to take the ARMv8.0 one if the app asks for it (the launcher's
   * sheet "CPU HP ini butuh APK ARMv8.0", LauncherActivity).
   */
  function cpuBuild(g, model) {
    const chip = samsungChip(model);
    const v80 = (why) => ({ cpu: 'armv8.0', sure: true, why });
    const normal = (sure, why) => ({ cpu: 'arm64', sure, why });
    if (g.vendor === 'adreno') {
      if (g.model === 610) return v80('adreno610');
      if (g.model >= 600) return normal(true, 'gpu');
      if (chip && V80_CHIPS[chip]) return v80(chip);
      return normal(g.model > 0, g.model > 0 ? 'gpu' : 'unknown'); // below 600: unsupported anyway
    }
    if (g.vendor === 'mali') {
      const m = g.model;
      if (m === 71 || m === 72 || m === 51) return v80('mali-a73');
      if (m === 76) {
        if (g.cores === 12) return v80('exynos9820');
        if (g.cores === 0) {
          if (chip && V80_CHIPS[chip]) return v80(chip);
          if (chip) return normal(true, 'model');
          if (model && !/^(SAMSUNG[ -])?SM-/i.test(model)) return normal(true, 'gpu'); // Kirin 980/990 and others
          return normal(false, 'g76-samsung');
        }
        return normal(true, 'gpu');
      }
      if (m === 77) {
        if (g.cores === 11 || g.cores === 0) return v80('exynos990');
        return normal(true, 'gpu');
      }
      if (m === 31) return chip && V80_CHIPS[chip] ? v80(chip) : normal(false, 'unknown');
      // Mali-G52 MC6/MP6: Kirin 810 (Cortex-A76/A55) or Amlogic S922X (Cortex-A73/A53): unsure. Other G52s (Helio
      // G70-G88, P65, Exynos 850, Unisoc T610/T618: Cortex-A75/A55 or A55) are fine.
      if (m === 52 && g.cores === 6) return normal(false, 'unknown');
      if (m > 0) return normal(true, 'gpu');
      if (chip && V80_CHIPS[chip]) return v80(chip);
      return normal(false, 'unknown');
    }
    if (g.vendor === 'xclipse') return normal(true, 'gpu');
    if (g.vendor === 'powervr' && (g.series === 'b' || g.series === 'c' || g.series === 'd')) return normal(true, 'gpu');
    if (chip && V80_CHIPS[chip]) return v80(chip);
    if (chip) return normal(true, 'model');
    return normal(false, 'unknown');
  }

  // --- the decision --------------------------------------------------------------------------------------------------

  /**
   * The recommendation for one visitor. input: {gpu (the WebGL / WebGPU name, may be ''), ua, platform,
   * maxTouchPoints, uaData}. Returns:
   *   os         'android' | 'ios' | 'desktop'
   *   support    'not-android' | 'unsupported' | 'slow' | 'untested' | 'unknown' (no GPU name) | 'ok'
   *   problems   why it cannot run: 'android-old', '32bit', 'gpu-adreno-old', 'gpu-mali-old', 'gpu-powervr-old'
   *   warnings   'bifrost-slow', 'powervr-slow', 'hot-8gen1', 'hot-642l', 'xclipse-untested', 'gpu-untested',
   *              'gpu-unknown', 'android-unknown'
   *   cpu        'arm64' | 'armv8.0'; cpuSure (false: show the "if the app asks for ARMv8.0" hint); cpuWhy
   *   edition    'normal' | 'lite'; editionWhy 'potato' | 'powervr' | 'default'
   *   preset     {normal, lite}: AppFiles' suggestion in each edition (PRESET indexes, -1 for none)
   *   family, driver, tableWarning: tableRow's
   *   driverNote 'malisx2-old-kernel' (a phone oldKernelPhone knows: faux123 first), 'malisx2-dimensity' (another
   *              Mali-G610 / G710: malisx2 fails on the Dimensity 8000/8100/9000, the app reads the SoC), or null
   *   gpu, client: the parsed inputs
   */
  function decide(input) {
    input = input || {};
    const client = parseClient(input);
    const g = parseGpu(input.gpu);
    const out = {
      os: client.os, support: 'ok', problems: [], warnings: [], cpu: 'arm64', cpuSure: true, cpuWhy: '',
      edition: 'normal', editionWhy: 'default', preset: { normal: -1, lite: -1 }, family: '', driver: null,
      tableWarning: null, driverNote: null, gpu: g, client,
    };
    if (client.os !== 'android') {
      out.support = 'not-android';
      return out;
    }

    // Android 11+ (app/build.gradle minSdk 30), arm64 only (abiFilters 'arm64-v8a').
    if (client.android != null && client.android < 11) out.problems.push('android-old');
    if (client.android == null) out.warnings.push('android-unknown');
    if (client.arch32) out.problems.push('32bit');

    // GPUs the app cannot run on. DeviceInfo.gpuProblem: an Adreno below the 600 is too old (no Vulkan 1.3 driver,
    // Turnip covers a6xx and newer). Mali Midgard (T-series) and Utgard (Mali-400/450): no Vulkan 1.3 driver at all
    // (the Mali drivers the app offers start at Bifrost, Recommendation.forGpu). PowerVR Rogue (GE8xxx in the Helio
    // G35/G37/P35, GM9446, GX6xxx) and SGX: no Vulkan 1.3 driver and no alternative.
    let slow = false, untested = false;
    if (g.vendor === 'adreno' && g.model > 0 && g.model < 600) out.problems.push('gpu-adreno-old');
    if (g.vendor === 'mali' && (g.series === 'midgard' || g.series === 'utgard')) out.problems.push('gpu-mali-old');
    if (g.vendor === 'powervr' && (g.series === 'rogue' || g.series === 'sgx')) out.problems.push('gpu-powervr-old');

    // Runs, but very slowly: Recommendation's rec_warn_bifrost (3-8 fps in battle) and rec_warn_powervr (8-22 fps,
    // GPU stalls; no alternative driver for PowerVR).
    if (bifrostMali(g)) { out.warnings.push('bifrost-slow'); slow = true; }
    if (g.vendor === 'powervr' && g.series === 'b') { out.warnings.push('powervr-slow'); slow = true; }

    const row = tableRow(g, client.model);
    out.family = row.family;
    out.driver = row.driver;
    out.tableWarning = row.warning;
    if (g.vendor === 'mali' && (g.model === 610 || g.model === 710)) {
      out.driverNote = /-d(8100|9000)$/.test(row.family) ? 'malisx2-old-kernel' : 'malisx2-dimensity';
    }
    if (row.warning === 'hot-8gen1' || row.warning === 'hot-642l' || row.warning === 'xclipse-untested') {
      out.warnings.push(row.warning);
      if (row.warning === 'xclipse-untested') untested = true;
    }
    // Not in the table's tested rows: an Adreno or Xclipse without a number (a browser may hide it), a Mali the table
    // has no row for (mali-other, mali-6xx+, or an "Immortalis" name without "Mali": forGpu's "other"), a PowerVR other
    // than the B-Series, any other GPU. Xclipse below 950: xclipse-untested above.
    const untestedGpu = g.vendor === 'other'
      || (g.vendor === 'adreno' && !g.model)
      || (g.vendor === 'xclipse' && !g.model)
      || (g.vendor === 'mali' && !g.series && (row.family === 'mali-other' || row.family === 'mali-6xx+' || row.family === 'other'))
      || (g.vendor === 'powervr' && (g.series === 'c' || g.series === 'd' || !g.series));
    if (!g.raw) out.warnings.push('gpu-unknown');
    else if (untestedGpu) {
      out.warnings.push('gpu-untested');
      untested = true;
    }

    const cpu = cpuBuild(g, client.model);
    out.cpu = cpu.cpu;
    out.cpuSure = cpu.sure;
    out.cpuWhy = cpu.why;

    // Edition: Lite where the app suggests Kentang (DeviceInfo.potatoGpu: Bifrost Malis, the G57 MC1/MC2, the Adreno
    // below 630) and on the PowerVR B-Series (8-22 fps, Recommendation's powervr row); the normal app otherwise.
    if (potatoGpu(g)) { out.edition = 'lite'; out.editionWhy = 'potato'; }
    else if (g.vendor === 'powervr' && g.series === 'b') { out.edition = 'lite'; out.editionWhy = 'powervr'; }
    out.preset.normal = normalPreset(g);
    out.preset.lite = litePreset(out.preset.normal);

    out.support = out.problems.length ? 'unsupported' : slow ? 'slow' : untested ? 'untested' : !g.raw ? 'unknown' : 'ok';
    return out;
  }

  /**
   * A release's APKs by edition and CPU: {normal: {arm64, armv80}, lite: {arm64, armv80}}, each the asset or null.
   * Names (tools/app/build_apk.ps1): b4s-<ver>-android-arm64.apk, b4slite-<ver>-android-arm64.apk,
   * b4s-<ver>-android-armv8.0.apk, b4slite-<ver>-android-armv8.0.apk; 1.0 had b4s-1.0.apk. PGO builds are left out.
   * Each asset gets .sha256 (the hex from the API's "digest", else null) and .sha256Url (the .sha256 file's link).
   */
  function pickAssets(assets) {
    const out = { normal: { arm64: null, armv80: null }, lite: { arm64: null, armv80: null } };
    const list = Array.isArray(assets) ? assets : [];
    const byName = {};
    for (const a of list) if (a && a.name) byName[a.name] = a;
    for (const a of list) {
      if (!a || !a.name) continue;
      const m = /^(b4s|b4slite)-(.+?)(?:-android-(arm64|armv8\.0))?\.apk$/i.exec(a.name);
      if (!m || /pgo/i.test(m[2])) continue;
      const ed = m[1].toLowerCase() === 'b4slite' ? 'lite' : 'normal';
      const cpu = (m[3] || 'arm64').toLowerCase() === 'armv8.0' ? 'armv80' : 'arm64';
      const prev = out[ed][cpu];
      if (prev && !m[3]) continue; // prefer "-android-arm64.apk" over a plain name
      const d = /^sha256:([0-9a-f]{64})$/i.exec(String(a.digest || ''));
      const side = byName[a.name + '.sha256'];
      out[ed][cpu] = {
        name: a.name, size: a.size || 0, url: a.browser_download_url || '',
        sha256: d ? d[1].toLowerCase() : null, sha256Url: side ? side.browser_download_url || '' : '',
      };
    }
    return out;
  }

  return { PRESET, parseGpu, parseClient, samsungChip, cpuBuild, tableRow, oldKernelPhone, normalPreset, litePreset, potatoGpu,
    bifrostMali, smallMali, bigNewMali, turnipZKnows, decide, pickAssets };
});
