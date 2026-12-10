package io.github.dezer04.b4s.art;

import android.content.ComponentCallbacks2;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.media.MediaDataSource;
import android.media.MediaMetadataRetriever;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;

import java.io.ByteArrayInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Random;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;
import java.util.zip.CRC32;
import java.util.zip.Inflater;
import java.util.zip.InflaterInputStream;
import java.util.zip.ZipException;

/**
 * B4S, 2026-12-10 (agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md §10.4): makes the launcher's pictures
 * (ArtStore's slots) from the player's own game files, on the phone, into files/art only.
 * <ul>
 * <li>sce_sys/pic1.png (hero), pic0.png (title background), icon0.png (icon): the PNGs, scaled to 1280x720 / 256².</li>
 * <li>The logo: title_000 + title_005 of nativePS4/rom/ui/title.arc composed (ArtCodec's rectangles), at most 900 wide.</li>
 * <li>The 40 faces (config.arc, list_face_*: the colour half, 256x128); the full-body art of one warlord (charSelTex.arc,
 *     charasele_02_*: cropped to the figure, at most 720) at the preparation, one more at each launcher start.</li>
 * <li>One frame of the menu movies cs-bg_00.mp4 and fr-bg_00.mp4 (MediaMetadataRetriever: the file itself, or a
 *     MediaDataSource over the package), 1280x720.</li>
 * </ul>
 * Each texture's name, header and raw size are checked against v1.02's (the logo's stored bytes too): anything else (another
 * region or version, a fan update that replaced UI textures, our dedup Lite folder whose archives live in b4s-dedup packs,
 * a third-party "Lite" .pkg) leaves that slot to its fallback, with one line in the log, and is not tried again for the
 * same source. Of the textures used only the logo carries text.
 * <p>
 * Cost: one texture at a time, halved while it is decoded (a 2048² texture: 4 MB of pixels, plus the scaled copy), the
 * PNGs once at full size (8 MB) and scaled; off the main thread; {@link #stop} (onTrimMemory, the game starting, a delete)
 * ends it between strips of 32 rows. The preparation's stage ({@link #prepare}) spends about 3 s at most (the slots in
 * the order the launcher shows them); what is left is made right after in the background ({@link #lazy}, background
 * priority), which also adds one warlord per launcher start. B4S Lite makes the PNGs, the logo and the faces only.
 */
public final class ArtExtractor {
    private static final String TAG = "B4S/art";
    /** Raised when what is made changes: art made by an older version is made again. */
    public static final int VERSION = 1;
    /** The preparation's stage ("Menyiapkan gambar"), and a launcher start's background pass. */
    static final long PREPARE_BUDGET_MS = 3000, LAZY_BUDGET_MS = 30000;
    /** The movies' frame: 6 s in (cs-bg: the throne in full; the nearest key frame is taken). */
    static final long FRAME_US = 6_000_000L;
    static final long MAX_PNG = 16L << 20, MAX_MOVIE = 256L << 20;
    static final int WIDE_W = 1280, WIDE_H = 720, ICON_SIZE = 256, LOGO_MAX_W = 900, BODY_MAX = 720;
    /**
     * The title wheel (title_007, ArtStore.SLOT_ORNAMENT) is not made yet: the rule is that no texture used but the logo
     * carries text, and nobody has looked whether the wheel's marks are zodiac characters. Turn on after that look.
     */
    static final boolean ORNAMENT = false;
    private static final String BODY = "body_";
    private static final String ARC_FAILED = "arc:";

    private ArtExtractor() {
    }

    // --- the launcher's side ----------------------------------------------------------------------------

    /**
     * The chosen game, as the launcher knows it (GameArt: GameSource and AppFiles are the launcher package's own). Installed
     * by B4SApp before anything runs.
     */
    public interface Game {
        /** The source the art is made from, as a string that changes when it does; null without a game. */
        String signature(Context c);

        /** The game's files (the caller closes them), or null. */
        ArtSource open(Context c) throws IOException;

        /** Prepared and playable: the art may be made from it now. */
        boolean ready(Context c);
    }

    private static volatile Game game;

