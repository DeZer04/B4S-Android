package io.github.dezer04.b4s;

import android.content.Context;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §4): what the launcher recommends for
 * a GPU, in one table: the driver (first choice, then the alternatives, each with how sure we are), the graphics preset,
 * the shadows, the frame cap and a warning. Beranda's Rekomendasi card, the first-run flow, the Driver page and B4S Lite's
 * tips read it; so do the older entry points, which keep their results:
 * <ul>
 *   <li>DriverManager.recommended(gpu) is {@link #remotes()}: the same downloads in the same order as before (TurnipZ on
 *       the Adreno its table knows, Turnip Gen8 V37/V39 on an 8xx, radv-xclipse, PanVK G925, JimVulkan r10), plus
 *       malisx2 0.7.0 for the Mali v9-v12 families (docs/release/malisx2-announce-2026-12-10.md): first on the G57, G68,
 *       G77 and G78, after JimVulkan r10 on the G310-G720; and since 2026-12-11 Mainline Turnip v32 on the Adreno 618,
 *       730-739 and 8xx, never first. It is all "Unduh driver" lists on a GPU that is not a Mali (SettingsPage);</li>
 *   <li>AppFiles.recommendedPreset / recommendedShadows read {@link #normalPreset} / {@link #shadows} (agent LOWEND's
 *       Kentang for the Bifrost Malis, the G57 MC1/MC2 and the Adreno below 630; one step lighter in B4S Lite);</li>
 *   <li>the frame cap is 30 on every GPU (AppFiles.applyRecommended), with FpsLock.hint24's 24 on the weakest GPUs at
 *       120 Hz (FPS Otomatis steps there by itself); 1080p and 2K stay RES2K's rule (AppFiles.presetOffered), never a
 *       recommendation.</li>
 * </ul>
 * The evidence column (M: measured in testers' logs, F:/log sumeragi/tester/_STATUS.txt; I: inferred from the family)
 * is in the comments below and in device.txt ("recommendation: ... table v1", describe()). The table ages fast: when a
 * tester's log changes a row, change it here and raise TABLE.
 */
final class Recommendation {
    /** The table's version, for device.txt. */
    static final int TABLE = 2; // B4S, 2026-12-11: 2, Mainline Turnip v32 in the Adreno 618, 730-739 and 8xx rows

    /** How sure the table is about a driver on this GPU. */
    static final int TESTED = 0, TRY = 1, FALLBACK = 2, NOT_ADVISED = 3, CANNOT = 4;

    /** A driver the table names. */
    static final class Driver {
        /** AUTO: "Otomatis" (the bundled Turnip on an Adreno 6xx/7xx); REMOTE: a download; IMPORT: a file only; SYSTEM: the phone's own. */
        static final int AUTO = 0, REMOTE = 1, IMPORT = 2, SYSTEM = 3;
        final int kind;
        /** Its name as shown ("malisx2 0.7.0"). */
        final String name;
        /** The download (REMOTE only). */
        final DriverManager.Remote remote;
        /** A word that finds it among the installed drivers' labels (lower case), null for AUTO / SYSTEM. */
        final String match;
        final int status;
        /** Why, in the launcher's language (may be null). */
        final String note;

        Driver(int kind, String name, DriverManager.Remote remote, String match, int status, String note) {
            this.kind = kind;
            this.name = name;
            this.remote = remote;
            this.match = match;
            this.status = status;
            this.note = note;
        }

        /** The installed driver this entry names (its label holds `match`), or null. Reads /sdcard: not on the main thread in loops. */
        DriverManager.Installed installed() {
            if (match == null || !AppFiles.hasFileAccess()) return null;
            for (DriverManager.Installed d : DriverManager.list()) {
                if (d.label().toLowerCase(Locale.ROOT).contains(match)) return d;
            }
            return null;
        }
    }

    final String gpu;
    /** A short name of the row, for the logs ("adreno-650", "mali-v9", ...). */
    final String family;
    /** The preset (AppFiles.recommendedPreset: Lite's step included), -1 when the table has none for this GPU. */
    final int preset;
    final boolean shadows;
    final int fps = 30;
    /** The first is the recommendation; the rest are alternatives, in order. Never empty (AUTO at least). */
    final List<Driver> drivers;
    /** A warning in the launcher's language, or null. */
    final String warning;
    /** M (measured) or I (inferred), with the testers' data, for device.txt. */
    final String evidence;

    private Recommendation(String gpu, String family, List<Driver> drivers, String warning, String evidence) {
        this.gpu = gpu == null ? "" : gpu;
        this.family = family;
        this.preset = AppFiles.recommendedPreset(this.gpu);
        this.shadows = AppFiles.recommendedShadows(this.gpu);
        this.drivers = Collections.unmodifiableList(drivers);
        this.warning = warning;
        this.evidence = evidence;
    }

    /** The recommended driver (the first). */
    Driver driver() {
        return drivers.get(0);
    }

    /** The downloads among the drivers, in the table's order (DriverManager.recommended). */
    List<DriverManager.Remote> remotes() {
        final List<DriverManager.Remote> out = new ArrayList<>();
        for (Driver d : drivers) if (d.remote != null) out.add(d.remote);
        return out;
    }

    /**
     * Whether the driver in force is the recommended one: Otomatis or the bundled Turnip for AUTO, the phone's for SYSTEM,
     * an installed driver whose label holds the entry's word for REMOTE / IMPORT. Reads /sdcard (DriverManager.find).
     */
    boolean driverInUse(Context c) {
        final Driver d = driver();
        final String used = AppFiles.effectiveDriver(c);
        switch (d.kind) {
            case Driver.AUTO:
                return AppFiles.DRIVER_BUNDLED.equals(used);
            case Driver.SYSTEM:
                return AppFiles.DRIVER_SYSTEM.equals(used);
            default:
                final DriverManager.Installed i = AppFiles.hasFileAccess() ? DriverManager.find(used) : null;
                return i != null && d.match != null && i.label().toLowerCase(Locale.ROOT).contains(d.match);
        }
    }

    /** For device.txt: "table v1, mali-v9 (M ...): driver malisx2 0.7.0 tested; preset Kentang, shadows off, 30 fps". */
    String describe() {
        final Driver d = driver();
        return "table v" + TABLE + ", " + family + " (" + evidence + "): driver " + logName(d) + " " + STATUS_LOG[d.status]
                + (drivers.size() > 1 ? " (then " + alternatives() + ")" : "") + "; preset "
                + (preset >= 0 ? AppFiles.PRESET_NAMES[preset] : "none") + ", shadows " + (shadows ? "on" : "off") + ", " + fps + " fps";
    }

    private static final String[] STATUS_LOG = {"tested", "to try", "fallback", "not advised", "cannot"};

    private static String logName(Driver d) {
        return d.kind == Driver.AUTO ? "auto (bundled Turnip)" : d.kind == Driver.SYSTEM ? "system" : d.name;
    }

    private String alternatives() {
        final StringBuilder s = new StringBuilder();
        for (int i = 1; i < drivers.size(); i++) s.append(i > 1 ? ", " : "").append(logName(drivers.get(i)));
        return s.toString();
    }

    /** The status's words ("Teruji di HP tester", "Bisa dicoba", ...). */
    static String statusName(int status) {
        return Lang.t(STATUS_NAMES[status]);
    }

    private static final int[] STATUS_NAMES = {R.string.rec_status_tested, R.string.rec_status_try, R.string.rec_status_fallback,
            R.string.rec_status_not_advised, R.string.rec_status_cannot};

    // --- the table -----------------------------------------------------------------------------------------------------

    /** The row for `gpu` (the GLES name, "Adreno (TM) 710", "Mali-G57 MC2"); an unknown or empty name gets "Otomatis". */
    static Recommendation forGpu(String gpu) {
        final String g = gpu == null ? "" : gpu;
        final List<Driver> d = new ArrayList<>();
        final int adreno = DeviceInfo.adrenoModel(g);
        // --- Adreno -------------------------------------------------------------------------------------------------
        if (DeviceInfo.isAdreno(g) && adreno >= 800) {
            // M: Xiaomi 15 (830) V37 17 min 30 fps, vivo (829) V37 30 fps; V39 lost the device on 825, 829, 830.
            d.add(remote("Turnip Gen8 V37", gen8V37(g), "v37", TESTED, Lang.t(R.string.rec_note_gen8)));
            d.add(remote("Turnip Gen8 V39", gen8V39(), "v39", NOT_ADVISED, null));
            if (DriverManager.turnipZKnows(adreno)) {
                d.add(remote("TurnipZ v0.5.0", turnipZ(Lang.t(R.string.driver_rec_try, g)), "turnipz", TRY, null));
            }
            // M: Xiaomi 15 (830) Mainline v32 on dev36-dev45: 8-11 min sessions, battle 35 fps at a cap of 60 (older builds;
            // V37 is the tested first).
            d.add(remote(MAINLINE_V32, mainlineV32(Lang.t(R.string.driver_rec_try, g)), V32_MATCH, TRY,
                    Lang.t(R.string.rec_note_mainline_8xx)));
            d.add(system(TRY, Lang.t(R.string.rec_note_system_adreno8)));
            return new Recommendation(g, "adreno-8xx", d, null, "M: Xiaomi 15 V37 30 fps, vivo 829 V37 30 fps; V39 device lost 825/829/830");
        }
        if (DeviceInfo.isAdreno(g) && adreno >= 600) {
            final boolean z = DriverManager.turnipZKnows(adreno);
            final DriverManager.Remote zr = z ? turnipZ(Lang.t(adreno == 650 ? R.string.driver_rec_tested : R.string.driver_rec_try, g)) : null;
            // M: POCO F4 (650) TurnipZ 44 min; realme GT Master (642L): the bundled Turnip lost the device in its first minutes.
            // M: OPPO CPH2631 (610) TurnipZ 15 min median 30; Redmi Note X3 NFC (640) 55 min median 29.
            if (zr != null && (adreno == 650 || adreno == 642 || adreno < 620)) {
                d.add(remote("TurnipZ v0.5.0", zr, "turnipz", TESTED,
                        Lang.t(adreno < 620 ? R.string.rec_note_turnipz_6xx : R.string.rec_note_turnipz_650)));
                if (adreno == 618) {
                    // M: POCO X3 NFC (618) Mainline v32: dev38 Super Ringan 27 min without a crash, 26.3 fps; later 27, 6.5 and
                    // 11.7 min without a device lost after the getfiberid fix.
                    d.add(remote(MAINLINE_V32, mainlineV32(Lang.t(R.string.driver_rec_tested, g)), V32_MATCH, TESTED,
                            Lang.t(R.string.rec_note_mainline_618)));
                }
                d.add(auto(FALLBACK, Lang.t(R.string.rec_note_auto_turnip)));
                return new Recommendation(g, adreno < 620 ? "adreno-610-619" : "adreno-642l-650", d, null,
                        adreno < 620 ? "M: CPH2631 TurnipZ 15 min median 30" : "M: F4 TurnipZ 44 min; bundled Turnip device lost 6-30 min");
            }
            // M: Poco X6 (710) and Redmi Note 13 Pro (51 min, 30 fps) on the bundled Turnip; 730: F4 GT 76 min, throttles.
            d.add(auto(TESTED, Lang.t(R.string.rec_note_auto_turnip)));
            if (adreno >= 730 && adreno < 740) {
                // M: POCO F4 GT (730) Mainline v32 on 1.0.2, dev46, 1.1.0 and 1.1.1-dev8: Kualitas + shadows, battle steady
                // at 30, sessions of 15 min and more.
                d.add(remote(MAINLINE_V32, mainlineV32(Lang.t(R.string.driver_rec_tested, g)), V32_MATCH, TESTED,
                        Lang.t(R.string.rec_note_mainline_730)));
            }
            if (zr != null) d.add(remote("TurnipZ v0.5.0", zr, "turnipz", TRY, null));
            final String family = adreno < 630 ? "adreno-620-629" : adreno < 730 ? "adreno-630-729" : adreno < 740 ? "adreno-730-739" : "adreno-740-799";
            final String warn = adreno >= 730 && adreno < 740 ? Lang.t(R.string.rec_warn_hot) : null;
            return new Recommendation(g, family, d, warn, adreno >= 630 && adreno < 740 ? "M: X6 710, RN13 Pro 51 min 30 fps, F4 GT 76 min" : "I");
        }
        if (DeviceInfo.isAdreno(g)) { // an Adreno below the 600: no Vulkan 1.3 driver (DeviceInfo.gpuProblem)
            d.add(system(CANNOT, Lang.t(R.string.device_gpu_too_old, g)));
            return new Recommendation(g, "adreno-old", d, Lang.t(R.string.device_gpu_too_old, g), "I");
        }
        // --- Xclipse ------------------------------------------------------------------------------------------------
        if (DeviceInfo.isXclipse(g)) {
            // M: Galaxy S26 (960) radv-xclipse v1.9.0 77 min, battle 59.9 fps; Galaxy A56 (540) on Samsung's driver: no BC, dark.
            final boolean tested = DeviceInfo.xclipseModel(g) >= 950;
            d.add(remote("radv-xclipse v1.9.0", radvXclipse(), "xclipse", tested ? TESTED : TRY, Lang.t(R.string.rec_note_xclipse)));
            d.add(system(NOT_ADVISED, Lang.t(R.string.rec_note_system_xclipse)));
            return new Recommendation(g, tested ? "xclipse-950+" : "xclipse", d, tested ? null : Lang.t(R.string.rec_warn_xclipse),
                    tested ? "M: S26 77 min battle 59.9" : "M: A56 system driver bad; radv I");
        }
        // --- Mali ---------------------------------------------------------------------------------------------------
        if (DeviceInfo.isMali(g)) { // as DriverManager.recommended was: a name with "Mali" (an "Immortalis-..." alone: Otomatis)
            final int model = DeviceInfo.maliModel(g);
            final String noSystem = Lang.t(R.string.rec_note_system_mali);
            if (DeviceInfo.bifrostMali(g)) {
                // M: S10+ (G76) 3-5 fps, realme 6 (G52) 3 fps, G52 MC2 7-13; soulexit drew spikes on G52; malisx2 is Vulkan 1.1 here.
                d.add(importOnly("PanVK faux123 v1.1.9", "faux123", TESTED, Lang.t(R.string.rec_note_faux_bifrost)));
                d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_jim_bifrost, g)), "devel-r10", TRY, null));
                d.add(new Driver(Driver.IMPORT, "malisx2", null, "malisx2", CANNOT, Lang.t(R.string.rec_note_malisx2_v7)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, "mali-bifrost", d, Lang.t(R.string.rec_warn_bifrost), "M: S10+ 3-5 fps, realme 6 3 fps, G52 MC2 7-13");
            }
            if (model == 57 || model == 68 || model == 77 || model == 78) {
                // M: G57 X6853 malisx2 20.6 vs 8.9 fps (faux123), glitch gone; G68 CPH2603 median 28; G77/G78 I.
                final boolean tested = model == 57 || model == 68;
                d.add(remote(MALISX2, malisx2(Lang.t(tested ? R.string.driver_rec_tested : R.string.driver_rec_try, g)), "malisx2",
                        tested ? TESTED : TRY, Lang.t(R.string.rec_note_malisx2_v9)));
                d.add(importOnly("PanVK faux123 v1.1.9", "faux123", FALLBACK, Lang.t(R.string.rec_note_faux_import)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, "mali-v9", d, null, tested ? "M: G57 X6853 20.6 vs 8.9 fps, G68 CPH2603 median 28" : "I");
            }
            if (model == 925) {
                // M: Dimensity 9500 PanVK G925 v0.003 63 min 30 fps; JimVulkan r10 lost the device in 12 s.
                d.add(remote("PanVK G925 v0.003", g925(g), "g925", TESTED, Lang.t(R.string.rec_note_g925)));
                d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_jim, g)), "devel-r10", NOT_ADVISED, Lang.t(R.string.rec_note_jim_g925)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, "mali-g925", d, null, "M: 63 min 30 fps; r10 device lost in 12 s");
            }
            if (model >= 600) {
                final boolean v12 = model == 620 || model == 720;
                final boolean v11 = model == 615 || model == 715;
                final boolean v10 = model == 310 || model == 510 || model == 610 || model == 710;
                if (model == 610) {
                    // M: GT 20 Pro (G610) faux123 battle 47-50 fps at 60.
                    d.add(importOnly("PanVK faux123 v1.1.9", "faux123", TESTED, Lang.t(R.string.rec_note_faux_g610)));
                }
                // M: G615 (Dimensity 7300) r10 28-30 fps; X7 Pro (G720) r10 and malisx2 30 fps; X6891 30.
                d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_jim, g)), "devel-r10", model == 615 || model == 720 ? TESTED : TRY,
                        Lang.t(R.string.rec_note_jim_surface)));
                if (v10 || v11 || v12) {
                    d.add(remote(MALISX2, malisx2(Lang.t(R.string.driver_rec_try, g)), "malisx2", model == 720 ? TESTED : TRY,
                            Lang.t(model == 720 ? R.string.rec_note_malisx2_g720 : R.string.rec_note_malisx2_try)));
                }
                if (model == 615) d.add(importOnly("PanVK faux123 v1.1.9", "faux123", FALLBACK, Lang.t(R.string.rec_note_faux_import)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, v12 ? "mali-v12" : v11 ? "mali-v11" : v10 ? "mali-v10" : "mali-6xx+", d, null,
                        model == 610 ? "M: GT 20 Pro 47-50 at 60" : model == 615 ? "M: G615 D7300 28-30" : model == 720 ? "M: X7 Pro r10/malisx2 30" : "I");
            }
            // An older Valhall without a tested driver (G71/G72 are Bifrost above): faux123 by import, as before.
            d.add(importOnly("PanVK faux123 v1.1.9", "faux123", TRY, Lang.t(R.string.rec_note_faux_import)));
            d.add(system(CANNOT, noSystem));
            return new Recommendation(g, "mali-other", d, Lang.t(R.string.rec_warn_unknown), "I");
        }
        // --- PowerVR and the rest -----------------------------------------------------------------------------------
        if (g.toLowerCase(Locale.ROOT).contains("powervr")) {
            // M: citrine (BXM-8-256), one session: 9 fps, GPU stalls, ANR.
            d.add(system(TRY, Lang.t(R.string.rec_note_powervr)));
            return new Recommendation(g, "powervr", d, Lang.t(R.string.rec_warn_powervr), "M: citrine one session 9 fps");
        }
        d.add(auto(TRY, null));
        return new Recommendation(g, g.isEmpty() ? "unknown-name" : "other", d, g.isEmpty() ? null : Lang.t(R.string.rec_warn_unknown), "-");
    }

    /**
     * The normal edition's preset for `gpu` (AppFiles.recommendedPreset adds Lite's step), or -1. From the phone runs and
     * the testers' logs (AppFiles.recommendedPreset's notes):
     * Kentang for DeviceInfo.potatoGpu (Bifrost Malis, the G57 MC1/MC2, Adreno below 630; B4S, 2026-12-10, owner);
     * Super Ringan for the other small Malis; Seimbang for a 5th-generation Mali with 6+ cores; Ringan for the bigger
     * Malis and the Adreno 630-729; Seimbang for the Adreno 730-739; Kualitas for the Adreno 740 and newer; none for the
     * others (Xclipse, PowerVR, an unknown name: §4 lists presets for them, but none is applied without a tester's log).
     */
    static int normalPreset(String gpu) {
        if (DeviceInfo.potatoGpu(gpu)) return AppFiles.PRESET_POTATO;
        if (DeviceInfo.isMali(gpu)) {
            if (DeviceInfo.smallMali(gpu)) return AppFiles.PRESET_SUPER_LIGHT;
            return DeviceInfo.bigNewMali(gpu) ? AppFiles.PRESET_BALANCED : AppFiles.PRESET_LIGHT;
        }
        final int model = DeviceInfo.adrenoModel(gpu);
        if (model >= 630 && model < 730) return AppFiles.PRESET_LIGHT;
        if (model >= 730 && model < 740) return AppFiles.PRESET_BALANCED;
        if (model >= 740) return 0;
        return -1;
    }

    /** Shadows with the suggested preset: off on the lightest presets and on a Mali older than bigNewMali; never in Lite. */
    static boolean shadows(String gpu, int preset) {
        if (BuildConfig.LITE) return false;
        return preset != AppFiles.PRESET_SUPER_LIGHT && preset != AppFiles.PRESET_ULTRA_LIGHT && preset != AppFiles.PRESET_POTATO
                && (!DeviceInfo.isMali(gpu) || DeviceInfo.bigNewMali(gpu));
    }

    /**
     * The 24 FPS hint for this phone (FpsLock.hint24: the weakest GPUs, a 120 Hz panel, the lock at 30, not Otomatis), as a
     * line for Beranda and Pengaturan, or null.
     */
    static String fpsHint(Context c) {
        if (AppFiles.fpsAuto(c)) return null;
        final float hz = FpsLock.hint24(AppFiles.panelRates(c), AppFiles.fpsLockSaved(c), AppFiles.prefs(c).getString("gpu_name", ""));
        return hz > 0f ? Lang.t(R.string.set_perf_fps_hint24, Math.round(hz)) : null;
    }

    // --- the entries -----------------------------------------------------------------------------------------------------

    private static final String JIM = "JimVulkan mali-panvk r10", MALISX2 = "malisx2 0.7.0", MAINLINE_V32 = "Mainline Turnip v32";
    /** Found in an installed v32's label by its zip's name ("mainline-turnip-V32.zip"; the "sync" variant's does not hold it). */
    private static final String V32_MATCH = "mainline-turnip-v32";

    private static Driver remote(String name, DriverManager.Remote r, String match, int status, String note) {
        return new Driver(Driver.REMOTE, name, r, match, status, note);
    }

    private static Driver importOnly(String name, String match, int status, String note) {
        return new Driver(Driver.IMPORT, name, null, match, status, note);
    }

    private static Driver auto(int status, String note) {
        return new Driver(Driver.AUTO, Lang.t(R.string.rec_driver_auto), null, null, status, note);
    }

    private static Driver system(int status, String note) {
        return new Driver(Driver.SYSTEM, Lang.t(R.string.home_driver_system), null, null, status, note);
    }

    // The downloads (moved from DriverManager.recommended, unchanged; malisx2 added 2026-12-10).

    static DriverManager.Remote turnipZ(String why) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_turnipz, why), "turnipz-v0.5.0",
                "TurnipZ-0.5.0.zip", "https://github.com/AlexSanz0902/turnip-sd865-z/releases/download/v0.5.0/TurnipZ-0.5.0.zip",
                "2026-11-30", 2986440, false);
    }

    private static DriverManager.Remote gen8V37(String gpu) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_gen8_v37, gpu), "turnip-gen8-v37", "Turnip_Gen8_V37.zip",
                "https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/download/v37/Turnip_Gen8_V37.zip", "2026-09-30", 2767183, false);
    }

    private static DriverManager.Remote gen8V39() {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_gen8_v39), "turnip-gen8-v39", "Turnip_Gen8_V39.zip",
                "https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/download/v39/Turnip_Gen8_V39.zip", "2026-11-07", 2668050, false);
    }

    /**
     * B4S, 2026-12-11 (owner): Mainline Turnip v32 (whitebelyash/AdrenoToolsDrivers tu_v32, Mesa 26.3-devel 9c7e022677;
     * not its "sync" variant), in the rows whose testers ran it (Adreno 618, 730-739, 8xx). "Unduh driver" no longer lists
     * every release of that repo (SettingsPage.showDownloads: this table only). The tag is the release's own, so
     * source.txt reads "unduhan tu_v32" as a download from that list did.
     */
    private static DriverManager.Remote mainlineV32(String why) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_mainline_v32, why), "tu_v32", "mainline-turnip-V32.zip",
                "https://github.com/whitebelyash/AdrenoToolsDrivers/releases/download/tu_v32/mainline-turnip-V32.zip",
                "2026-09-19", 2640415, false);
    }

    private static DriverManager.Remote radvXclipse() {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_xclipse), "radv-xclipse-v1.9.0", "radv-xclipse-27.0.0-devel-cc87fdf.zip",
                "https://github.com/JimVulkan/radv-xclipse/releases/download/v1.9.0/radv-xclipse-27.0.0-devel-cc87fdf.zip",
                "2026-11-11", 4396585, false);
    }

    private static DriverManager.Remote g925(String gpu) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_g925, gpu), "panvk-g925-v0.0.3",
                "PanVK-Kbase-Android-g925-v13-csf-v0.0.3-Mesa-27.0.0-devel-eed0ec65125.zip",
                "https://github.com/adesyaefull/panvk-kbase-android-g925-release/releases/download/v0.0.3-csf-20261206/"
                        + "PanVK-Kbase-Android-g925-v13-csf-v0.0.3-Mesa-27.0.0-devel-eed0ec65125.zip",
                "2026-12-06", 4791184, false);
    }

    private static DriverManager.Remote jim(String why) {
        return new DriverManager.Remote(why, "jimvulkan-r10", "mali-panvk-27.0.0-devel-r10.zip",
                "https://github.com/JimVulkan/mali-panvk/releases/download/v1.6.0/mali-panvk-27.0.0-devel-r10.zip", "2026-11-04", 0, false);
    }

    /** malisx2 0.7.0 (bmdhacks/malisx2, docs/release/malisx2-announce-2026-12-10.md): Mali v9-v12, Vulkan 1.3. */
    private static DriverManager.Remote malisx2(String why) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_malisx2, why), "malisx2-v0.7.0", "malisx2-0.7.0-7ff78affed.zip",
                "https://github.com/bmdhacks/malisx2/releases/download/v0.7.0/malisx2-0.7.0-7ff78affed.zip", "2026-12-09", 0, false);
    }
}
