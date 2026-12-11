package io.github.dezer04.b4s;

import android.content.Context;

import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/**
 * B4S, 2026-12-07: the on-screen controls as the player laid them out (LayoutEditorActivity, Pengaturan › Kontrol › Edit
 * layout tombol). For each control moved, resized or hidden: its centre as fractions of the screen's width and height, its
 * size (0.5x to 2x of its own) and whether it is hidden. One preference holds it all, {@link #KEY}: entries "id:x,y,size",
 * ",h" after a hidden one, separated by ";", x and y "-" where the control keeps its own place, e.g.
 * "cross:0.8750,0.6400,1.25;l3:-,-,1.00,h;lstick:-,-,1.40". The ids are TouchControlsView's (a button's name in lower case,
 * "lstick", "rstick", "dpad"). A control without an entry sits where and as big as it always did; an entry that cannot be
 * read is skipped.
 */
final class TouchLayout {
    static final String KEY = "touch_layout";
    static final float MIN_SIZE = 0.5f, MAX_SIZE = 2f;

    /**
     * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 1): how every control looks and feels, apart
     * from the layout (Pengaturan › Kontrol, the layout editor, the in-game menu's Kontrol): the opacity in percent (0: not
     * drawn at all but still working, for screen recordings), the buzz at a press, and one size for every control at once
     * in percent (on top of each control's own size). Without them the controls look as they always did: 55 %, the buzz
     * on, 100 %.
     */
    static final String OPACITY_KEY = "touch_opacity", HAPTICS_KEY = "touch_haptics", SCALE_KEY = "touch_scale";
    static final int OPACITY_DEFAULT = 55, SCALE_DEFAULT = 100, SCALE_MIN = 50, SCALE_MAX = 150, PERCENT_STEP = 5;

    static int opacity(Context c) {
        return Math.max(0, Math.min(100, AppFiles.prefs(c).getInt(OPACITY_KEY, OPACITY_DEFAULT)));
    }

    static boolean haptics(Context c) {
        return AppFiles.prefs(c).getBoolean(HAPTICS_KEY, true);
    }

    /** B4S, 2026-12-08: "Geser layar untuk kamera" (TouchControlsView.CAMERA), on unless the player turned it off. */
    static final String CAMERA_KEY = "touch_camera_swipe";

    static boolean cameraSwipe(Context c) {
        return AppFiles.prefs(c).getBoolean(CAMERA_KEY, true);
    }

    /**
     * B4S, 2026-12-11 (docs/research/next-features-2026-12-11.md, feature 1): "Stik kiri mengambang"
     * (TouchControlsView.setFloatStick): the left stick goes where the thumb lands on the empty lower left. Off unless the
     * player turns it on.
     */
    static final String FLOAT_KEY = "touch_float_stick";

    static boolean floatStick(Context c) {
        return AppFiles.prefs(c).getBoolean(FLOAT_KEY, false);
    }

    static int scale(Context c) {
        return Math.max(SCALE_MIN, Math.min(SCALE_MAX, AppFiles.prefs(c).getInt(SCALE_KEY, SCALE_DEFAULT)));
    }

    /**
     * Written at once (commit): the other process reads the file when it starts or comes back (the game's
     * GameActivity.applyTouchComfort, the launcher's onResume).
     */
    static void saveComfort(Context c, int opacity, boolean haptics, int scale) {
        AppFiles.prefs(c).edit().putInt(OPACITY_KEY, opacity).putBoolean(HAPTICS_KEY, haptics).putInt(SCALE_KEY, scale).commit();
    }

    /** One control's changes; x and y NaN: its own place. */
    static final class Place {
        float x = Float.NaN, y = Float.NaN;
        float size = 1f;
        boolean hidden;

        boolean moved() {
            return !Float.isNaN(x) && !Float.isNaN(y);
        }

        /** Nothing an entry would keep: the control as it always was. */
        boolean plain() {
            return !moved() && Math.round(size * 100) == 100 && !hidden;
        }
    }

    // Sorted by id: the same layout always reads the same (LayoutEditorActivity compares them for unsaved changes).
    private final Map<String, Place> places = new TreeMap<>();

    static TouchLayout load(Context c) {
        return parse(AppFiles.prefs(c).getString(KEY, ""));
    }

    /** Written at once (commit, not apply): the game's own process reads the file when it starts. */
    void save(Context c) {
        final String s = toString();
        if (s.isEmpty()) AppFiles.prefs(c).edit().remove(KEY).commit();
        else AppFiles.prefs(c).edit().putString(KEY, s).commit();
    }

    static TouchLayout parse(String s) {
        final TouchLayout layout = new TouchLayout();
        if (s == null) return layout;
        for (String entry : s.split(";")) {
            final int colon = entry.indexOf(':');
            if (colon <= 0) continue;
            final String[] f = entry.substring(colon + 1).split(",");
            if (f.length < 3) continue;
            try {
                final Place p = new Place();
                if (!"-".equals(f[0].trim()) && !"-".equals(f[1].trim())) {
                    p.x = clamp(number(f[0]), 0f, 1f);
                    p.y = clamp(number(f[1]), 0f, 1f);
                }
                p.size = clamp(number(f[2]), MIN_SIZE, MAX_SIZE);
                p.hidden = f.length > 3 && "h".equals(f[3].trim());
                if (!p.plain()) layout.places.put(entry.substring(0, colon).trim(), p);
            } catch (NumberFormatException e) {
                // skipped: that control keeps its own place
            }
        }
        return layout;
    }

    private static float number(String s) {
        final float v = Float.parseFloat(s.trim());
        if (Float.isNaN(v) || Float.isInfinite(v)) throw new NumberFormatException(s);
        return v;
    }

    static float clamp(float v, float min, float max) {
        return Math.max(min, Math.min(max, v));
    }

    /** The control's changes, or null when it has none. */
    Place get(String id) {
        final Place p = places.get(id);
        return p != null && !p.plain() ? p : null;
    }

    /** The control's changes to edit (a new entry the first time). */
    Place edit(String id) {
        Place p = places.get(id);
        if (p == null) {
            p = new Place();
            places.put(id, p);
        }
        return p;
    }

    void reset(String id) {
        places.remove(id);
    }

    void resetAll() {
        places.clear();
    }

    /** How many controls are not as they always were. */
    int changed() {
        int n = 0;
        for (Place p : places.values()) {
            if (!p.plain()) ++n;
        }
        return n;
    }

    @Override
    public String toString() {
        final StringBuilder s = new StringBuilder();
        for (Map.Entry<String, Place> e : places.entrySet()) {
            final Place p = e.getValue();
            if (p.plain()) continue;
            if (s.length() > 0) s.append(';');
            s.append(e.getKey()).append(':');
            s.append(p.moved() ? String.format(Locale.ROOT, "%.4f,%.4f", p.x, p.y) : "-,-");
            s.append(String.format(Locale.ROOT, ",%.2f", p.size));
            if (p.hidden) s.append(",h");
        }
        return s.toString();
    }
}