    public static void install(Game g) {
        game = g;
    }

    static Game game() {
        return game;
    }

    // --- stopping ----------------------------------------------------------------------------------------

    /** Raised by {@link #stop}: a pass that began before stops at its next check. */
    private static final AtomicInteger STOPS = new AtomicInteger();
    /** One pass at a time. */
    private static final Object PASS = new Object();
    /** A background pass runs; this process's extra warlord is done; something is left (or not looked at yet). */
    private static boolean lazyRunning, lazyBodyDone, lazyWanted = true;

    /** Stops the running pass (the game starts, a delete, memory runs low); what it made so far is kept. */
    public static void stop() {
        STOPS.incrementAndGet();
    }

    /** The art was deleted (ArtStore.delete): the next {@link #lazy} makes it again. */
    static void wanted() {
        synchronized (ArtExtractor.class) {
            lazyWanted = true;
        }
    }

    /** B4SApp: low memory stops the pass (the launcher's next onResume carries on). */
    public static void onTrimMemory(int level) {
        if (level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW || level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL
                || level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND) {
            stop();
        }
    }

    // --- the two passes -----------------------------------------------------------------------------------

    /**
     * "Menyiapkan gambar", the last stage of a successful preparation (LauncherActivity.run, on its thread): the slots in
     * the order the launcher shows them, for about 3 s; what is left goes on at once in the background ({@link #lazy}).
     * Never fails the preparation: every problem is one line in `log` (prepare.log) and the slot keeps its fallback.
     * `cancel` (the sheet's Batal) stops it.
     */
    public static void prepare(Context c, AtomicBoolean cancel, Consumer<String> log) {
        Pass p = null;
        try {
            final Game g = game;
            if (g == null) return;
            if (!ArtStore.enabled(c)) {
                log.accept("art: off (Gambar dari game), nothing made");
                return;
            }
            stop(); // a background pass, if one runs
            final int stops = STOPS.get();
            synchronized (PASS) {
                p = run(c, g, cancel, stops, PREPARE_BUDGET_MS, false, log);
            }
            if (p.changed) ArtStore.changed();
        } catch (Throwable t) {
            log.accept("art: " + t);
        }
        if (p != null && p.left > 0 && (cancel == null || !cancel.get())) {
            synchronized (ArtExtractor.class) {
                lazyWanted = true;
            }
            lazy(c, false);
        }
    }

    /**
     * In the background (LauncherActivity.onResume when the game is ready and not running; after the preparation's stage;
     * `force` for the switch turned on): the slots not made yet, and once per launcher process one more warlord's
     * full-body art (the featured warlord is chosen at random among those made). A pass that was stopped (the game
     * started, low memory) or ran out of its 30 s goes on at the next call; with nothing left, a call costs nothing.
     * ArtStore's listener hears when something was made.
     */
    public static void lazy(Context c, boolean force) {
        final Context app = c.getApplicationContext();
        final boolean body;
        // Nothing left from the last pass, this process's warlord done, and the art still made for the source chosen now.
        final boolean settled = !force && ArtStore.current(app);
        synchronized (ArtExtractor.class) {
            if (lazyRunning || (settled && !lazyWanted && lazyBodyDone)) return;
            lazyRunning = true;
            body = !lazyBodyDone;
        }
        final int stops = STOPS.get();
        new Thread(() -> {
            Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
            final Game g = game;
            Pass p = null;
            try {
                if (g != null && ArtStore.enabled(app) && g.ready(app)) {
                    synchronized (PASS) {
                        p = run(app, g, null, stops, LAZY_BUDGET_MS, body, line -> Log.i(TAG, line));
                    }
                }
            } catch (Throwable t) {
                Log.w(TAG, "art: " + t);
            } finally {
                synchronized (ArtExtractor.class) {
                    lazyRunning = false;
                    if (p != null) {
                        lazyWanted = p.left > 0;
                        if (p.left == 0 && body) lazyBodyDone = true;
                    }
                }
            }
            if (p != null && p.changed) ArtStore.changed();
        }, "b4s:art").start();
    }

