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
 *       malisx2 0.7.0 for the Mali v9-v12 families (docs/research/lowend-2026-12-10.md); since 2026-12-11
 *       Mainline Turnip v32 on the Adreno 618, 730-739 and 8xx; since table 3 (2026-12-11, owner) malisx2 first on every
 *       Mali v9-v12 (G57-G720) and Mainline v32 first on the 730-739; since table 4 PanVK faux123 v1.1.9 (faux123's own
 *       release) on the Malis that list it, and the SoC (forThisPhone: no malisx2 on the Dimensity 8000/8100/9000). It is
 *       all "Unduh driver" lists (SettingsPage); {@link #firstDownload()} is what a crash or the Mali check offers as
 *       "disarankan";</li>
 *   <li>AppFiles.recommendedPreset / recommendedShadows read {@link #normalPreset} / {@link #shadows} (agent LOWEND's
 *       Kentang for the Bifrost Malis, the G57 MC1/MC2 and the Adreno below 630; one step lighter in B4S Lite);</li>
 *   <li>the frame cap is 30 on every GPU (AppFiles.applyRecommended), with FpsLock.hint24's 24 on the weakest GPUs at
 *       120 Hz (FPS Otomatis steps there by itself); 1080p and 2K stay RES2K's rule (AppFiles.presetOffered), never a
 *       recommendation.</li>
 * </ul>
 * The evidence column (M: measured in testers' logs, F:/log sumeragi/tester/_STATUS.txt; I: inferred from the family)
 * is in the comments below and in device.txt ("recommendation: ... table v1", describe()). Since table 3 the M numbers
 * come from the 2026-12-11 audit of every tester log (563 sessions on 46 phones, 1.0+ builds first, sessions on incomplete
 * or corrupt game data left out; minutes from the per-second perf lines, not _STATUS's durations). The table ages fast:
 * when a tester's log changes a row, change it here and raise TABLE.
 */
final class Recommendation {
    /** The table's version, for device.txt. */
    // B4S, 2026-12-11: 2, Mainline Turnip v32 in the Adreno 618, 730-739 and 8xx rows. 3 (owner, from the audit of every
    // tester log): malisx2 first on the Mali v9-v12, Mainline v32 first on the 730, the 642L out of the 650's row (bundled
    // Turnip, TurnipZ not advised), r10 not advised on Bifrost and the G610, V39 last on the 8xx, both v32 zips matched.
    // 4 (owner): the SoC joins the GPU name (forThisPhone): malisx2 cannot on the Dimensity 8000/8100/9000 (faux123
    // first there), and PanVK faux123 v1.1.9 is a download (faux123's own release) wherever it was import-only.
    static final int TABLE = 4;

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
        /**
         * A word that finds it among the installed drivers' labels (lower case), null for AUTO / SYSTEM; B4S, 2026-12-11:
         * several words split by '|' when one driver ships as more than one zip (V32_MATCH), any of them finds it.
         */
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
                if (matches(d.label())) return d;
            }
            return null;
        }

        /** Whether an installed driver's label is this entry's: it holds `match`, or one of its '|'-separated words. */
        boolean matches(String label) {
            if (match == null || label == null) return false;
            final String l = label.toLowerCase(Locale.ROOT);
            for (String w : match.split("\\|")) if (!w.isEmpty() && l.contains(w)) return true;
            return false;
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
        final String used = AppFiles.effectiveDriver(c);
        return inForce(driver(), used, usedLabel(used));
    }

    /**
     * B4S, 2026-12-11 (table 3, owner): the table's entry the driver in force counts as, when it is fine for this GPU: the
     * first entry (driverInUse), or else any entry tested here (JimVulkan r10 on a G720 or G615 MC2, faux123 on a G610,
     * now that malisx2 is first there); null when neither. Beranda's driver chip and its card, Terapkan and Pengaturan's
     * Dasar row ask for a change only without one; Terapkan still installs the first entry then. Reads /sdcard.
     */
    Driver acceptedDriver(Context c) {
        final String used = AppFiles.effectiveDriver(c);
        return accepted(used, usedLabel(used));
    }

    /** acceptedDriver(c) != null: the driver in force is the first entry or one tested on this GPU. */
    boolean driverAcceptable(Context c) {
        return acceptedDriver(c) != null;
    }

    /** acceptedDriver for `used` (AppFiles.effectiveDriver's value) and `label` (its installed driver's label, or null). */
    Driver accepted(String used, String label) {
        if (inForce(driver(), used, label)) return driver();
        for (Driver d : drivers) if (d.status == TESTED && inForce(d, used, label)) return d;
        return null;
    }

    /** The first of the table's entries `used` / `label` is, whatever its status, or null (device.txt). */
    Driver entryInForce(String used, String label) {
        for (Driver d : drivers) if (inForce(d, used, label)) return d;
        return null;
    }

    /** For device.txt: "JimVulkan mali-panvk r10 tested, an alternative (accepted)", or "none of the table's (not accepted)". */
    String inForceDescription(Context c) {
        final String used = AppFiles.effectiveDriver(c);
        final String label = usedLabel(used);
        final Driver e = entryInForce(used, label);
        if (e == null) return "none of the table's (not accepted)";
        return logName(e) + " " + STATUS_LOG[e.status] + (e == driver() ? ", the first" : ", an alternative")
                + (accepted(used, label) != null ? " (accepted)" : " (not accepted)");
    }

    /** Whether `d` is the driver in force: AUTO the bundled Turnip, SYSTEM the phone's, else an installed one it matches. */
    private static boolean inForce(Driver d, String used, String label) {
        switch (d.kind) {
            case Driver.AUTO:
                return AppFiles.DRIVER_BUNDLED.equals(used);
            case Driver.SYSTEM:
                return AppFiles.DRIVER_SYSTEM.equals(used);
            default:
                return label != null && d.matches(label);
        }
    }

    /** The label of the installed driver `used` names, or null (the bundled Turnip, the phone's, none, no file access). */
    private static String usedLabel(String used) {
        if (AppFiles.DRIVER_BUNDLED.equals(used) || AppFiles.DRIVER_SYSTEM.equals(used) || !AppFiles.hasFileAccess()) return null;
        final DriverManager.Installed i = DriverManager.find(used);
        return i != null ? i.label() : null;
    }

    /**
     * B4S, 2026-12-11 (table 3): the first download the table does not advise against (to try at least), or null: what a
     * device lost on the bundled Turnip and a Mali on its own driver offer as "Unduh ... (disarankan)" (LauncherActivity).
     * Not remotes().get(0) any more: on the Adreno 642L the only download is TurnipZ, not advised there, and on a Bifrost
     * Mali it is JimVulkan r10, not advised either (faux123 is imported).
     */
    DriverManager.Remote firstDownload() {
        for (Driver d : drivers) if (d.remote != null && d.status <= FALLBACK) return d.remote;
        return null;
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

    /**
     * The row for `gpu` (the GLES name, "Adreno (TM) 710", "Mali-G57 MC2") on a SoC the table does not know (as table 3); an
     * unknown or empty name gets "Otomatis". The launcher asks forThisPhone, which adds the phone's SoC.
     */
    static Recommendation forGpu(String gpu) {
        return forDevice(gpu, null);
    }

    /** B4S, 2026-12-11 (table 4): the row for this phone: its GPU name and its SoC (DeviceInfo.socModel). */
    static Recommendation forThisPhone(String gpu) {
        return forDevice(gpu, DeviceInfo.socModel());
    }

    /**
     * The row for `gpu` on the SoC `soc` (DeviceInfo.socModel's form, "MT6895Z_B/TCZA", "SM8450"; null or "" when
     * unknown). B4S, 2026-12-11 (table 4): the SoC only matters where a driver fails on some chips of one GPU name, so far
     * malisx2 on the Mali-G610 / G710 of the Dimensity 8000/8100 and 9000 (DeviceInfo.oldMaliKernelSoc).
     */
    static Recommendation forDevice(String gpu, String soc) {
        final String g = gpu == null ? "" : gpu;
        final List<Driver> d = new ArrayList<>();
        final int adreno = DeviceInfo.adrenoModel(g);
        // --- Adreno -------------------------------------------------------------------------------------------------
        if (DeviceInfo.isAdreno(g) && adreno >= 800) {
            // M: Turnip Gen8 V37 on the 830 (Xiaomi 15 dada, vivo I2401): 13 sessions, 124 min (118 on 1.x, a 64-min Tinggi
            // session among them), 0 device lost, 0 stalls, battle 30 (p10 27) at a cap of 30, 54 (p10 46) at 60; 829 (vivo
            // I2508) 2 sessions 10 min clean, 30 (p10 30) at 30; 825 (POCO F7) 1 device lost in 3 sessions on 1.x (3.7 min,
            // Tinggi at 60), a 35.7-min session clean with B4S_NO_SPARSE=1.
            d.add(remote("Turnip Gen8 V37", gen8V37(g), "v37", TESTED, Lang.t(R.string.rec_note_gen8)));
            // M: Mainline v32, the "sync" zip, on the 830 (Xiaomi 15): 6 sessions 62 min clean, 0.1.3 builds only; the 829
            // (vivo I2508) lost the device after 0.7 min on 1.0 (the plain zip).
            d.add(remote(MAINLINE_V32_SYNC, mainlineV32(Lang.t(R.string.driver_rec_try, g), true), V32_MATCH, TRY,
                    Lang.t(R.string.rec_note_mainline_8xx)));
            // M: the system driver on the 830 (Xiaomi 2510DPC44G, 1.1.0): device lost at 7.7 min after 2 stalls; the same
            // build imported as a package ("Qualcomm 840 adpkg") ran 40.6 min clean.
            d.add(system(TRY, Lang.t(R.string.rec_note_system_adreno8)));
            // TurnipZ: no 8xx log at all.
            if (DriverManager.turnipZKnows(adreno)) {
                d.add(remote("TurnipZ v0.5.0", turnipZ(Lang.t(R.string.driver_rec_try, g)), "turnipz", TRY, null));
            }
            // M: V39 lost the device on the 825 (0.1.3-dev47 at 37 min, dev48.1 at 2.1 min) and the 830 (1.0.1, 2.0 min), 6
            // stalls in 1.4 min on the 830 (1.1.0). The 829 ran it 3.0 min clean: its device lost (_STATUS) was Mainline v32.
            d.add(remote("Turnip Gen8 V39", gen8V39(), "v39", NOT_ADVISED, null));
            return new Recommendation(g, "adreno-8xx", d, null,
                    "M: V37 830 118 min 2 phones 0 lost, 829 10 min, 825 1/3 lost; v32 lost 829; V39 lost 825/830");
        }
        if (DeviceInfo.isAdreno(g) && adreno >= 600) {
            final boolean z = DriverManager.turnipZKnows(adreno);
            if (adreno == 642) {
                // B4S, 2026-12-11 (owner): out of the 650's row. M: realme GT Master (RMX3363, 642L, Snapdragon 778G): TurnipZ
                // lost the device in both its sessions within a minute (0.1.3-dev45, 1.0 and 0.8 min, with TU_DEBUG=nolrz /
                // B4S_FRAG_SUBGROUP=off in env); the bundled Turnip v4.8 (aef7195d4f, 0.1.3-dev47 on) ran 6 sessions, 44 min,
                // the long ones 13.2 and 15.7 min clean, but lost the device 2 of 6 times (12.8 min on dev47, 1.7 min on
                // 1.1.1-dev8), each at thermal status 3; the older bundled build (6384fd6037, dev41-45) lost it in 7 of 9.
                // No driver is clean there; the bundled one is the least bad.
                d.add(auto(TRY, Lang.t(R.string.rec_note_auto_642)));
                if (z) {
                    d.add(remote("TurnipZ v0.5.0", turnipZ(Lang.t(R.string.driver_rec_not_advised, g)), "turnipz", NOT_ADVISED,
                            Lang.t(R.string.rec_note_turnipz_642)));
                }
                return new Recommendation(g, "adreno-642l", d, Lang.t(R.string.rec_warn_hot_642),
                        "M: GT Master bundled v4.8 44 min, 2/6 device lost hot; TurnipZ 2/2 lost <1 min");
            }
            final DriverManager.Remote zr = z ? turnipZ(Lang.t(adreno == 650 || adreno < 620 ? R.string.driver_rec_tested
                    : R.string.driver_rec_try, g)) : null;
            // M: POCO F4 (munch) and Xiaomi Pad 6 (pipa) (650) TurnipZ 12 sessions, 149 min (41 on 1.x), 0 device lost,
            // sessions up to 44 min, battle 29 (p10 23) on 0.1.x Kualitas; the bundled Turnip lost the device 3 times (+ 2
            // GPU-library asserts) on 0.1.3-dev38..40 and once in 39 min on 1.1.0-lite (4.1 min, cap 60).
            // M: OPPO CPH2631 (610) TurnipZ 39 min on 1.1.1-dev7..11, 30 fps (p10 23), battle 30 (p10 25), against the bundled
            // Turnip's 18 min at 27 (p10 19); POCO X3 NFC (618) TurnipZ 51 min on 1.x, 0 device lost (20 fps while the big
            // cores sit at 1209 MHz; 24 on 0.1.3-dev46..49). Table 2's "Redmi Note X3 NFC (640) 55 min" was this POCO X3 NFC
            // (618), 4.7 + 6.5 min on dev49 (_STATUS's durations are 5x too long).
            if (zr != null && (adreno == 650 || adreno < 620)) {
                d.add(remote("TurnipZ v0.5.0", zr, "turnipz", TESTED,
                        Lang.t(adreno < 620 ? R.string.rec_note_turnipz_6xx : R.string.rec_note_turnipz_650)));
                if (adreno == 618) {
                    // M: POCO X3 NFC (618) Mainline v32, the plain zip: 5 clean sessions, 63 min, 27 fps (p10 21) on
                    // 0.1.3-dev34..40, no 1.x session; its 11 device losts were all on 0.1.3-dev30..32 (the shader hang the
                    // getfiberid fix cured; the bundled Turnip lost the device there too).
                    d.add(remote(MAINLINE_V32, mainlineV32(Lang.t(R.string.driver_rec_tested, g), false), V32_MATCH, TESTED,
                            Lang.t(R.string.rec_note_mainline_618)));
                }
                d.add(auto(FALLBACK, Lang.t(R.string.rec_note_auto_turnip)));
                return new Recommendation(g, adreno < 620 ? "adreno-610-619" : "adreno-650", d, null, adreno < 620
                        ? "M: CPH2631 TurnipZ 39 min 30, X3 NFC TurnipZ 51 min 0 lost" : "M: F4 + Pad 6 TurnipZ 149 min 0 lost; bundled lost 4x");
            }
            if (adreno >= 730 && adreno < 740) {
                // B4S, 2026-12-11 (owner): Mainline v32 first. M: POCO F4 GT (ingres, 730) Mainline v32, the "sync" zip (Mesa
                // 9c7e022677): 15 sessions, 114 min (37 on 1.x: 1.0.2, 1.1.0, 1.1.1-dev8), 0 device lost in the logs (one
                // probable: a 0.3-min 0.1.3-dev36 session ending with exit 23), battle 29 (p10 19) at Kualitas + shadows, cap
                // 30, with the big cores throttled to 806-1056 MHz. No 730 or 735 log on the bundled Turnip or TurnipZ (table
                // 2's "F4 GT 76 min" on the bundled Turnip was a 15.2-min session on Mainline v32).
                // POCO F6 (735): one 2.2-min Turnip Gen8 V39 session (1.0) only, so every entry is to try there (I).
                final boolean t730 = adreno == 730;
                d.add(remote(MAINLINE_V32_SYNC, mainlineV32(Lang.t(t730 ? R.string.driver_rec_tested : R.string.driver_rec_try, g), true),
                        V32_MATCH, t730 ? TESTED : TRY, Lang.t(R.string.rec_note_mainline_730)));
                d.add(auto(TRY, Lang.t(R.string.rec_note_auto_turnip)));
                if (zr != null) d.add(remote("TurnipZ v0.5.0", zr, "turnipz", TRY, null));
                return new Recommendation(g, "adreno-730-739", d, Lang.t(R.string.rec_warn_hot),
                        t730 ? "M: F4 GT Mainline v32 sync 114 min (37 on 1.x) battle 29; no bundled log" : "I");
            }
            // M: 710: Redmi Note 13 Pro 5G (SM7435) 61 min on 1.x (a 51-min session at 30, p10 30), 262 in all, vivo I2219
            // (SM6450) 53 min on 1.0 (Kualitas + shadows 22, Ringan 29), 0 device lost; TurnipZ on the Poco X6 dev phone
            // 1.1.1-dev10..14 37 min, battle 30 (p10 26). 720: vivo I2218 one 6.9-min 1.1.0 session at 30 (p10 30); its
            // Qualcomm driver (512.676) stopped at start once.
            d.add(auto(TESTED, Lang.t(R.string.rec_note_auto_turnip)));
            if (zr != null) d.add(remote("TurnipZ v0.5.0", zr, "turnipz", TRY, null));
            final String family = adreno < 630 ? "adreno-620-629" : adreno < 730 ? "adreno-630-729" : "adreno-740-799";
            return new Recommendation(g, family, d, null,
                    adreno >= 630 && adreno < 730 ? "M: RN13 Pro 61 min, I2219 53 min, X6 TurnipZ 37 min; 720 I2218 7 min" : "I");
        }
        if (DeviceInfo.isAdreno(g)) { // an Adreno below the 600: no Vulkan 1.3 driver (DeviceInfo.gpuProblem)
            d.add(system(CANNOT, Lang.t(R.string.device_gpu_too_old, g)));
            return new Recommendation(g, "adreno-old", d, Lang.t(R.string.device_gpu_too_old, g), "I");
        }
        // --- Xclipse ------------------------------------------------------------------------------------------------
        if (DeviceInfo.isXclipse(g)) {
            // M: Galaxy S26 (960) radv-xclipse v1.9.0: 14 sessions, 110 min on 1.0..1.1.1-dev13 (the longest 31 min; table 2's
            // "77 min" was a 15.4-min session), 0 device
            // lost, 0 stalls, battle 60 (p10 30) at Tinggi + shadows, cap 60 (the p10 is 1.0's slow stretches; 1.1.1-dev8
            // battle 60, p10 45-59). Galaxy A56 (540) on Samsung's driver (1.0): no BC formats, dark; Mainline Turnip v32
            // found no device there; radv never tried on it.
            final boolean tested = DeviceInfo.xclipseModel(g) >= 950;
            d.add(remote("radv-xclipse v1.9.0", radvXclipse(), "xclipse", tested ? TESTED : TRY, Lang.t(R.string.rec_note_xclipse)));
            d.add(system(NOT_ADVISED, Lang.t(R.string.rec_note_system_xclipse)));
            return new Recommendation(g, tested ? "xclipse-950+" : "xclipse", d, tested ? null : Lang.t(R.string.rec_warn_xclipse),
                    tested ? "M: S26 radv 14 sessions 110 min, battle 60 (p10 30) at 60" : "M: A56 system driver bad; radv I");
        }
        // --- Mali ---------------------------------------------------------------------------------------------------
        if (DeviceInfo.isMali(g)) { // as DriverManager.recommended was: a name with "Mali" (an "Immortalis-..." alone: Otomatis)
            final int model = DeviceInfo.maliModel(g);
            final String noSystem = Lang.t(R.string.rec_note_system_mali);
            if (DeviceInfo.bifrostMali(g)) {
                // M: faux123 on the Galaxy S10+ (Exynos 9820, G76 MP12) and realme 6 (RMX2001, Helio G90T, G76 MC4): 21
                // sessions, 136 min, 0 device lost, battle 3 (p10 2) on 1.x, 4 (p10 3) on 0.1.x; on the Redmi lake / realme
                // RMX3710 (G52 MC2) 6 fps (p10 2) at Ultra Ringan on 1.x, 54 GPU stalls an hour (most recover). JimVulkan r10:
                // killed by Android for low memory in 8 of 11 S10+ sessions (0.1.3-dev36..45, RSS ~4.2 GB) and in the one G52
                // session (lake, 1.1.1-dev14-lite, 2.4 min, PSS 2.4 GB). soulexit lost the device 4 of 4 times on the RMX3710;
                // malisx2 is Vulkan 1.1 here (no instance); Mesa PanVK 26.3.1 and the system driver cannot start.
                d.add(remote(FAUX, faux123(why(TESTED, g)), "faux123", TESTED, Lang.t(R.string.rec_note_faux_bifrost)));
                d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_not_advised, g)), "devel-r10", NOT_ADVISED,
                        Lang.t(R.string.rec_note_jim_bifrost)));
                d.add(new Driver(Driver.IMPORT, "malisx2", null, "malisx2", CANNOT, Lang.t(R.string.rec_note_malisx2_v7)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, "mali-bifrost", d, Lang.t(R.string.rec_warn_bifrost),
                        "M: S10+/realme 6 (G76) 3-4 fps, G52 MC2 6 fps; r10 low-memory kills 9/12");
            }
            if (model == 925) {
                // M: Xiaomi dash (Dimensity 9500) PanVK G925 v0.0.3: 5 sessions, 141 min (64 on 1.x), 0 device lost, 0 stalls;
                // 62.8 min at Kualitas + shadows 30 (p10 29) on 1.0.2, 73.7 min at a cap of 60 31 (p10 29) on 0.1.3-dev47,
                // ended normally. JimVulkan r10 lost the device after 6 s once (dev47, kbase fault; _STATUS put it on the
                // G925 session of that zip) and ran 0.9 + 2.5 min on 1.0; the system driver: SIGSEGV at the first frame 2/2.
                d.add(remote("PanVK G925 v0.003", g925(g), "g925", TESTED, Lang.t(R.string.rec_note_g925)));
                d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_not_advised, g)), "devel-r10", NOT_ADVISED,
                        Lang.t(R.string.rec_note_jim_g925)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, "mali-g925", d, null, "M: dash G925 v0.0.3 141 min 30 fps, 0 lost; r10 device lost in 6 s");
            }
            final boolean v9 = model == 57 || model == 68 || model == 77 || model == 78;
            final boolean v10 = model == 310 || model == 510 || model == 610 || model == 710;
            final boolean v11 = model == 615 || model == 715;
            final boolean v12 = model == 620 || model == 720;
            if ((v9 || v10 || v11 || v12) && DeviceInfo.oldMaliKernelSoc(soc)) {
                // B4S, 2026-12-11 (owner, table 4): malisx2 cannot start on the Dimensity 8000/8100 (MT6895, Mali-G610 MC6)
                // and 9000/9000+ (MT6983, Mali-G710 MC10): their Mali kernel driver (kbase) is too old for it. M: Xiaomi 12T
                // (22071212AG plato, MT6895Z_B/TCZA, Android 15, 1.1.0): malisx2 0.6.2 and 0.7.0 both stop at start
                // ("CreateDevice: Failed to create device: ErrorOutOfDeviceMemory": the r44p1 driver loads and lists the
                // GPU, vkCreateDevice fails; 2.2 of 7.8 GB RAM free, so not memory), JimVulkan r10 too ("CreateDevice: Failed to
                // create device: ErrorInitializationFailed", then "Instance: Assertion Failed": 2 of 2, as on the GT 20 Pro). Upstream bmdhacks/malisx2 issues:
                // #111 (G610, Dimensity 8100, UK 1.18: "MEM_ALLOC_EX failed: Inappropriate ioctl for device"), #106 (G610
                // MC6, Dimensity 8100, POCO X4 GT: reported incompatible), #92 (G710 MC10, Dimensity 9000, OnePlus Ace 2V:
                // vkCreateDevice VK_ERROR_OUT_OF_DEVICE_MEMORY). The Dimensity 8200/8300 (MT6896/MT6897) are not caught:
                // the GT 20 Pro (MT6896) ran malisx2 73 min. faux123 v1.1.9 first, to try: 194 min on the GT 20 Pro's G610
                // (Dimensity 8200) only, but faux123 names the Dimensity 8100 G610 (GameForce Ace) as a target device.
                d.add(remote(FAUX, faux123(why(TRY, g)), "faux123", TRY, Lang.t(R.string.rec_note_faux_old_kbase)));
                if (model == 610) {
                    d.add(new Driver(Driver.IMPORT, MALISX2, null, "malisx2", CANNOT, Lang.t(R.string.rec_note_malisx2_old_kbase)));
                    d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_not_advised, g)), "devel-r10", NOT_ADVISED,
                            Lang.t(R.string.rec_note_jim_g610)));
                } else { // the G710 of the Dimensity 9000: r10 as on the other v10-v12 (no log there)
                    d.add(remote(JIM, jim(why(TRY, g)), "devel-r10", TRY, Lang.t(R.string.rec_note_jim_surface)));
                    d.add(new Driver(Driver.IMPORT, MALISX2, null, "malisx2", CANNOT, Lang.t(R.string.rec_note_malisx2_old_kbase)));
                }
                d.add(system(CANNOT, noSystem));
                final boolean d8100 = DeviceInfo.dimensity8100(soc);
                return new Recommendation(g, (v9 ? "mali-v9" : v10 ? "mali-v10" : v11 ? "mali-v11" : "mali-v12") + (d8100 ? "-d8100" : "-d9000"),
                        d, null, d8100 ? "M: Xiaomi 12T (MT6895) malisx2 0.6.2/0.7.0 ErrorOutOfDeviceMemory, r10 no device 2/2; malisx2 #111 #106"
                                : "I: malisx2 #92 (Dimensity 9000, ErrorOutOfDeviceMemory)");
            }
            if (v9 || v10 || v11 || v12) {
                // B4S, 2026-12-11 (owner): malisx2 0.7.0 first on every Mali v9-v12 (before: on the G57-G78 only, after r10 on
                // the G6xx/G7xx). Tested on the G57, G68 and G610; to try on the others, so the home card does not ask a
                // player already on another driver to switch there (HomePage: a tested first choice only), while a new
                // player gets malisx2. The drivers the logs back stay after it with their status.
                // G310/G510 are v10 too: they reach this row since table 3 (before, the `model >= 600` test sent them to
                // mali-other, faux123 by import). Table 4: not on the Dimensity 8000/8100/9000 (the row above).
                final boolean mc6 = model == 615 && DeviceInfo.maliCores(g) >= 6; // Dimensity 8300 ("Mali-G615 MC6")
                final int sx2 = model == 57 || model == 68 || model == 610 ? TESTED : TRY;
                final int sx2Note = v9 ? R.string.rec_note_malisx2_v9 : model == 610 ? R.string.rec_note_malisx2_g610
                        : mc6 ? R.string.rec_note_malisx2_g615 : model == 720 ? R.string.rec_note_malisx2_g720 : R.string.rec_note_malisx2_try;
                d.add(remote(MALISX2, malisx2(Lang.t(sx2 == TESTED ? R.string.driver_rec_tested : R.string.driver_rec_try, g)), "malisx2",
                        sx2, Lang.t(sx2Note)));
                if (v9) {
                    // M: G57: in one 1.1.1-dev8 zip of the Infinix X6853 malisx2 battle 22 (p10 14) against faux123's 9 (p10
                    // 6), both with nDraw mesh on; the X6882's PGO build with shadows 24 (p10 19) against faux123's 13-14
                    // without; malisx2 2 phones, 22 min, 0 device lost. faux123: 7 phones (Infinix X6837/X6853/X6881/X6882,
                    // itel S666LN/P661N, realme RMX3999), 371 min (155 on 1.x), battle 14 (p10 9), 0 device lost. The
                    // system driver is Vulkan 1.1 there (4 of 4 no instance). G68: OPPO CPH2603 malisx2 0.7.0 11 min, 28
                    // (p10 17); Infinix X6815D 0.6.2 7 min, 30 (p10 29); faux123 10 (p10 7) on 3 phones, 62 min. G77
                    // (Infinix X6739): two 12-s sessions on a corrupt .pkg only; G78: no log (I).
                    d.add(remote(FAUX, faux123(why(FALLBACK, g)), "faux123", FALLBACK, Lang.t(R.string.rec_note_faux_import)));
                    d.add(system(CANNOT, noSystem));
                    return new Recommendation(g, "mali-v9", d, null, sx2 == TESTED
                            ? "M: G57 X6853 malisx2 battle 22 vs faux123 9, 7 phones faux123 371 min; G68 CPH2603 28, X6815D 30" : "I");
                }
                if (model == 610) {
                    // M: Infinix GT 20 Pro (X6871, Dimensity 8200, G610 MC6) malisx2 0.7.0 on 1.1.1-dev14: a 72.7-min session,
                    // 53 min of battle at 51 fps (p10 41), 10.45 us/draw, Ringan without shadows, cap 60, normal exit, no
                    // device lost (as good as faux123 and cooler, the tester says); on 1.1.1-dev1 29.9 min, battle 39 (p10
                    // 26) against faux123's 43 in the same zip (its first run, pipeline cache included). faux123: 11
                    // sessions, 194 min (100 on 1.x), 0 device lost, battle 47 (p10 30) at a cap of 60 (Ringan). JimVulkan
                    // r10 could not create the device (ErrorInitializationFailed, 2 of 2, 0.1.3-dev38; never retried).
                    d.add(remote(FAUX, faux123(why(TESTED, g)), "faux123", TESTED, Lang.t(R.string.rec_note_faux_g610)));
                    d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_not_advised, g)), "devel-r10", NOT_ADVISED,
                            Lang.t(R.string.rec_note_jim_g610)));
                    d.add(system(CANNOT, noSystem));
                    return new Recommendation(g, "mali-v10", d, null,
                            "M: GT 20 Pro malisx2 dev14 73 min, battle 51 p10 41 at 60; faux123 194 min 47 at 60; r10 no device 2 of 2");
                }
                // M: G615 MC2 (Dimensity 7300 / MT6878, Infinix X6876) JimVulkan r10: 17 sessions, 133 min on
                // 0.1.3-dev36..48.1, battle 30 (p10 23) at Super Ringan, sessions of 24-42 min after dev41; its 7 device
                // losts all on dev36-41 in the first 1.5 min; no 1.x session; malisx2 never tried on an MC2.
                // M: G615 MC6 (Dimensity 8300 / MT6897): Xiaomi duchamp malisx2 0.7.0 on 1.1.0 17.2 min clean, 29 (p10 22) at
                // Ringan, cap 30; Infinix X6873 r10 on 1.0 lost the device in 2 of 3 sessions (9.3 min; 19.4 min kbase 0x88 at
                // a 720p surface), before 1.1.0's kbase import fix. On 1.1.0 (2026-12-11, kbase import on) the X6873 r10 ran
                // 10.1 + 17.8 min, battle 49 (p10 30) and 46 (p10 40) at Ringan, cap 60, 0 device lost (the second ended by
                // lmkd, low memory): tested.
                // M: G720 (POCO X7 Pro and Infinix X6891: MC7; Xiaomi klee: MC8) r10: 26 sessions, 298 min (171 on 1.x),
                // battle 30 (p10 25) at 30 (Seimbang + shadows), 41 (p10 30) at 60 on the MC8; 2 kbase 0x88 device losts on
                // the X7 Pro on 1.1 build 108 (a screen-size surface), 0 in 4 sessions on 1.1.0+. malisx2: one 6.3-min 1.1.0
                // session on the X7 Pro, 30 (p10 25). The system driver (r49p1): SIGSEGV in libGLES_mali at the first frame,
                // 5 of 5 on the three phones. G310/G510/G710/G715/G620: no log (I).
                final int jimStatus = model == 720 || model == 615 ? TESTED : TRY;
                d.add(remote(JIM, jim(Lang.t(jimStatus == TESTED ? R.string.driver_rec_tested : R.string.driver_rec_try, g)), "devel-r10",
                        jimStatus, Lang.t(mc6 ? R.string.rec_note_jim_g615_mc6 : R.string.rec_note_jim_surface)));
                if (model == 615) d.add(remote(FAUX, faux123(why(FALLBACK, g)), "faux123", FALLBACK, Lang.t(R.string.rec_note_faux_import)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, v12 ? "mali-v12" : v11 ? (mc6 ? "mali-v11-mc6" : "mali-v11") : "mali-v10", d, null,
                        model == 720 ? "M: G720 malisx2 one 6-min session; r10 298 min 3 phones, 0 lost on 1.1.0+"
                                : mc6 ? "M: D8300 malisx2 17 min 29 (p10 22); r10 1.1.0 28 min battle 46-49 at 60, 0 lost (1.0: 2/3 lost)"
                                : model == 615 ? "M: D7300 r10 133 min on 0.1.3, battle 30 (p10 23); malisx2 I" : "I");
            }
            if (model >= 600) { // a newer Mali that is not v9-v12 (malisx2 does not know it) and not the G925
                d.add(remote(JIM, jim(Lang.t(R.string.driver_rec_try, g)), "devel-r10", TRY, Lang.t(R.string.rec_note_jim_surface)));
                d.add(system(CANNOT, noSystem));
                return new Recommendation(g, "mali-6xx+", d, null, "I");
            }
            // An older Valhall without a tested driver (G71/G72 are Bifrost above): faux123, as before (a download since table 4).
            d.add(remote(FAUX, faux123(why(TRY, g)), "faux123", TRY, Lang.t(R.string.rec_note_faux_import)));
            d.add(system(CANNOT, noSystem));
            return new Recommendation(g, "mali-other", d, Lang.t(R.string.rec_warn_unknown), "I");
        }
        // --- PowerVR and the rest -----------------------------------------------------------------------------------
        if (g.toLowerCase(Locale.ROOT).contains("powervr")) {
            // M: Xiaomi citrine (BXM-8-256, MT6855): 8 sessions, none on a full dump of the game:
            // 7 on the system driver, 166 min on 1.1.0..1.1.1-dev14 (an 84.5-min PGO session among them), 8-22 fps (Kentang
            // 22, p10 10; Super Ringan + shadows 12, p10 6), 25 GPU stalls (~9 an hour, up to 18 s), 2 ANRs during stalls;
            // faux123 (a Mali driver) could not create the instance.
            d.add(system(TRY, Lang.t(R.string.rec_note_powervr)));
            return new Recommendation(g, "powervr", d, Lang.t(R.string.rec_warn_powervr),
                    "M: citrine 7 sessions 166 min, not a full dump, 8-22 fps, ~9 stalls/h");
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

    private static final String JIM = "JimVulkan mali-panvk r10", MALISX2 = "malisx2 0.7.0", MAINLINE_V32 = "Mainline Turnip v32",
            MAINLINE_V32_SYNC = "Mainline Turnip v32 sync", FAUX = "PanVK faux123 v1.1.9";
    /**
     * Found in an installed v32's label by its zip's name, either zip of the release (B4S, 2026-12-11, table 3: the F4 GT
     * and the Xiaomi 15 ran "mainline-turnip-sync-V32.zip", which the old "mainline-turnip-v32" did not find, so
     * driverInUse said they were not on the recommended driver).
     */
    private static final String V32_MATCH = "mainline-turnip-v32|mainline-turnip-sync-v32";

    private static Driver remote(String name, DriverManager.Remote r, String match, int status, String note) {
        return new Driver(Driver.REMOTE, name, r, match, status, note);
    }

    private static Driver auto(int status, String note) {
        return new Driver(Driver.AUTO, Lang.t(R.string.rec_driver_auto), null, null, status, note);
    }

    private static Driver system(int status, String note) {
        return new Driver(Driver.SYSTEM, Lang.t(R.string.home_driver_system), null, null, status, note);
    }

    /** A download's "why" for its status on this GPU: tested on / not advised on / worth trying on `gpu`. */
    private static String why(int status, String gpu) {
        return Lang.t(status == TESTED ? R.string.driver_rec_tested : status == NOT_ADVISED ? R.string.driver_rec_not_advised
                : R.string.driver_rec_try, gpu);
    }

    // The downloads (moved from DriverManager.recommended, unchanged; malisx2 added 2026-12-10, faux123 2026-12-11).

    /**
     * B4S, 2026-12-11 (table 4): PanVK faux123 v1.1.9 (Mesa 26.3.0-devel PanVK on mali_kbase for the Mali-G57, G77, G610
     * and G710; the testers' imports ran it on the G52, G57, G68, G76 and G610), until now import-only. faux123 publishes
     * the same file (sha256 b611ea3217b28b8e965cd6ecfc622f0fef59f00c19ea1b417092e13c23038630, 6729379 bytes; meta.json
     * "PanVK faux123 v1.1.9", libvulkan_panfrost.so, minApi 29) in four repos, tag v1.1.9, 2026-11-26:
     * panvk-faux123-driver-ace (GameForce Ace: Mali-G610, Dimensity 8100), -rg556 (G57), -rp4pro (G77), -pixel7 (G710);
     * the table downloads the -ace one for every row. Its installed label holds "faux123" like the players' imports.
     */
    private static DriverManager.Remote faux123(String why) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_faux, why), "faux123-v1.1.9", "panvk_faux123_v1.1.9.adpkg.zip",
                "https://github.com/faux123/panvk-faux123-driver-ace/releases/download/v1.1.9/panvk_faux123_v1.1.9.adpkg.zip",
                "2026-11-26", 6729379, false);
    }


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
     * B4S, 2026-12-11 (owner): Mainline Turnip v32 (whitebelyash/AdrenoToolsDrivers tu_v32, Mesa 26.3-devel 9c7e022677),
     * in the rows whose testers ran it (Adreno 618, 730-739, 8xx). "Unduh driver" no longer lists every release of that
     * repo (SettingsPage.showDownloads: this table only). The tag is the release's own, so source.txt reads "unduhan
     * tu_v32" as a download from that list did. Table 3: the release has two zips of the same Mesa commit, and each row
     * downloads the one its testers ran: the plain zip on the 618 (POCO X3 NFC), the "sync" zip (`sync`) on the 730-739
     * and 8xx (POCO F4 GT, Xiaomi 15).
     */
    private static DriverManager.Remote mainlineV32(String why, boolean sync) {
        final String file = sync ? "mainline-turnip-sync-V32.zip" : "mainline-turnip-V32.zip";
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_mainline_v32, why), "tu_v32", file,
                "https://github.com/whitebelyash/AdrenoToolsDrivers/releases/download/tu_v32/" + file,
                "2026-09-19", sync ? 2643854 : 2640415, false);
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

    /** B4S, 2026-12-11 (table 3): `why` is the row's status for it (tested / to try / not advised on this GPU), as for malisx2. */
    private static DriverManager.Remote jim(String why) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_jim, why), "jimvulkan-r10", "mali-panvk-27.0.0-devel-r10.zip",
                "https://github.com/JimVulkan/mali-panvk/releases/download/v1.6.0/mali-panvk-27.0.0-devel-r10.zip", "2026-11-04", 0, false);
    }

    /** malisx2 0.7.0 (bmdhacks/malisx2, docs/research/lowend-2026-12-10.md): Mali v9-v12, Vulkan 1.3. */
    private static DriverManager.Remote malisx2(String why) {
        return new DriverManager.Remote(Lang.t(R.string.driver_rec_malisx2, why), "malisx2-v0.7.0", "malisx2-0.7.0-7ff78affed.zip",
                "https://github.com/bmdhacks/malisx2/releases/download/v0.7.0/malisx2-0.7.0-7ff78affed.zip", "2026-12-09", 0, false);
    }
}
