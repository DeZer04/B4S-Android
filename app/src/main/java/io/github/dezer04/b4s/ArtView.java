package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Matrix;
import android.graphics.drawable.Drawable;
import android.widget.ImageView;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §10.5): an art slot's picture, cropped
 * to fill the view at a focal point (the hero's key art at 50 % / 28 %, the header bands at 50 % / 35 %) instead of
 * CENTER_CROP's middle. The picture is the player's own (ArtStore); without one the view shows nothing and the slot's
 * fallback under it is seen.
 */
final class ArtView extends ImageView {
    private final float fx, fy;

    ArtView(Context c, float focusX, float focusY) {
        super(c);
        fx = focusX;
        fy = focusY;
        setScaleType(ScaleType.MATRIX);
    }

    @Override
    protected boolean setFrame(int l, int t, int r, int b) {
        final boolean changed = super.setFrame(l, t, r, b);
        fit();
        return changed;
    }

    @Override
    public void setImageDrawable(Drawable d) {
        super.setImageDrawable(d);
        fit();
    }

    private void fit() {
        final Drawable d = getDrawable();
        final int w = getWidth(), h = getHeight();
        if (d == null || w == 0 || h == 0 || d.getIntrinsicWidth() <= 0 || d.getIntrinsicHeight() <= 0) return;
        final float dw = d.getIntrinsicWidth(), dh = d.getIntrinsicHeight();
        final float scale = Math.max(w / dw, h / dh);
        final Matrix m = new Matrix();
        m.setScale(scale, scale);
        m.postTranslate((w - dw * scale) * fx, (h - dh * scale) * fy);
        setImageMatrix(m);
    }
}
