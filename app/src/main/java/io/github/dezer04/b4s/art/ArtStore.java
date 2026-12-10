package io.github.dezer04.b4s.art;

import android.content.ComponentCallbacks2;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.util.Log;
import android.util.LruCache;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Random;

import io.github.dezer04.b4s.BuildConfig;

/**
 * B4S, 2026-12-10 (agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md §10.4-10.5): the launcher's pictures from
 * the game, by slot. {@link #get} gives a slot's picture or null, and null means the screen draws its own fallback: no
 * layout may depend on a picture being there. The pictures are Capcom's: neither the APK nor the repository carries any.
 * ArtExtractor decodes them on the phone from the player's own files into app-private storage only (files/art, with
 * files/art/manifest.json), never to /sdcard and never into Kirim Log; {@link #delete} removes them with the game source.
 * This takes over from GameArt (B4S, 2026-12-09): the copies it kept next to the index (files/pkg/pic1.png, icon0.png, and
 * now pic0.png, LauncherActivity.checkPicked) and the read mode's small files (files/pkg/app0/sce_sys) still give the hero,
 * the title background and the icon until the art is made.
 * <p>
 * The manifest holds the extractor's version, the edition, the game source's signature (GameArt.signature: the chosen
 * base/update packages and the mode, or the game folder and its files' sizes), the files made, the slots that could not
 * be made (with why) and each slot's scrim. Another version, edition or source: the art is not used (and made again).
 * <p>
 * {@link #get} may decode a WebP file (5-30 ms): call it off the main thread where it matters. The bitmaps are shared and
 * cached (about 24 MB at most): never recycle one.
 */
public final class ArtStore {
    private static final String TAG = "B4S/art";

    // --- slots (§10.5) ---------------------------------------------------------------------------------

    /** Beranda's hero: the key art (pic1.png), 1280x720. Text only on the scrim below 76 % of its height ({@link #scrim}). */
    public static final String SLOT_HERO = "hero";
    /** The logo: our composition of title_000 (戦国BASARA4) and title_005 (SUMERAGI, 皇), alpha, at most 900 px wide; no shadow baked in. */
    public static final String SLOT_LOGO = "logo";
    /** The cover (icon0.png), 256x256: app tile, Tentang. */
    public static final String SLOT_ICON = "icon";
    /** The title background (pic0.png), 1280x720: the wizard's step 5. Text on its left 60 %. */
    public static final String SLOT_TITLE_BG = "title_bg";
    /** A warlord's full-body art (alpha, at most 720 px), chosen at random once per launcher start: wizard step 6. Not in B4S Lite. */
    public static final String SLOT_FEATURED = "featured";
    /** The menu movie cs-bg (Ashikaga Yoshiteru on the throne), one frame, 1280x720: Pengaturan's header band. Not in B4S Lite. */
    public static final String SLOT_BAND_SETTINGS = "band_settings";
    /** The menu movie fr-bg (clan crests), one frame, 1280x720: Driver GPU's header band and the gamepad focus rail. Not in B4S Lite. */
    public static final String SLOT_BAND_DRIVER = "band_driver";
    /** The title screen's wheel as a white mask with alpha (tint it): Tentang, loading. Optional, not made yet (ArtExtractor.ORNAMENT). */
    public static final String SLOT_ORNAMENT = "ornament";
    /** A warlord's face, 256x128 (the portrait's colour half): {@link #face}(id), id one of {@link #ROSTER}. */
    public static final String FACE_PREFIX = "face_";

    /** The slot of a warlord's face. */
    public static String face(String id) {
        return FACE_PREFIX + id;
    }

    /**
     * The 40 warlords (their numbers in the game's files), in the roster strip's order: the cover's two first, the new
     * warlords early. Decoration only (the owner's decision, 2026-12-10).
     */
    public static final List<String> ROSTER = Collections.unmodifiableList(Arrays.asList(
            "038", "000", "001", "039", "015", "041", "002", "003", "037", "034", "021", "007",
            "004", "005", "006", "008", "009", "010", "011", "012", "013", "014", "016", "017",
            "018", "019", "020", "022", "023", "024", "025", "027", "028", "029", "030", "031",
            "032", "033", "035", "036"));
    /** Sumeragi's new warlords (tagged BARU): Ashikaga Yoshiteru, Kyogoku Maria, Sen no Rikyu. */
    public static final List<String> NEW_WARLORDS = Collections.unmodifiableList(Arrays.asList("038", "039", "041"));