    // --- a pass -------------------------------------------------------------------------------------------

    /** Why a slot keeps its fallback for this source (not tried again until the source, version or edition changes). */
    static final class Skip extends Exception {
        private static final long serialVersionUID = 1L;

        Skip(String message) {
            super(message);
        }
    }

    private static final class Job {
        final Context c;
        final ArtSource src;
        final ArtStore.Manifest m;
        final File dir;
        final int gen, stops;
        final long t0, budget;
        final AtomicBoolean cancel;
        final Map<String, ArtCodec.Arc> arcs = new HashMap<>();
        int made;
        long bytes, saved;

        Job(Context c, ArtSource src, ArtStore.Manifest m, int gen, int stops, long t0, long budget, AtomicBoolean cancel) {
            this.c = c;
            this.src = src;
            this.m = m;
            this.dir = ArtStore.dir(c);
            this.gen = gen;
            this.stops = stops;
            this.t0 = t0;
            this.budget = budget;
            this.cancel = cancel;
        }

        boolean stopped() {
            return STOPS.get() != stops || gen != ArtStore.generation || (cancel != null && cancel.get());
        }

        boolean overBudget() {
            return SystemClock.elapsedRealtime() - t0 > budget;
        }

        /** An archive's table, read once per pass; a missing or unreadable archive fails every slot in it. */
        ArtCodec.Arc arc(String path) throws IOException, Skip {
            final ArtCodec.Arc have = arcs.get(path);
            if (have != null) return have;
            final long size = src.size(path);
            try {
                if (size < 0) throw new ArtCodec.BadData("missing");
                final ArtCodec.Arc a = ArtCodec.readArc(src.reader(path), size);
                arcs.put(path, a);
                return a;
            } catch (ArtCodec.BadData e) {
                m.failed.put(ARC_FAILED + path, e.getMessage());
                throw new Skip(path + ": " + e.getMessage());
            }
        }
    }

    /** What a pass did: something made or found missing (the pages are drawn again); slots left for a later pass. */
    static final class Pass {
        boolean changed;
        int left;
    }

    /** Makes what {@link #plan} lists that is not made or failed yet. */
    private static Pass run(Context c, Game g, AtomicBoolean cancel, int stops, long budget, boolean extraBody,
                            Consumer<String> log) {
        final Pass pass = new Pass();
        final long t0 = SystemClock.elapsedRealtime();
        final String sig = g.signature(c);
        if (sig == null) {
            log.accept("art: no game source");
            return pass;
        }
        final int gen = ArtStore.generation;
        final ArtStore.Manifest old = ArtStore.read(c);
        final ArtStore.Manifest m;
        if (old != null && old.validFor(sig)) {
            m = old.copy();
        } else {
            if (old != null || ArtStore.dir(c).exists()) {
                log.accept("art: made for another source, version or edition: made again");
                ArtStore.clearArt(c);
            }
            m = ArtStore.Manifest.fresh(sig);
        }
        final List<String> plan = plan(m, extraBody);
        if (plan.isEmpty()) return pass;
        ArtSource src = null;
        final int failedBefore = m.failed.size();
        try {
            src = g.open(c);
            if (src == null) {
                log.accept("art: no game files");
                pass.left = plan.size();
                return pass;
            }
            m.source = src.describe();
            final Job j = new Job(c, src, m, gen, stops, t0, budget, cancel);
            log.accept("art: " + plan.size() + " to make from " + src.describe() + " (opened in " + (SystemClock.elapsedRealtime() - t0)
                    + " ms)");
            final List<String> left = new ArrayList<>();
            boolean stopped = false;
            for (String slot : plan) {
                if (stopped || j.stopped()) {
                    stopped = true;
                    left.add(slot);
                    continue;
                }
                final String arc = archiveOf(slot);
                if (arc != null && m.failed.containsKey(ARC_FAILED + arc)) {
                    m.failed.put(slot, "archive " + m.failed.get(ARC_FAILED + arc));
                    continue;
                }
                if (j.overBudget()) {
                    left.add(slot);
                    continue;
                }
                final long t = SystemClock.elapsedRealtime();
                try {
                    make(j, slot);
                    j.made++;
                    log.accept("art: " + slot + " in " + (SystemClock.elapsedRealtime() - t) + " ms");
                } catch (Skip e) {
                    m.failed.put(slot, e.getMessage());
                    log.accept("art: " + slot + ": " + e.getMessage() + ", fallback");
                } catch (ArtCodec.Stopped e) {
                    stopped = true;
                    left.add(slot);
                } catch (IOException | RuntimeException e) {
                    left.add(slot); // a read error: tried again at the next start
                    log.accept("art: " + slot + ": " + e);
                } catch (OutOfMemoryError e) {
                    left.add(slot);
                    log.accept("art: " + slot + ": out of memory, stopped");
                    stopped = true;
                }
                if (SystemClock.elapsedRealtime() - j.saved > 400) {
                    ArtStore.write(c, m, gen);
                    j.saved = SystemClock.elapsedRealtime();
                }
            }
            m.millis += SystemClock.elapsedRealtime() - t0;
            ArtStore.write(c, m, gen);
            log.accept(String.format(Locale.ROOT, "art: %d made (%.2f MB) in %d ms%s%s", j.made, j.bytes / 1048576.0,
                    SystemClock.elapsedRealtime() - t0, stopped ? ", stopped" : "",
                    left.isEmpty() ? "" : "; " + left.size() + " left for the next start: " + summary(left)));
            pass.changed = j.made > 0 || m.failed.size() != failedBefore;
            pass.left = left.size();
            return pass;
        } catch (IOException | RuntimeException e) {
            log.accept("art: cannot read the game files: " + e);
            pass.left = plan.size();
            return pass;
        } catch (OutOfMemoryError e) {
            log.accept("art: out of memory");
            pass.left = plan.size();
            return pass;
        } finally {
            if (src != null) {
                try {
                    src.close();
                } catch (IOException ignored) {
                    // read-only
                }
            }
        }
    }

