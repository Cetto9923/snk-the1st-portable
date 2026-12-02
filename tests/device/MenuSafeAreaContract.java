package org.snk.the1st;

public final class MenuSafeAreaContract {
    private static void assertTrue(boolean value, String message) {
        if (!value) throw new AssertionError(message);
    }

    private static MenuSafeArea.Placement place(int width, int height, float density,
                                                int left, int top, int right, int bottom,
                                                boolean reverse) {
        return MenuSafeArea.place(width, height, density,
                MenuSafeArea.mapInsets(left, top, right, bottom, reverse), reverse);
    }

    private static void assertContains(MenuSafeArea.Rect outer, MenuSafeArea.Rect inner) {
        assertTrue(inner.left >= outer.left && inner.top >= outer.top
                && inner.right <= outer.right && inner.bottom <= outer.bottom,
                "rectangle outside containing area");
    }

    private static void assertSafeButton(MenuSafeArea.Placement layout, float density) {
        assertTrue(layout.menuVisible, "menu hidden");
        float minimum = MenuSafeArea.TOUCH_DP * density;
        assertTrue(Math.abs(layout.touch.right - layout.touch.left - minimum) < .001f,
                "wrong touch width");
        assertTrue(Math.abs(layout.touch.bottom - layout.touch.top - minimum) < .001f,
                "wrong touch height");
        assertContains(layout.safeArea, layout.touch);
        assertContains(layout.touch, layout.visible);
    }

    public static void main(String[] args) {
        float density = 2.5f;
        MenuSafeArea.Placement honor = place(3000, 1920, density, 0, 0, 0, 0, false);
        assertSafeButton(honor, density);
        assertTrue(honor.content.left == 0 && honor.content.right == 3000, "Honor lost horizontal pixels");
        assertTrue(honor.content.top == 116 && honor.content.bottom == 1803, "Honor viewport off center");
        assertTrue(honor.touch.left < 3000 / 2 && honor.touch.top < honor.content.top,
                "menu should begin above the upper-left corner");
        assertTrue(!honor.visible.intersects(honor.content), "Honor icon should fit the existing letterbox");

        MenuSafeArea.Placement reverse = place(3000, 1920, density, 0, 0, 0, 0, true);
        assertSafeButton(reverse, density);
        assertTrue(Math.abs(3000 - reverse.touch.right - honor.touch.left) <= 1f
                        && Math.abs(1920 - reverse.touch.bottom - honor.touch.top) <= 1f,
                "rotated launcher moved away from physical top-left");
        assertTrue(!reverse.visible.intersects(reverse.content), "rotated icon leaves the letterbox");

        MenuSafeArea.Placement inset = place(3000, 1920, density, 65, 102, 12, 38, false);
        assertSafeButton(inset, density);
        MenuSafeArea.Placement insetReversed = place(3000, 1920, density, 65, 102, 12, 38, true);
        assertSafeButton(insetReversed, density);
        assertTrue(inset.touch.top >= 102 && 1920 - insetReversed.touch.bottom >= 102,
                "physical top inset ignored");
        assertTrue(inset.content.right == honor.content.right && inset.content.top == honor.content.top,
                "system insets changed game size");

        MenuSafeArea.Placement widePhone = place(2400, 1080, 3f, 24, 0, 54, 0, false);
        assertSafeButton(widePhone, 3f);
        assertTrue(widePhone.content.left == 240 && widePhone.content.right == 2160
                        && widePhone.content.top == 0 && widePhone.content.bottom == 1080,
                "widescreen game shifted off center");
        MenuSafeArea.Placement exact = place(1920, 1080, density, 0, 0, 0, 0, false);
        assertSafeButton(exact, density);
        assertTrue(exact.visible.intersects(exact.content) && exact.content.right == 1920,
                "16:9 viewport must keep a usable overlay and full game width");

        assertTrue(!place(180, 80, density, 0, 0, 0, 0, false).menuVisible,
                "menu escapes a viewport too small for its touch target");
        System.out.println("MENU_SAFE_AREA_CONTRACT_OK");
    }
}
