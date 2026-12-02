package org.snk.the1st;

/** Centers the game independently of the overlay and places the menu inside system insets. */
final class MenuSafeArea {
    static final float TOUCH_DP = 48f;
    private static final float VISIBLE_WIDTH_DP = 32f;
    private static final float VISIBLE_HEIGHT_DP = 28f;
    private static final float GAP_DP = 6f;
    private static final float CORNER_OFFSET_DP = 90f;

    private MenuSafeArea() {}

    static final class Rect {
        final float left, top, right, bottom;

        Rect(float left, float top, float right, float bottom) {
            this.left = left;
            this.top = top;
            this.right = right;
            this.bottom = bottom;
        }

        boolean intersects(Rect other) {
            return left < other.right && right > other.left
                    && top < other.bottom && bottom > other.top;
        }
    }

    static final class Placement {
        final Rect content;
        final Rect safeArea;
        final Rect visible;
        final Rect touch;
        final boolean menuVisible;

        Placement(Rect content, Rect safeArea, Rect visible, Rect touch, boolean menuVisible) {
            this.content = content;
            this.safeArea = safeArea;
            this.visible = visible;
            this.touch = touch;
            this.menuVisible = menuVisible;
        }
    }

    static final class SafeInsets {
        final int left, top, right, bottom;

        SafeInsets(int left, int top, int right, int bottom) {
            this.left = left;
            this.top = top;
            this.right = right;
            this.bottom = bottom;
        }
    }

    static SafeInsets mapInsets(int left, int top, int right, int bottom, boolean reverseLandscape) {
        return reverseLandscape
                ? new SafeInsets(right, bottom, left, top)
                : new SafeInsets(left, top, right, bottom);
    }

    static int fitWidth(int width, int height) {
        return (int)Math.min(width, (long)height * 16 / 9);
    }

    static int fitHeight(int fittedWidth) {
        return (int)((long)fittedWidth * 9 / 16);
    }

    static Placement place(int width, int height, float density, SafeInsets insets,
                           boolean reverseLandscape) {
        return place(width, height, density, insets, reverseLandscape, Float.NaN);
    }

    static Placement place(int width, int height, float density, SafeInsets insets,
                           boolean reverseLandscape, float preferredX) {
        if (width <= 0 || height <= 0) throw new IllegalArgumentException("viewport");
        if (!(density > 0f)) throw new IllegalArgumentException("density");

        int contentWidth = fitWidth(width, height);
        int contentHeight = fitHeight(contentWidth);
        int contentLeft = (width - contentWidth) / 2;
        int contentTop = (height - contentHeight) / 2;
        Rect content = new Rect(contentLeft, contentTop,
                contentLeft + contentWidth, contentTop + contentHeight);
        Rect safe = new Rect(Math.max(0, insets.left), Math.max(0, insets.top),
                width - Math.max(0, insets.right), height - Math.max(0, insets.bottom));

        float halfTouch = TOUCH_DP * density / 2f;
        float edge = GAP_DP * density + halfTouch;
        float minX = safe.left + edge, maxX = safe.right - edge;
        float minY = safe.top + edge, maxY = safe.bottom - edge;
        if (minX > maxX || minY > maxY) {
            Rect empty = new Rect(0f, 0f, 0f, 0f);
            return new Placement(content, safe, empty, empty, false);
        }

        // Keep the launcher near the physical top-left after the app rotates its root.
        // Where the existing letterbox is shallow, the hit area reaches into the corner.
        float offset = CORNER_OFFSET_DP * density;
        float cornerX = reverseLandscape ? maxX - offset : minX + offset;
        float centerX = Math.max(minX, Math.min(maxX, Float.isNaN(preferredX) ? cornerX : preferredX));
        float barCenter = reverseLandscape ? (content.bottom + safe.bottom) / 2f
                : (safe.top + content.top) / 2f;
        float centerY = Math.max(minY, Math.min(maxY, barCenter));
        Rect visible = centered(centerX, centerY, VISIBLE_WIDTH_DP * density / 2f,
                VISIBLE_HEIGHT_DP * density / 2f);
        return new Placement(content, safe, visible, centered(centerX, centerY, halfTouch, halfTouch), true);
    }

    private static Rect centered(float x, float y, float halfWidth, float halfHeight) {
        return new Rect(x - halfWidth, y - halfHeight, x + halfWidth, y + halfHeight);
    }
}