    /** Every slot but the faces, in the order they are made. */
    public static final List<String> SLOTS = Collections.unmodifiableList(Arrays.asList(SLOT_HERO, SLOT_LOGO, SLOT_TITLE_BG, SLOT_ICON,
            SLOT_FEATURED, SLOT_BAND_SETTINGS, SLOT_BAND_DRIVER, SLOT_ORNAMENT));

    /** B4S Lite makes no full-body art and no movie frames (the owner's decision, 2026-12-10). */
    public static boolean inEdition(String slot) {
        if (!BuildConfig.LITE) return true;
        return !SLOT_FEATURED.equals(slot) && !SLOT_BAND_SETTINGS.equals(slot) && !SLOT_BAND_DRIVER.equals(slot)
                && !SLOT_ORNAMENT.equals(slot);
    }

    // --- readability (§10.5) ------------------------------------------------------------------------------

    /** The colour the scrims are made of (the page) and the text the contrast is measured for (the launcher's light text). */
    public static final int SCRIM_COLOR = 0xFF0C0A0B, SCRIM_TEXT = 0xFFF3EBDC; // B4S, 2026-12-10 (dev14): Ui.BG, Ui.TEXT (direction B)
    /** The contrast every text on art reaches. */
    public static final double SCRIM_RATIO = 4.5;

    /**
     * The least alpha (0..1) of a {@link #SCRIM_COLOR} scrim under the slot's text so that {@link #SCRIM_TEXT} reads at
     * 4.5:1, measured on this player's art when it was made; without art, the design value. Never below the design
     * value: hero 0.78 (its text area is the lower quarter), title_bg, featured and the bands 0.60 (their text area is
     * the left 60 %); 0 for slots without text (logo, faces, icon, ornament). Use it as the scrim's alpha where the text sits.
     */
    public static float scrim(Context c, String slot) {
        final float design = designScrim(slot);
        final Manifest m = valid(c);
        if (m == null || slot == null) return design;
        final Float f = m.scrim.get(slot);
        return f != null ? Math.max(design, f) : design;
    }

    static float designScrim(String slot) {
        if (SLOT_HERO.equals(slot)) return 0.78f;
        if (SLOT_TITLE_BG.equals(slot) || SLOT_FEATURED.equals(slot) || SLOT_BAND_SETTINGS.equals(slot) || SLOT_BAND_DRIVER.equals(slot)) {
            return 0.60f;
        }
        return 0f;
    }

    /** The text area of a slot with text, as fractions of the picture: x0, y0, x1, y1; null for the others. */
    static float[] textArea(String slot) {
        if (SLOT_HERO.equals(slot)) return new float[] {0f, 0.76f, 1f, 1f};
        if (SLOT_TITLE_BG.equals(slot) || SLOT_BAND_SETTINGS.equals(slot) || SLOT_BAND_DRIVER.equals(slot)) {
            return new float[] {0f, 0f, 0.6f, 1f};
        }
        return null;
    }

    // --- the switch "Gambar dari game" --------------------------------------------------------------------

    /** The preference (the launcher's "b4s" file) of the "Gambar dari game" switch; on by default. */
    public static final String KEY_ENABLED = "art_from_game";
    private static final String PREFS = "b4s";

    /** "Gambar dari game": on by default. Off: nothing is extracted, {@link #get} gives null everywhere. */
    public static boolean enabled(Context c) {
        return c != null && prefs(c).getBoolean(KEY_ENABLED, true);
    }

    /**
     * The switch. Off: the extraction stops and every picture is deleted (files/art and the copies next to the index).
     * On: the art is made in the background when the game is ready ({@link #listen} hears when it is there).
     */
    public static void setEnabled(Context c, boolean on) {
        prefs(c).edit().putBoolean(KEY_ENABLED, on).apply();
        if (!on) {
            delete(c);
        } else {
            ArtExtractor.lazy(c.getApplicationContext(), true);
        }
        changed();
    }

    private static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    // --- pictures ---------------------------------------------------------------------------------------