    private static String summary(List<String> slots) {
        int faces = 0;
        final StringBuilder s = new StringBuilder();
        for (String slot : slots) {
            if (slot.startsWith(ArtStore.FACE_PREFIX)) {
                faces++;
                continue;
            }
            if (s.length() > 0) s.append(", ");
            s.append(slot);
        }
        if (faces > 0) s.append(s.length() > 0 ? ", " : "").append(faces).append(" faces");
        return s.toString();
    }

    /**
     * What a pass makes, in the order the launcher shows it: the hero and the logo, the roster strip's faces, the title
     * background and the icon, one warlord, the header bands, the other faces; a launcher start's pass adds one more
     * warlord. B4S Lite: no full-body art, no movie frames. Without what is made or failed already.
     */
    static List<String> plan(ArtStore.Manifest m, boolean extraBody) {
        final List<String> p = new ArrayList<>();
        p.add(ArtStore.SLOT_HERO);
        p.add(ArtStore.SLOT_LOGO);
        final int strip = 7;
        for (int i = 0; i < strip; i++) p.add(ArtStore.face(ArtStore.ROSTER.get(i)));
        p.add(ArtStore.SLOT_TITLE_BG);
        p.add(ArtStore.SLOT_ICON);
        final List<String> bodies = new ArrayList<>();
        if (ArtStore.inEdition(ArtStore.SLOT_FEATURED)) {
            final List<String> todo = new ArrayList<>();
            for (String id : ArtStore.ROSTER) if (!m.bodies.contains(id) && !m.failed.containsKey(BODY + id)) todo.add(id);
            Collections.shuffle(todo, new Random());
            final int want = (m.bodies.isEmpty() ? 1 : 0) + (extraBody ? 1 : 0);
            for (int i = 0; i < want && i < todo.size(); i++) bodies.add(BODY + todo.get(i));
            if (!bodies.isEmpty()) p.add(bodies.remove(0));
            p.add(ArtStore.SLOT_BAND_SETTINGS);
            p.add(ArtStore.SLOT_BAND_DRIVER);
        }
        for (int i = strip; i < ArtStore.ROSTER.size(); i++) p.add(ArtStore.face(ArtStore.ROSTER.get(i)));
        if (ORNAMENT && ArtStore.inEdition(ArtStore.SLOT_ORNAMENT)) p.add(ArtStore.SLOT_ORNAMENT);
        p.addAll(bodies);
        final List<String> out = new ArrayList<>();
        for (String slot : p) {
            if (m.failed.containsKey(slot)) continue;
            if (slot.startsWith(BODY) ? m.bodies.contains(slot.substring(BODY.length())) : m.made.containsKey(slot)) continue;
            out.add(slot);
        }
        return out;
    }

