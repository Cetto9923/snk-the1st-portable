package org.snk.the1st;

final class PhoneTouchLayoutContract {
    private static final String[] NAMES = {
        "A", "B", "X", "Y", "L1", "L2", "R1", "R2", "-", "+", "DPad", "LS", "RS", "R3", "L3",
    };

    private static final class Target {
        final float x, y, halfWidth, halfHeight;
        final boolean circle;

        Target(float x, float y, float halfWidth, float halfHeight, boolean circle) {
            this.x = x;
            this.y = y;
            this.halfWidth = halfWidth;
            this.halfHeight = halfHeight;
            this.circle = circle;
        }

        Target(PhoneTouchLayout.Control control, int index) {
            this(control.x, control.y, control.width / 2f * capture(index),
                    control.height / 2f * capture(index), index >= 10 && index <= 12);
        }

        private static float capture(int index) {
            if (index == 10) return PhoneTouchLayout.DPAD_CAPTURE;
            if (index == 11 || index == 12) return PhoneTouchLayout.STICK_CAPTURE;
            return 1f;
        }

        double clearance(Target other) {
            if (!circle && other.circle) return other.clearance(this);
            float dx = Math.abs(x - other.x), dy = Math.abs(y - other.y);
            if (circle && other.circle) return Math.hypot(dx, dy) - halfWidth - other.halfWidth;
            if (circle) return Math.hypot(Math.max(0f, dx - other.halfWidth),
                    Math.max(0f, dy - other.halfHeight)) - halfWidth;
            return Math.hypot(Math.max(0f, dx - halfWidth - other.halfWidth),
                    Math.max(0f, dy - halfHeight - other.halfHeight));
        }
    }

    private static void check(boolean condition, String text) {
        if (!condition) throw new AssertionError(text);
    }

    private static void exercise(int width, int height, float density, MenuSafeArea.SafeInsets insets,
                                 boolean expectFullSize) {
        PhoneTouchLayout layout = PhoneTouchLayout.fit(width, height, density, insets);
        float dp = layout.density;
        check(layout.controls[0].x > layout.controls[1].x &&
                layout.controls[1].y > layout.controls[0].y &&
                layout.controls[2].y < layout.controls[0].y &&
                layout.controls[3].x < layout.controls[1].x,
                "ABXY must follow the Switch diamond");
        check(layout.controls[11].y < layout.controls[10].y,
                "left stick must be above the D-pad");
        check(layout.controls[12].y > layout.controls[3].y &&
                layout.controls[12].x < layout.controls[0].x,
                "right stick must be below and left of the face buttons");
        check(layout.controls[13].x < layout.controls[12].x &&
                layout.controls[13].y < layout.controls[12].y,
                "R3 must stay near the right stick");
        check(height - insets.bottom - layout.controls[11].y <= 145.1f * dp &&
                height - insets.bottom - layout.controls[0].y <= 145.1f * dp,
                "primary thumb controls must stay near the bottom");
        check(layout.controls[8].y == layout.controls[9].y &&
                height - insets.bottom - layout.controls[8].y <= 40f * dp &&
                layout.controls[8].x < layout.controls[9].x,
                "minus and plus must sit together at the bottom centre");
        check(expectFullSize ? Math.abs(dp - density) < .001f : dp < density, "unexpected size tier");
        Target[] targets = new Target[NAMES.length];
        for (int i = 0; i < targets.length; i++) {
            PhoneTouchLayout.Control control = layout.controls[i];
            Target hit = targets[i] = new Target(control, i);
            if (!hit.circle) {
                float minimum = 48f * dp;
                check(control.width + .01f >= minimum && control.height + .01f >= minimum,
                        NAMES[i] + " too small");
            }
            check(hit.x - hit.halfWidth >= insets.left - .01f
                            && hit.y - hit.halfHeight >= insets.top - .01f
                            && hit.x + hit.halfWidth <= width - insets.right + .01f
                            && hit.y + hit.halfHeight <= height - insets.bottom + .01f,
                    NAMES[i] + " outside safe area");
        }

        for (int i = 0; i < targets.length; i++) {
            for (int j = i + 1; j < targets.length; j++) {
                double gap = targets[i].clearance(targets[j]);
                check(gap >= 8f * dp - .02f, NAMES[i] + " too close to " + NAMES[j] + " at "
                        + width + "x" + height + ": " + gap / dp + "dp");
            }
        }

        // The phone launcher remains above the controls in logical coordinates after a 180° flip.
        MenuSafeArea.Placement menu = MenuSafeArea.place(width, height, dp, insets, false, layout.menuX);
        if (menu.menuVisible) {
            MenuSafeArea.Rect r = menu.touch;
            Target launcher = new Target((r.left + r.right) / 2f, (r.top + r.bottom) / 2f,
                    (r.right - r.left) / 2f, (r.bottom - r.top) / 2f, false);
            for (int i = 0; i < targets.length; i++) {
                check(targets[i].clearance(launcher) >= .01f, "launcher interferes with " + NAMES[i]);
            }
        }
    }