    /** The slot's picture, or null (the screen's fallback): switched off, not made (yet), made for another source. */
    public static Bitmap get(Context c, String slot) {
        if (c == null || slot == null || !enabled(c)) return null;
        final File f = file(c, slot);
        if (f == null) return null;
        final String key = f.getPath() + '@' + f.lastModified() + '@' + f.length();
        synchronized (CACHE) {
            final Bitmap b = CACHE.get(key);
            if (b != null && !b.isRecycled()) return b;
        }
        final Bitmap b = decode(f, f.getName().endsWith(".png") ? (SLOT_ICON.equals(slot) ? 256 : 960) : 0);
        if (b != null) {
            synchronized (CACHE) {
                CACHE.put(key, b);
            }
        }
        return b;
    }

    /**
     * The file behind a slot (the manifest's when it is valid, else the copies next to the index while a game is chosen),
     * or null.
     */
    static File file(Context c, String slot) {
        final ArtExtractor.Game g = ArtExtractor.game();
        final String sig = g != null ? g.signature(c) : null;
        final Manifest read = read(c);
        final Manifest m = read != null && read.validFor(g != null ? sig : read.signature) ? read : null;
        final File dir = dir(c);
        if (m != null) {
            String rel = null;
            if (SLOT_FEATURED.equals(slot)) {
                final String id = featured(m);
                if (id != null) rel = "body/" + id + ".webp";
            } else {
                rel = m.made.get(slot);
            }
            if (rel != null && inEdition(slot)) {
                final File f = new File(dir, rel);
                if (f.isFile()) return f;
            }
        }
        final String name = SLOT_HERO.equals(slot) ? "pic1.png" : SLOT_TITLE_BG.equals(slot) ? "pic0.png" : SLOT_ICON.equals(slot)
                ? "icon0.png" : null;
        // No game chosen (forgotten): not even the read mode's small files, which stay until the next preparation.
        if (name == null || (g != null && sig == null)) return null;
        final File pkg = new File(c.getFilesDir(), "pkg");
        for (File f : new File[] {new File(pkg, name), new File(pkg, "app0/sce_sys/" + name)}) {
            if (f.isFile() && f.length() > 0 && f.length() <= (16L << 20)) return f;
        }
        return null;
    }

    /**
     * The warlord {@link #SLOT_FEATURED} shows in this launcher start (one of {@link #ROSTER}), or null. Chosen at random
     * among the full-body arts made so far; one more is made at each start (ArtExtractor.lazy) until all 40 are there.
     */
    public static String featuredWarlord(Context c) {
        if (c == null || !enabled(c) || !inEdition(SLOT_FEATURED)) return null;
        final Manifest m = valid(c);
        return m != null ? featured(m) : null;
    }

    private static String featuredId;
    private static final Random RANDOM = new Random();

    private static synchronized String featured(Manifest m) {
        if (m.bodies.isEmpty()) return null;
        if (featuredId == null || !m.bodies.contains(featuredId)) featuredId = m.bodies.get(RANDOM.nextInt(m.bodies.size()));
        return featuredId;
    }

    /** A PNG copy decoded no wider than about `width` (pic1.png is 1920 wide), or a WebP of files/art as it is. */
    static Bitmap decode(File f, int width) {
        try {
            final BitmapFactory.Options o = new BitmapFactory.Options();
            if (width > 0) {
                final BitmapFactory.Options bounds = new BitmapFactory.Options();
                bounds.inJustDecodeBounds = true;
                BitmapFactory.decodeFile(f.getPath(), bounds);
                if (bounds.outWidth <= 0) return null;
                o.inSampleSize = 1;
                while (bounds.outWidth / (o.inSampleSize * 2) >= width) o.inSampleSize *= 2;
            }
            return BitmapFactory.decodeFile(f.getPath(), o);
        } catch (OutOfMemoryError | RuntimeException e) {
            Log.w(TAG, "decode " + f + ": " + e);
            return null;
        }
    }

    /** ~24 MB of decoded pictures: Beranda's (hero, logo, 7 faces) and the bands stay while the launcher is shown. */
    private static final LruCache<String, Bitmap> CACHE = new LruCache<String, Bitmap>(24 << 20) {
        @Override
        protected int sizeOf(String key, Bitmap value) {
            return value.getAllocationByteCount();
        }
    };

    /** B4SApp: the cache let go when the launcher is hidden (the game starts) or memory runs low. */
    public static void onTrimMemory(int level) {
        if (level >= ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN || level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW
                || level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL) {
            synchronized (CACHE) {
                CACHE.evictAll();
            }
        }
    }