    /** The archive a slot reads, or null. */
    static String archiveOf(String slot) {
        if (ArtStore.SLOT_LOGO.equals(slot) || ArtStore.SLOT_ORNAMENT.equals(slot)) return ArtCodec.TITLE_ARC;
        if (slot.startsWith(ArtStore.FACE_PREFIX)) return ArtCodec.CONFIG_ARC;
        if (slot.startsWith(BODY)) return ArtCodec.CHARSEL_ARC;
        return null;
    }

    private static void make(Job j, String slot) throws IOException, Skip {
        switch (slot) {
            case ArtStore.SLOT_HERO:
                picture(j, slot, ArtSource.PIC1, false);
                return;
            case ArtStore.SLOT_TITLE_BG:
                picture(j, slot, ArtSource.PIC0, false);
                return;
            case ArtStore.SLOT_ICON:
                picture(j, slot, ArtSource.ICON0, true);
                return;
            case ArtStore.SLOT_LOGO:
                logo(j);
                return;
            case ArtStore.SLOT_BAND_SETTINGS:
                frame(j, slot, ArtSource.MOVIE_SETTINGS);
                return;
            case ArtStore.SLOT_BAND_DRIVER:
                frame(j, slot, ArtSource.MOVIE_DRIVER);
                return;
            case ArtStore.SLOT_ORNAMENT:
                ornament(j);
                return;
            default:
                if (slot.startsWith(ArtStore.FACE_PREFIX)) {
                    face(j, slot.substring(ArtStore.FACE_PREFIX.length()));
                } else if (slot.startsWith(BODY)) {
                    body(j, slot.substring(BODY.length()));
                } else {
                    throw new Skip("unknown slot");
                }
        }
    }

    // --- the pictures ---------------------------------------------------------------------------------------

    /** pic1/pic0 (16:9, at least 960 wide) to 1280x720, icon0 (square) to 256². */
    private static void picture(Job j, String slot, String path, boolean square) throws IOException, Skip {
        final long size = j.src.size(path);
        if (size <= 0) throw new Skip(path + " missing");
        if (size > MAX_PNG) throw new Skip(path + " too large (" + size + " bytes)");
        final File f = j.src.file(path);
        byte[] data = null;
        if (f == null) {
            data = new byte[(int) size];
            j.src.read(path, 0, data, 0, data.length);
        }
        final BitmapFactory.Options bounds = new BitmapFactory.Options();
        bounds.inJustDecodeBounds = true;
        if (f != null) BitmapFactory.decodeFile(f.getPath(), bounds);
        else BitmapFactory.decodeByteArray(data, 0, data.length, bounds);
        final int w = bounds.outWidth, h = bounds.outHeight;
        if (!"image/png".equals(bounds.outMimeType)) throw new Skip(path + ": not a PNG");
        if (square ? w != h || w < ICON_SIZE : w * 9 != h * 16 || w < 960) throw new Skip(path + ": " + w + "x" + h);
        final int outW = square ? Math.min(w, ICON_SIZE) : Math.min(w, WIDE_W), outH = square ? outW : outW * 9 / 16;
        final BitmapFactory.Options o = new BitmapFactory.Options();
        o.inSampleSize = 1;
        while (w / (o.inSampleSize * 2) >= outW) o.inSampleSize *= 2;
        final Bitmap full = f != null ? BitmapFactory.decodeFile(f.getPath(), o) : BitmapFactory.decodeByteArray(data, 0, data.length, o);
        data = null;
        if (full == null) throw new Skip(path + ": cannot decode");
        Bitmap out = null;
        try {
            out = fit(full, new Rect(0, 0, full.getWidth(), full.getHeight()), outW, outH);
            save(j, slot, slot + ".webp", out, 85);
        } finally {
            full.recycle();
            if (out != null) out.recycle();
        }
    }