    /** 16:9 content rectangle the game draws into; the rest is letterbox. */
    private static MenuSafeArea.Rect content(int width, int height) {
        int cw = MenuSafeArea.fitWidth(width, height);
        int ch = MenuSafeArea.fitHeight(cw);
        int left = (width - cw) / 2, top = (height - ch) / 2;
        return new MenuSafeArea.Rect(left, top, left + cw, top + ch);
    }

    /** Reproduces the pad layout for a phone: fit the controls inside the 16:9 content and offset them. */
    private static void checkControlsInsideContent(int width, int height, float density) {
        MenuSafeArea.SafeInsets none = new MenuSafeArea.SafeInsets(0, 0, 0, 0);
        MenuSafeArea.Rect c = content(width, height);
        PhoneTouchLayout layout = PhoneTouchLayout.fit(c.right - c.left, c.bottom - c.top, density, none);
        check(layout.controls.length == NAMES.length, "controls");
        for (int i = 0; i < NAMES.length; i++) {
            PhoneTouchLayout.Control control = layout.controls[i];
            Target hit = new Target(control, i);
            float x = c.left + control.x, y = c.top + control.y;
            check(hit.circle || (x - hit.halfWidth >= c.left - .01f && x + hit.halfWidth <= c.right + .01f
                    && y - hit.halfHeight >= c.top - .01f && y + hit.halfHeight <= c.bottom + .01f),
                    NAMES[i] + " outside the 16:9 content at " + width + "x" + height);
            check(x >= c.left - .01f && x <= c.right + .01f && y >= c.top - .01f && y <= c.bottom + .01f,
                    NAMES[i] + " centre in the letterbox at " + width + "x" + height);
        }
    }

    public static void main(String[] args) {
        // 视频里的长手机：竖屏 1224x2700，横屏 2700x1224。控件必须留在 16:9 内容里。
        checkControlsInsideContent(1224, 2700, 2.75f);
        checkControlsInsideContent(2700, 1224, 2.75f);
        checkControlsInsideContent(1920, 1080, 3f);
        checkControlsInsideContent(2400, 1080, 3f);
        exercise(1920, 1080, 3f, new MenuSafeArea.SafeInsets(30, 0, 30, 72), false);
        exercise(1280, 720, 1.75f, new MenuSafeArea.SafeInsets(0, 0, 0, 0), true);
        exercise(3000, 1687, 2.5f, new MenuSafeArea.SafeInsets(0, 0, 0, 0), true);
        exercise(2400, 1080, 3f, new MenuSafeArea.SafeInsets(60, 24, 48, 72), true);
        exercise(2400, 1080, 3f, MenuSafeArea.mapInsets(60, 24, 48, 72, true), true);
        exercise(1360, 720, 2.5f, new MenuSafeArea.SafeInsets(5, 12, 5, 45), false);
        exercise(1320, 680, 3f, new MenuSafeArea.SafeInsets(60, 24, 66, 84), false);
        exercise(1080, 470, 3f, new MenuSafeArea.SafeInsets(32, 0, 32, 48), false);
        exercise(1120, 840, 2.5f, new MenuSafeArea.SafeInsets(16, 12, 16, 40), false);
        System.out.println("PHONE_TOUCH_LAYOUT_CONTRACT_OK");
    }
}