    // --- when the art changes -----------------------------------------------------------------------------

    private static volatile Runnable listener;

    /**
     * One listener (LauncherActivity; null to stop) told when pictures were made or deleted, on the thread that did it:
     * post to the main thread. {@link #stamp} tells whether anything changed since a screen last looked.
     */
    public static void listen(Runnable r) {
        listener = r;
    }

    static void changed() {
        final Runnable r = listener;
        if (r != null) {
            try {
                r.run();
            } catch (RuntimeException e) {
                Log.w(TAG, "listener: " + e);
            }
        }
    }

    /** Changes whenever the pictures may have: a key for a screen's "pictures loaded" state (as HomePage.artKey). */
    public static long stamp(Context c) {
        if (c == null) return 0;
        final File pkg = new File(c.getFilesDir(), "pkg");
        long s = generation * 31 + (enabled(c) ? 1 : 0);
        for (File f : new File[] {manifestFile(c), new File(pkg, "pic1.png"), new File(pkg, "pic0.png"), new File(pkg, "icon0.png")}) {
            s = s * 31 + f.lastModified();
        }
        return s;
    }

    // --- files ------------------------------------------------------------------------------------------

    /** files/art (app-private, not backed up: the manifest's allowBackup="false"). */
    public static File dir(Context c) {
        return new File(c.getFilesDir(), "art");
    }

    static File manifestFile(Context c) {
        return new File(dir(c), "manifest.json");
    }

    /** Guards every write in files/art and {@link #generation}. */
    static final Object LOCK = new Object();
    /** Raised by each delete: an extraction that started before writes nothing after it. */
    static volatile int generation;

    /**
     * Deletes every picture taken from the game: files/art and the copies next to the index (files/pkg/pic0.png,
     * pic1.png, icon0.png; the read mode's small files in files/pkg/app0 are the game's and stay). A running extraction
     * stops and writes nothing more. For Reset & Bersihkan, a forgotten game source, and the switch turned off.
     */
    public static void delete(Context c) {
        ArtExtractor.stop();
        synchronized (LOCK) {
            generation++;
            deleteTree(dir(c));
            final File pkg = new File(c.getFilesDir(), "pkg");
            for (String n : new String[] {"pic0.png", "pic1.png", "icon0.png"}) {
                final File f = new File(pkg, n);
                if (f.exists() && !f.delete()) Log.w(TAG, "cannot delete " + f);
            }
            cached = null;
        }
        synchronized (CACHE) {
            CACHE.evictAll();
        }
        ArtExtractor.wanted();
        changed();
    }

    /** files/art only (made again for another source, version or edition). */
    static void clearArt(Context c) {
        synchronized (LOCK) {
            deleteTree(dir(c));
            cached = null;
        }
        synchronized (CACHE) {
            CACHE.evictAll();
        }
    }