    /** The logo: title_000's 戦国BASARA4 with title_005's SUMERAGI and 皇, as on the cover, at half size, cropped, <= 900 wide. */
    private static void logo(Job j) throws IOException, Skip {
        Bitmap main = null, sub = null, canvas = null, out = null;
        try {
            main = texture(j, ArtCodec.LOGO_MAIN, ArtCodec.LOGO_MAIN_ROWS, true);
            sub = texture(j, ArtCodec.LOGO_SUB, ArtCodec.LOGO_SUB_ROWS, true);
            canvas = Bitmap.createBitmap(ArtCodec.LOGO_CANVAS_W / 2, ArtCodec.LOGO_CANVAS_H / 2, Bitmap.Config.ARGB_8888);
            final Canvas cv = new Canvas(canvas);
            final Paint p = new Paint(Paint.FILTER_BITMAP_FLAG);
            place(cv, sub, ArtCodec.LOGO_KOU_CROP, ArtCodec.LOGO_KOU_AT, p);
            place(cv, main, ArtCodec.LOGO_MAIN_CROP, ArtCodec.LOGO_MAIN_AT, p);
            place(cv, sub, ArtCodec.LOGO_SUMERAGI_CROP, ArtCodec.LOGO_SUMERAGI_AT, p);
            main.recycle();
            main = null;
            sub.recycle();
            sub = null;
            final Rect r = alphaBounds(canvas, 8);
            if (r == null || r.width() < canvas.getWidth() / 2 || r.height() < canvas.getHeight() / 2) throw new Skip("logo: empty");
            out = fit(canvas, r, Math.min(LOGO_MAX_W, r.width()), Math.min(LOGO_MAX_W, r.width()) * r.height() / r.width());
            save(j, ArtStore.SLOT_LOGO, "logo.webp", out, 90);
        } finally {
            for (Bitmap b : new Bitmap[] {main, sub, canvas, out}) if (b != null) b.recycle();
        }
    }

    private static void place(Canvas cv, Bitmap half, int[] crop, int[] at, Paint p) {
        final Rect src = new Rect(crop[0] / 2, crop[1] / 2, Math.min(half.getWidth(), (crop[2] + 1) / 2),
                Math.min(half.getHeight(), (crop[3] + 1) / 2));
        cv.drawBitmap(half, src, new RectF(at[0] / 2f, at[1] / 2f, (at[0] + at[2]) / 2f, (at[1] + at[3]) / 2f), p);
    }

    /** A warlord's face: the portrait's top half (colour), halved: 256x128. */
    private static void face(Job j, String id) throws IOException, Skip {
        final Bitmap bm = texture(j, ArtCodec.face(id), 256, true);
        try {
            if (alphaBounds(bm, 8) == null) throw new Skip("face " + id + ": empty");
            save(j, ArtStore.face(id), "face/" + id + ".webp", bm, 85);
        } finally {
            bm.recycle();
        }
    }

    /** A warlord's full-body art: halved (1024²), cropped to the figure, at most 720. */
    private static void body(Job j, String id) throws IOException, Skip {
        Bitmap bm = texture(j, ArtCodec.body(id), 2048, true), out = null;
        try {
            final Rect r = alphaBounds(bm, 8);
            if (r == null || r.width() < 64 || r.height() < 64) throw new Skip("body " + id + ": empty");
            final float k = Math.min(1f, Math.min(BODY_MAX / (float) r.width(), BODY_MAX / (float) r.height()));
            out = fit(bm, r, Math.max(1, Math.round(r.width() * k)), Math.max(1, Math.round(r.height() * k)));
            bm.recycle();
            bm = null;
            save(j, BODY + id, "body/" + id + ".webp", out, 85);
        } finally {
            if (bm != null) bm.recycle();
            if (out != null) out.recycle();
        }
    }

