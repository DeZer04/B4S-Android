package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §6, §10.8): the drawn pieces of
 * direction B "Zirah Emas" that a GradientDrawable cannot make. All static: drawn once per size, no bitmaps, no blur, no
 * animation (weak phones must not pay for the theme).
 * <ul>
 *   <li>{@link Plate}: a cut-corner plate (an octagon, as a lacquered armour plate) with a vertical gradient and up to two
 *       inner lines: the red Main plate with its gold line, the buttons, the tags;</li>
 *   <li>{@link Kozane}: the armour-scale band (rows of lacquered scales laced with gold dots) behind the crest when there
 *       is no game art, fading downwards;</li>
 *   <li>{@link Lace}: the red lace (odoshi) along the lower edge of the hero and the header bands;</li>
 *   <li>{@link Banner}: a hanging banner (a nobori's tail) for the landscape rail's open tab.</li>
 * </ul>
 * Every motif here is drawn for this project; nothing is taken from the game.
 */
final class Shapes {
    private Shapes() {}

    /** A cut-corner plate: `cut` px off each corner, a top-to-bottom gradient, optional inner lines and an outer ring. */
    static final class Plate extends Drawable {
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int[] colors;
        private final float[] stops;
        private final float cut;
        private final int line1, line2, ring;
        private final float lineWidth, ringWidth;
        private final Path path = new Path();
        private int alpha = 255;

        /**
         * @param colors the gradient, top to bottom (one colour: flat)
         * @param stops  where each colour sits (null: even)
         * @param cut    the corner cut in px
         * @param line1  an inner line on the edge (0: none), `lineWidth` wide
         * @param line2  a second inner line 4 lines further in (0: none)
         * @param ring   an outer ring drawn inside the bounds (0: none; the focus ring), `ringWidth` wide
         */
        Plate(int[] colors, float[] stops, float cut, int line1, int line2, float lineWidth, int ring, float ringWidth) {
            this.colors = colors.length == 1 ? new int[] {colors[0], colors[0]} : colors;
            this.stops = stops;
            this.cut = cut;
            this.line1 = line1;
            this.line2 = line2;
            this.lineWidth = lineWidth;
            this.ring = ring;
            this.ringWidth = ringWidth;
            line.setStyle(Paint.Style.STROKE);
        }

        @Override
        protected void onBoundsChange(Rect b) {
            fill.setShader(new LinearGradient(0, b.top, 0, b.bottom, colors, stops, Shader.TileMode.CLAMP));
        }

        private static void octagon(Path p, RectF r, float cut) {
            final float c = Math.max(0f, Math.min(cut, Math.min(r.width(), r.height()) / 2f));
            p.reset();
            p.moveTo(r.left + c, r.top);
            p.lineTo(r.right - c, r.top);
            p.lineTo(r.right, r.top + c);
            p.lineTo(r.right, r.bottom - c);
            p.lineTo(r.right - c, r.bottom);
            p.lineTo(r.left + c, r.bottom);
            p.lineTo(r.left, r.bottom - c);
            p.lineTo(r.left, r.top + c);
            p.close();
        }

        @Override
        public void draw(Canvas canvas) {
            final Rect b = getBounds();
            final RectF r = new RectF(b);
            if (ring != 0) {
                // The focus ring at the edge, the plate inside it.
                line.setColor(ring);
                line.setAlpha(Color2.alpha(ring) * alpha / 255);
                line.setStrokeWidth(ringWidth);
                final RectF o = new RectF(r);
                o.inset(ringWidth / 2f, ringWidth / 2f);
                octagon(path, o, cut);
                canvas.drawPath(path, line);
                r.inset(ringWidth * 1.5f, ringWidth * 1.5f);
            }
            fill.setAlpha(alpha);
            octagon(path, r, cut - (ring != 0 ? ringWidth : 0));
            canvas.drawPath(path, fill);
            if (line1 != 0) {
                line.setColor(line1);
                line.setAlpha(Color2.alpha(line1) * alpha / 255);
                line.setStrokeWidth(lineWidth);
                final RectF i = new RectF(r);
                i.inset(lineWidth / 2f, lineWidth / 2f);
                octagon(path, i, cut - lineWidth / 2f);
                canvas.drawPath(path, line);
            }
            if (line2 != 0) {
                line.setColor(line2);
                line.setAlpha(Color2.alpha(line2) * alpha / 255);
                line.setStrokeWidth(lineWidth);
                final RectF i = new RectF(r);
                final float in = lineWidth * 4.5f;
                i.inset(in, in);
                octagon(path, i, Math.max(0f, cut - in));
                canvas.drawPath(path, line);
            }
        }

        @Override
        public void getOutline(Outline outline) {
            final Path p = new Path();
            octagon(p, new RectF(getBounds()), cut);
            if (android.os.Build.VERSION.SDK_INT >= 30) outline.setPath(p);
        }

        @Override
        public void setAlpha(int a) {
            alpha = a;
            invalidateSelf();
        }

        @Override
        public void setColorFilter(ColorFilter cf) {
            fill.setColorFilter(cf);
            invalidateSelf();
        }

        @Override
        public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }

    /**
     * The armour-scale band: rows `row` px high of a lacquer colour with a dark seam and a thin gold line, dark vertical
     * seams every `col` px and a gold lacing dot in each scale; it fades out over its lower 70 %.
     */
    static final class Kozane extends Drawable {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int scale, seam, gold, dot;
        private final float row, col, dotR;
        private int alpha = 255;

        Kozane(Context c, int scale, int seam, int gold, int dot) {
            this.scale = scale;
            this.seam = seam;
            this.gold = gold;
            this.dot = dot;
            row = Ui.dp(c, 14);
            col = Ui.dp(c, 16);
            dotR = Math.max(1f, Ui.dp(c, 1.3f));
        }

        @Override
        public void draw(Canvas canvas) {
            final Rect b = getBounds();
            final float h = b.height();
            for (float y = b.top; y < b.bottom; y += row) {
                // Opaque for the top 30 %, then down to nothing at the bottom (the CSS mask of the mockups).
                final float t = (y - b.top) / Math.max(1f, h);
                final float fade = t < 0.3f ? 1f : Math.max(0f, 1f - (t - 0.3f) / 0.7f);
                final int a = Math.round(alpha * fade * 0.9f);
                if (a <= 0) break;
                final float u = row / 14f;
                fillRect(canvas, b.left, y, b.right, y + 10 * u, scale, a);
                fillRect(canvas, b.left, y + 10 * u, b.right, y + 12 * u, seam, a);
                fillRect(canvas, b.left, y + 12 * u, b.right, y + 13 * u, gold, a);
                fillRect(canvas, b.left, y + 13 * u, b.right, y + row, seam, a);
                p.setColor(0x8C000000);
                p.setAlpha(140 * a / 255);
                for (float x = b.left; x < b.right; x += col) canvas.drawRect(x, y, x + Math.max(1f, u), y + row, p);
                p.setColor(dot);
                p.setAlpha(Color2.alpha(dot) * a / 255);
                for (float x = b.left + col / 2f; x < b.right; x += col) canvas.drawCircle(x, y + row * 0.7f, dotR, p);
            }
        }

        private void fillRect(Canvas canvas, float l, float t, float r, float bottom, int color, int a) {
            p.setColor(color);
            p.setAlpha(Color2.alpha(color) * a / 255);
            canvas.drawRect(l, t, r, bottom, p);
        }

        @Override
        public void setAlpha(int a) {
            alpha = a;
            invalidateSelf();
        }

        @Override
        public void setColorFilter(ColorFilter cf) {
            p.setColorFilter(cf);
        }

        @Override
        public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }

    /** The lace along an edge: a red band (top to bottom gradient), dark seams every 12 dp and a gold dot in each. */
    static final class Lace extends Drawable {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int top, bottom, dot;
        private final float col, dotR;

        Lace(Context c, int top, int bottom, int dot) {
            this.top = top;
            this.bottom = bottom;
            this.dot = dot;
            col = Ui.dp(c, 12);
            dotR = Math.max(1f, Ui.dp(c, 1.1f));
        }

        @Override
        protected void onBoundsChange(Rect b) {
            p.setShader(null);
        }

        @Override
        public void draw(Canvas canvas) {
            final Rect b = getBounds();
            final Paint band = new Paint();
            band.setShader(new LinearGradient(0, b.top, 0, b.bottom, top, bottom, Shader.TileMode.CLAMP));
            canvas.drawRect(b, band);
            p.setColor(0x8C000000);
            for (float x = b.left; x < b.right; x += col) canvas.drawRect(x, b.top, x + 1, b.bottom, p);
            p.setColor(dot);
            for (float x = b.left + col / 2f; x < b.right; x += col) canvas.drawCircle(x, b.top + b.height() * 0.7f, dotR, p);
        }

        @Override
        public void setAlpha(int a) {
            p.setAlpha(a);
        }

        @Override
        public void setColorFilter(ColorFilter cf) {
            p.setColorFilter(cf);
        }

        @Override
        public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }

    /**
     * A hanging banner: a rectangle whose lower edge has a V notch (a nobori's tail), filled with a left-to-right fade of
     * `color`, and a `mark` line down its left edge. For the open tab of the landscape rail.
     */
    static final class Banner extends Drawable {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG), m = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int color, mark;
        private final float notch, markWidth;
        private final Path path = new Path();

        Banner(Context c, int color, int mark) {
            this.color = color;
            this.mark = mark;
            notch = Ui.dp(c, 6);
            markWidth = Ui.dp(c, 2);
        }

        @Override
        protected void onBoundsChange(Rect b) {
            p.setShader(new LinearGradient(b.left, 0, b.right, 0, color, color & 0x00FFFFFF, Shader.TileMode.CLAMP));
        }

        @Override
        public void draw(Canvas canvas) {
            final Rect b = getBounds();
            path.reset();
            path.moveTo(b.left, b.top);
            path.lineTo(b.right, b.top);
            path.lineTo(b.right, b.bottom);
            path.lineTo(b.left + b.width() / 2f, b.bottom - notch);
            path.lineTo(b.left, b.bottom);
            path.close();
            canvas.drawPath(path, p);
            m.setColor(mark);
            canvas.drawRect(b.left, b.top, b.left + markWidth, b.bottom - notch / 2f, m);
        }

        @Override
        public void setAlpha(int a) {
            p.setAlpha(a);
        }

        @Override
        public void setColorFilter(ColorFilter cf) {
            p.setColorFilter(cf);
        }

        @Override
        public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }

    /**
     * A roster tile: a cut-corner gold frame (a top-to-bottom gold gradient) and inside it, 1 dp in, a warlord's face
     * (the player's own art, ArtStore "roster:NNN", centre-cropped at 50 % / 30 %) or the lacquer fill when there is none.
     */
    static final class Face extends Drawable {
        private final Paint frame = new Paint(Paint.ANTI_ALIAS_FLAG), inner = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final android.graphics.Bitmap face;
        private final float cut, edge;
        private final int top, bottom;
        private final Path path = new Path();

        Face(Context c, android.graphics.Bitmap face, int top, int bottom) {
            this.face = face;
            this.top = top;
            this.bottom = bottom;
            cut = Ui.dp(c, 6);
            edge = Math.max(1f, Ui.dp(c, 1));
        }

        @Override
        protected void onBoundsChange(Rect b) {
            frame.setShader(new LinearGradient(0, b.top, 0, b.bottom, top, bottom, Shader.TileMode.CLAMP));
            if (face != null && b.width() > 0 && b.height() > 0) {
                final android.graphics.BitmapShader s = new android.graphics.BitmapShader(face, Shader.TileMode.CLAMP,
                        Shader.TileMode.CLAMP);
                final float w = b.width() - 2 * edge, h = b.height() - 2 * edge;
                final float scale = Math.max(w / face.getWidth(), h / face.getHeight());
                final android.graphics.Matrix m = new android.graphics.Matrix();
                m.setScale(scale, scale);
                m.postTranslate(b.left + edge + (w - face.getWidth() * scale) * 0.5f, b.top + edge + (h - face.getHeight() * scale) * 0.3f);
                s.setLocalMatrix(m);
                inner.setShader(s);
            } else {
                inner.setShader(new LinearGradient(0, b.top, 0, b.bottom, Ui.PANEL_TOP, 0xFF141012, Shader.TileMode.CLAMP));
            }
        }

        @Override
        public void draw(Canvas canvas) {
            final RectF r = new RectF(getBounds());
            Plate.octagon(path, r, cut);
            canvas.drawPath(path, frame);
            r.inset(edge, edge);
            Plate.octagon(path, r, cut - edge);
            canvas.drawPath(path, inner);
        }

        @Override
        public void setAlpha(int a) {
            frame.setAlpha(a);
            inner.setAlpha(a);
        }

        @Override
        public void setColorFilter(ColorFilter cf) {
            inner.setColorFilter(cf);
        }

        @Override
        public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }

    /** android.graphics.Color's alpha without the class (kept tiny for the draw loops). */
    private static final class Color2 {
        static int alpha(int c) {
            return c >>> 24;
        }
    }
}