    static void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        final File[] kids = f.isDirectory() ? f.listFiles() : null;
        if (kids != null) for (File k : kids) deleteTree(k);
        if (!f.delete()) Log.w(TAG, "cannot delete " + f);
    }

    // --- the manifest -----------------------------------------------------------------------------------

    /** files/art/manifest.json. */
    static final class Manifest {
        int version;
        String edition, signature, source;
        final Map<String, String> made = new LinkedHashMap<>();
        final Map<String, String> failed = new LinkedHashMap<>();
        final Map<String, Float> scrim = new LinkedHashMap<>();
        final List<String> bodies = new ArrayList<>();
        long millis;

        static Manifest fresh(String signature) {
            final Manifest m = new Manifest();
            m.version = ArtExtractor.VERSION;
            m.edition = edition();
            m.signature = signature;
            return m;
        }

        boolean validFor(String sig) {
            return version == ArtExtractor.VERSION && edition().equals(edition) && signature != null && signature.equals(sig);
        }

        Manifest copy() {
            final Manifest m = new Manifest();
            m.version = version;
            m.edition = edition;
            m.signature = signature;
            m.source = source;
            m.made.putAll(made);
            m.failed.putAll(failed);
            m.scrim.putAll(scrim);
            m.bodies.addAll(bodies);
            m.millis = millis;
            return m;
        }

        String json() throws JSONException {
            final JSONObject o = new JSONObject().put("version", version).put("edition", edition).put("signature", signature)
                    .put("source", source).put("millis", millis);
            o.put("made", new JSONObject(made));
            o.put("failed", new JSONObject(failed));
            final JSONObject s = new JSONObject();
            for (Map.Entry<String, Float> e : scrim.entrySet()) s.put(e.getKey(), Math.round(e.getValue() * 100) / 100.0);
            o.put("scrim", s);
            o.put("bodies", new JSONArray(bodies));
            return o.toString(1);
        }

        static Manifest parse(String text) throws JSONException {
            final JSONObject o = new JSONObject(text);
            final Manifest m = new Manifest();
            m.version = o.optInt("version");
            m.edition = o.optString("edition");
            m.signature = o.optString("signature", null);
            m.source = o.optString("source", null);
            m.millis = o.optLong("millis");
            final JSONObject made = o.optJSONObject("made"), failed = o.optJSONObject("failed"), scrim = o.optJSONObject("scrim");
            if (made != null) for (java.util.Iterator<String> i = made.keys(); i.hasNext(); ) {
                final String k = i.next();
                final String rel = made.getString(k);
                if (safe(rel)) m.made.put(k, rel);
            }
            if (failed != null) for (java.util.Iterator<String> i = failed.keys(); i.hasNext(); ) {
                final String k = i.next();
                m.failed.put(k, failed.getString(k));
            }
            if (scrim != null) for (java.util.Iterator<String> i = scrim.keys(); i.hasNext(); ) {
                final String k = i.next();
                m.scrim.put(k, (float) scrim.getDouble(k));
            }
            final JSONArray bodies = o.optJSONArray("bodies");
            for (int i = 0; bodies != null && i < bodies.length(); i++) {
                final String id = bodies.getString(i);
                if (io.github.dezer04.b4s.art.ArtCodec.isWarlord(id)) m.bodies.add(id);
            }
            return m;
        }

        /** A file name of ours: no way out of files/art. */
        private static boolean safe(String rel) {
            return rel != null && !rel.isEmpty() && !rel.startsWith("/") && !rel.contains("..") && !rel.contains("\\");
        }
    }

    static String edition() {
        return BuildConfig.LITE ? "lite" : "normal";
    }

    private static Manifest cached;
    private static long cachedStamp;

    /** The manifest as it is on disk (cached by its time and size), or null. */
    static Manifest read(Context c) {
        final File f = manifestFile(c);
        synchronized (LOCK) {
            if (!f.isFile()) {
                cached = null;
                return null;
            }
            final long st = f.lastModified() * 31 + f.length();
            if (cached != null && cachedStamp == st) return cached;
            try {
                cached = Manifest.parse(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8));
                cachedStamp = st;
            } catch (IOException | JSONException | RuntimeException e) {
                Log.w(TAG, "manifest: " + e);
                cached = null;
            }
            return cached;
        }
    }

    /**
     * The manifest when it was made by this extractor version and edition for the game source chosen now
     * (ArtExtractor.Game.signature), else null. Without a Game installed (a test build) the source is not checked.
     */
    static Manifest valid(Context c) {
        final Manifest m = read(c);
        if (m == null) return null;
        final ArtExtractor.Game g = ArtExtractor.game();
        final String sig = g != null ? g.signature(c) : m.signature;
        return m.validFor(sig) ? m : null;
    }

    /** True when the art in files/art was made for the game source chosen now (by this version and edition). */
    public static boolean current(Context c) {
        return c != null && valid(c) != null;
    }

    /** Writes the manifest (atomically) unless a delete came after `gen`. */
    static boolean write(Context c, Manifest m, int gen) {
        synchronized (LOCK) {
            if (gen != generation) return false;
            final File dir = dir(c);
            if (!dir.isDirectory() && !dir.mkdirs()) return false;
            final File tmp = new File(dir, "manifest.json.tmp");
            try (OutputStream o = new FileOutputStream(tmp)) {
                o.write(m.json().getBytes(StandardCharsets.UTF_8));
            } catch (IOException | JSONException e) {
                Log.w(TAG, "manifest: " + e);
                return false;
            }
            if (!tmp.renameTo(manifestFile(c))) return false;
            cached = null;
            return true;
        }
    }

    private ArtStore() {
    }
}