    /** The title wheel as a white mask (BC4), halved: 512² (only with ORNAMENT). */
    private static void ornament(Job j) throws IOException, Skip {
        final Bitmap bm = texture(j, ArtCodec.WHEEL, 1024, true);
        try {
            save(j, ArtStore.SLOT_ORNAMENT, "ornament.webp", bm, 85);
        } finally {
            bm.recycle();
        }
    }

    /** One frame of a menu movie (1920x1080 H.264), scaled to 1280x720. */
    private static void frame(Job j, String slot, String path) throws IOException, Skip {
        final long size = j.src.size(path);
        if (size <= 0) throw new Skip(path + " missing");
        if (size > MAX_MOVIE) throw new Skip(path + " too large (" + size + " bytes)");
        final MediaMetadataRetriever r = new MediaMetadataRetriever();
        Bitmap bm = null;
        try {
            final File f = j.src.file(path);
            if (f != null) r.setDataSource(f.getPath());
            else r.setDataSource(new Media(j.src, path, size));
            final String w = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH);
            final String h = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT);
            if (!"1920".equals(w) || !"1080".equals(h)) throw new Skip(path + ": " + w + "x" + h);
            if (j.stopped()) throw new ArtCodec.Stopped();
            bm = r.getScaledFrameAtTime(FRAME_US, MediaMetadataRetriever.OPTION_CLOSEST_SYNC, WIDE_W, WIDE_H);
            if (bm == null) throw new IOException(path + ": no frame (tried again at the next start)");
            save(j, slot, slot + ".webp", bm, 85);
        } catch (IllegalArgumentException | IllegalStateException e) {
            throw new Skip(path + ": " + e.getMessage());
        } finally {
            if (bm != null) bm.recycle();
            try {
                r.release();
            } catch (IOException | RuntimeException ignored) {
                // released
            }
        }
    }

    /** A movie inside a package, for MediaMetadataRetriever (it reads from a binder thread: the package reads are thread-safe). */
    private static final class Media extends MediaDataSource {
        private final ArtSource src;
        private final String path;
        private final long size;

        Media(ArtSource src, String path, long size) {
            this.src = src;
            this.path = path;
            this.size = size;
        }

        @Override
        public int readAt(long position, byte[] buffer, int offset, int length) throws IOException {
            if (position >= size) return -1;
            final int n = (int) Math.min(length, size - position);
            if (n <= 0) return 0;
            src.read(path, position, buffer, offset, n);
            return n;
        }

        @Override
        public long getSize() {
            return size;
        }

        @Override
        public void close() {
        }
    }

    // --- textures ---------------------------------------------------------------------------------------

    /**
     * One texture of an archive, checked (ArtCodec.Expect), its first `rows` rows decoded, halved when `half`. The stored
     * bytes are read at once (at most ~1.3 MB), the raw texture streamed a row of tiles at a time.
     */
    private static Bitmap texture(Job j, ArtCodec.Expect x, int rows, boolean half) throws IOException, Skip {
        final ArtCodec.Arc arc = j.arc(x.arc);
        String why = ArtCodec.check(arc, x);
        if (why != null) throw new Skip(x.shortName() + ": " + why);
        final ArtCodec.ArcEntry e = arc.get(x.name);
        final byte[] stored = new byte[e.stored];
        j.src.read(x.arc, e.offset, stored, 0, stored.length);
        if (x.crc != 0) {
            final CRC32 crc = new CRC32();
            crc.update(stored, 0, stored.length);
            if ((int) crc.getValue() != x.crc) throw new Skip(x.shortName() + ": changed (CRC-32)");
        }
        final Inflater inf = new Inflater();
        Bitmap bm = null;
        try (InputStream in = new InflaterInputStream(new ByteArrayInputStream(stored), inf, 1 << 16)) {
            final byte[] head = new byte[ArtCodec.TEX_HEADER];
            ArtCodec.readFully(in, head, head.length);
            final ArtCodec.TexHeader h = ArtCodec.header(head);
            why = ArtCodec.check(h, x);
            if (why != null) throw new Skip(x.shortName() + ": " + why);
            final int n = Math.min(rows, h.height);
            bm = Bitmap.createBitmap(half ? h.width / 2 : h.width, half ? (n + 1) / 2 : n, Bitmap.Config.ARGB_8888);
            final Bitmap target = bm;
            ArtCodec.decode(in, h, n, half, (y, argb, width, count) -> target.setPixels(argb, 0, width, 0, y, width, count), j::stopped);
            final Bitmap done = bm;
            bm = null;
            return done;
        } catch (ArtCodec.BadData | ZipException | EOFException ex) {
            throw new Skip(x.shortName() + ": " + ex.getMessage());
        } finally {
            inf.end();
            if (bm != null) bm.recycle();
        }
    }

    // --- helpers -------------------------------------------------------------------------------------------

    /** The box of the pixels with alpha above `threshold`, or null. */
    static Rect alphaBounds(Bitmap bm, int threshold) {
        final int w = bm.getWidth(), h = bm.getHeight();
        final int[] row = new int[w];
        int x0 = w, y0 = h, x1 = -1, y1 = -1;
        for (int y = 0; y < h; y++) {
            bm.getPixels(row, 0, w, 0, y, w, 1);
            for (int x = 0; x < w; x++) {
                if ((row[x] >>> 24) > threshold) {
                    if (x < x0) x0 = x;
                    if (x > x1) x1 = x;
                    if (y < y0) y0 = y;
                    y1 = y;
                }
            }
        }
        return x1 < 0 ? null : new Rect(x0, y0, x1 + 1, y1 + 1);
    }

    /** `crop` of `src` drawn into a new w x h bitmap (filtered). */
    static Bitmap fit(Bitmap src, Rect crop, int w, int h) {
        final Bitmap out = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        new Canvas(out).drawBitmap(src, crop, new RectF(0, 0, w, h), new Paint(Paint.FILTER_BITMAP_FLAG));
        return out;
    }

    /** WebP (lossy; alpha kept) into files/art, atomically, unless a delete came after the pass began; the scrim measured. */
    private static void save(Job j, String slot, String rel, Bitmap bm, int quality) throws IOException {
        final File out = new File(j.dir, rel);
        final File parent = out.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("cannot create " + parent);
        final File tmp = new File(out.getPath() + ".tmp");
        try (OutputStream o = new FileOutputStream(tmp)) {
            if (!bm.compress(Bitmap.CompressFormat.WEBP_LOSSY, quality, o)) throw new IOException("WebP failed");
        }
        synchronized (ArtStore.LOCK) {
            if (j.gen != ArtStore.generation) {
                //noinspection ResultOfMethodCallIgnored
                tmp.delete();
                throw new ArtCodec.Stopped();
            }
            if (!tmp.renameTo(out)) throw new IOException("cannot rename " + tmp);
        }
        j.bytes += out.length();
        if (slot.startsWith(BODY)) {
            final String id = slot.substring(BODY.length());
            if (!j.m.bodies.contains(id)) j.m.bodies.add(id);
        } else {
            j.m.made.put(slot, rel);
        }
        final float[] area = ArtStore.textArea(slot);
        if (area != null) j.m.scrim.put(slot, scrimOf(bm, area, ArtStore.designScrim(slot)));
    }

    /** The scrim the slot's text needs on this picture (ArtCodec.scrimFor on a 96-wide sample). */
    static float scrimOf(Bitmap bm, float[] area, float floor) {
        final int sw = 96, sh = Math.max(1, Math.round(96f * bm.getHeight() / bm.getWidth()));
        final Bitmap s = Bitmap.createScaledBitmap(bm, sw, sh, true);
        final int[] px = new int[sw * sh];
        s.getPixels(px, 0, sw, 0, 0, sw, sh);
        if (s != bm) s.recycle();
        return ArtCodec.scrimFor(px, sw, sh, area[0], area[1], area[2], area[3], ArtStore.SCRIM_COLOR, ArtStore.SCRIM_COLOR,
                ArtStore.SCRIM_TEXT, ArtStore.SCRIM_RATIO, floor);
    }
}
