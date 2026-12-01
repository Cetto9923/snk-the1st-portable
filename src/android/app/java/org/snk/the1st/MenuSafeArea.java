package org.snk.the1st;

/**
 * Pure geometry for the touch-pad launcher.
 *
 * The game view is 16:9. A narrow right-hand rail is reserved when the
 * letterbox is too short for the full 48dp hit target.
 */
final class MenuSafeArea {
    static final float TOUCH_DP = 48f;
    static final float VISIBLE_WIDTH_DP = 22f;
    static final float VISIBLE_HEIGHT_DP = 32f;
    static final float GAP_DP = 6f;
    static final float MIN_RAIL_DP = 60f;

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
        final boolean sideRail;

        Placement(Rect content, Rect safeArea, Rect visible, Rect touch,
                  boolean menuVisible, boolean sideRail) {
            this.content = content;
            this.safeArea = safeArea;
            this.visible = visible;
            this.touch = touch;
            this.menuVisible = menuVisible;
            this.sideRail = sideRail;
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

    static SafeInsets mapInsets(int left, int top, int right, int bottom,
                                boolean reverseLandscape) {
        return reverseLandscape
                ? new SafeInsets(right, bottom, left, top)
                : new SafeInsets(left, top, right, bottom);
    }

    static int requiredRailPx(float density, int mappedRightInset) {
        if (!(density > 0f)) throw new IllegalArgumentException("density");
        int rail = Math.round(Math.max(MIN_RAIL_DP * density,
                mappedRightInset + TOUCH_DP * density + 2f * GAP_DP * density));
        return Math.max(0, rail);
    }

    static Placement place(int width, int height, float density, int railPx,
                           int safeLeft, int safeTop, int safeRight, int safeBottom,
                           boolean reverseLandscape) {
        if (width <= 0 || height <= 0) throw new IllegalArgumentException("viewport");
        if (!(density > 0f)) throw new IllegalArgumentException("density");

        float touch = TOUCH_DP * density;
        float visibleWidth = VISIBLE_WIDTH_DP * density;
        float visibleHeight = VISIBLE_HEIGHT_DP * density;
        float gap = GAP_DP * density;
        int safeRail = Math.max(0, railPx);
        float availableWidth = Math.max(0f, width - safeRail);
        float contentWidth = Math.min(availableWidth, height * 16f / 9f);
        float contentHeight = contentWidth * 9f / 16f;
        float contentTop = (height - contentHeight) / 2f;
        Rect content = new Rect(0f, contentTop, contentWidth, contentTop + contentHeight);
        Rect safeArea = new Rect(Math.max(0, safeLeft), Math.max(0, safeTop),
                width - Math.max(0, safeRight), height - Math.max(0, safeBottom));

        float safeTopEdge = Math.max(0, safeTop) + gap;
        float safeBottomEdge = height - Math.max(0, safeBottom) - gap;
        boolean enoughVerticalSpace = safeBottomEdge - safeTopEdge >= touch;
        float bottomBar = height - content.bottom;
        boolean sideFits = safeRail >= touch + 2f * gap
                && safeRail <= width / 6f;
        // Prefer the bottom bar when the complete 48dp target and gaps fit.
        // If the rail was already reserved from an earlier inset, the target
        // may still use the bar provided it does not touch game content.
        boolean bottomFits = safeRail == 0
                && bottomBar >= touch + 2f * gap
                && safeBottomEdge - touch >= content.bottom + gap;
        if (!enoughVerticalSpace || (!sideFits && !bottomFits)) {
            Rect hidden = new Rect(0f, 0f, 0f, 0f);
            return new Placement(content, safeArea, hidden, hidden, false, false);
        }

        float centerX;
        float centerY;
        if (bottomFits) {
            // The system split control occupies the physical bottom-right
            // corner. Place the logical bottom bar on the opposite edge.
            centerX = reverseLandscape
                    ? width - Math.max(0, safeRight) - gap - touch / 2f
                    : Math.max(0, safeLeft) + gap + touch / 2f;
            centerY = height - Math.max(0, safeBottom) - gap - touch / 2f;
        } else {
            centerX = width - Math.max(0, safeRight) - gap - touch / 2f;
            centerY = height * 0.38f;
        }
        float minCenterY = safeTopEdge + touch / 2f;
        float maxCenterY = safeBottomEdge - touch / 2f;
        centerY = Math.max(minCenterY, Math.min(maxCenterY, centerY));

        Rect touchRect = new Rect(centerX - touch / 2f, centerY - touch / 2f,
                centerX + touch / 2f, centerY + touch / 2f);
        Rect visibleRect = new Rect(centerX - visibleWidth / 2f,
                centerY - visibleHeight / 2f,
                centerX + visibleWidth / 2f,
                centerY + visibleHeight / 2f);
        boolean visible = touchRect.left >= Math.max(0, safeLeft) + gap
                && touchRect.right <= width - Math.max(0, safeRight) - gap
                && touchRect.top >= safeTopEdge
                && touchRect.bottom <= safeBottomEdge;
        if (touchRect.intersects(content) || visibleRect.intersects(content)
                || !contains(safeArea, touchRect) || !contains(safeArea, visibleRect)) {
            visible = false;
        }
        return new Placement(content, safeArea, visibleRect, touchRect, visible, !bottomFits);
    }

    static void requireClear(Rect content, Rect safeArea, Rect visible, Rect touch) {
        if (visible.intersects(content) || touch.intersects(content)) {
            throw new AssertionError("menu overlaps 16:9 game content");
        }
        if (!contains(safeArea, visible) || !contains(safeArea, touch)) {
            throw new AssertionError("menu overlaps a system safe area");
        }
    }

    private static boolean contains(Rect outer, Rect inner) {
        return inner.left >= outer.left && inner.top >= outer.top
                && inner.right <= outer.right && inner.bottom <= outer.bottom;
    }
}
