package org.snk.the1st;

public final class MenuSafeAreaContract {
    private static void assertTrue(boolean value, String message) {
        if (!value) throw new AssertionError(message);
    }

    private static void assertClear(MenuSafeArea.Placement placement, String scenario) {
        assertTrue(placement.menuVisible, scenario + ": menu hidden");
        assertTrue(!placement.touch.intersects(placement.content),
                scenario + ": 48dp target overlaps game content");
        assertTrue(!placement.visible.intersects(placement.content),
                scenario + ": visible button overlaps game content");
        assertContains(placement.safeArea, placement.touch, scenario + " touch safe area");
        assertContains(placement.safeArea, placement.visible, scenario + " visible safe area");
        MenuSafeArea.requireClear(
                placement.content, placement.safeArea, placement.visible, placement.touch);
    }

    private static void assertContains(MenuSafeArea.Rect outer, MenuSafeArea.Rect inner,
                                       String scenario) {
        assertTrue(inner.left >= outer.left && inner.top >= outer.top
                        && inner.right <= outer.right && inner.bottom <= outer.bottom,
                scenario + ": inner rectangle escapes outer rectangle");
    }

    public static void main(String[] args) {
        float density = 2.5f;
        int rail = MenuSafeArea.requiredRailPx(density, 0);
        assertTrue(rail >= Math.round(MenuSafeArea.TOUCH_DP * density + 2f * MenuSafeArea.GAP_DP * density),
                "rail must contain full target and gaps");

        // Actual Honor window snapshot: 3000x1920, density 2.5, no reported insets.
        MenuSafeArea.Placement honor = MenuSafeArea.place(
                3000, 1920, density, rail, 0, 0, 0, 0, false);
        assertClear(honor, "honor-0");
        assertTrue(honor.sideRail,
                "honor 116px bottom bar cannot hold the 120px target without gaps");
        assertTrue(honor.touch.left >= honor.content.right,
                "honor target must be completely right of game content");
        assertContains(honor.touch, honor.visible, "honor visible button");

        // At density 1 this 160px letterbox can contain the full 48px target
        // and both 6px gaps, so it uses the bottom bar.
        float tallDensity = 1f;
        MenuSafeArea.Placement tall = MenuSafeArea.place(
                2560, 1600, tallDensity, 0, 0, 0, 0, 0, false);
        assertClear(tall, "tall-bottom-bar");
        assertTrue(!tall.sideRail, "tall viewport should use bottom bar");
        assertTrue(tall.touch.top >= tall.content.bottom,
                "bottom-bar target must be completely below game content");
        assertContains(tall.touch, tall.visible, "bottom-bar visible button");
        assertTrue(tall.touch.bottom <= 1600 - Math.round(MenuSafeArea.GAP_DP * tallDensity),
                "bottom-bar target escapes safe viewport");

        // At 800x400 there is neither a usable bottom bar nor a full side rail.
        // Both the initial layout and the fallback layout must hide the menu.
        MenuSafeArea.Placement tiny = MenuSafeArea.place(
                800, 400, density, 0, 0, 0, 0, 0, false);
        assertTrue(!tiny.menuVisible,
                "800x400 viewport cannot contain a full 48dp target and gaps");
        MenuSafeArea.Placement tinyRail = MenuSafeArea.place(
                800, 400, density, rail, 0, 0, 0, 0, false);
        assertTrue(!tinyRail.menuVisible,
                "800x400 side fallback must remain hidden");

        // The physical system split/gesture area must stay outside the 48dp target.
        int inset = 96;
        MenuSafeArea.SafeInsets forward = MenuSafeArea.mapInsets(0, 0, inset, 0, false);
        int forwardRail = MenuSafeArea.requiredRailPx(density, forward.right);
        MenuSafeArea.Placement portraitTop = MenuSafeArea.place(
                3000, 1920, density, forwardRail,
                forward.left, forward.top, forward.right, forward.bottom, false);
        assertClear(portraitTop, "honor-0-right-inset");
        assertTrue(portraitTop.touch.right
                        <= 3000 - forward.right - Math.round(MenuSafeArea.GAP_DP * density),
                "0-degree target overlaps system gesture area");

        // In the reversed UI, the logical right rail is physically on the left.
        // The physical right inset therefore maps to the logical left edge.
        MenuSafeArea.SafeInsets reverse = MenuSafeArea.mapInsets(0, 0, inset, 0, true);
        assertTrue(reverse.left == inset && reverse.right == 0,
                "180-degree inset mapping is incorrect");
        MenuSafeArea.Placement honor180 = MenuSafeArea.place(
                3000, 1920, density, rail,
                reverse.left, reverse.top, reverse.right, reverse.bottom, true);
        assertClear(honor180, "honor-180");
        assertTrue(honor180.sideRail,
                "180-degree honor must use the side fallback");
        assertTrue(honor180.touch.left >= honor180.content.right,
                "180-degree side target must be outside game content");

        // If the bottom bar is too small, the same physical right inset maps
        // to the logical left at 180 degrees and the fallback remains on the
        // logical right side rail.
        MenuSafeArea.Placement honorSide = MenuSafeArea.place(
                3000, 1700, density, rail,
                reverse.left, reverse.top, reverse.right, reverse.bottom, true);
        assertClear(honorSide, "honor-180-side-fallback");
        assertTrue(honorSide.sideRail,
                "180-degree fallback must use the side rail");
        assertTrue(honorSide.touch.left >= honorSide.content.right,
                "180-degree side fallback must be outside game content");

        // With enough black bar, the default 0-degree position is the
        // bottom-left, opposite the physical bottom-right split control.
        MenuSafeArea.Placement bottomAvoidance = MenuSafeArea.place(
                2560, 1920, density, 0, 0, 0, 0, 0, false);
        assertClear(bottomAvoidance, "bottom-avoidance-0");
        assertTrue(!bottomAvoidance.sideRail,
                "bottom avoidance case must stay in the bottom bar");
        assertTrue(bottomAvoidance.touch.right <= 2560 / 2,
                "bottom-bar menu overlaps the physical bottom-right split control");

        // The same bottom bar moves to logical right at 180 degrees. After
        // root rotation, that is the physical left.
        MenuSafeArea.Placement bottomAvoidance180 = MenuSafeArea.place(
                2560, 1920, density, 0, 0, 0, 0, 0, true);
        assertClear(bottomAvoidance180, "bottom-avoidance-180");
        assertTrue(bottomAvoidance180.touch.left >= 2560 / 2,
                "180-degree bottom-bar menu does not avoid the physical split control");

        // A changed bottom inset can remove the usable bottom bar. The reserved
        // side rail then remains the safe fallback.
        MenuSafeArea.Placement bottomInset = MenuSafeArea.place(
                2560, 1600, density, rail, 0, 0, 0, 100, false);
        assertClear(bottomInset, "bottom-inset-side-fallback");
        assertTrue(bottomInset.sideRail,
                "insufficient bottom black bar must fall back to the side rail");
        assertTrue(bottomInset.touch.bottom
                        <= 1600 - 100 - Math.round(MenuSafeArea.GAP_DP * density),
                "side fallback overlaps bottom system inset");

        MenuSafeArea.Placement shortViewport = MenuSafeArea.place(
                180, 80, density, 0, 0, 0, 0, 0, false);
        assertTrue(!shortViewport.menuVisible, "insufficient safe area must hide menu");

        // Negative controls prove the contract rejects both parts of the launcher
        // if either is moved into the game content.
        MenuSafeArea.Rect content = honor.content;
        MenuSafeArea.Rect badVisible = new MenuSafeArea.Rect(
                content.right - 1f, content.top + 20f,
                content.right + 20f, content.top + 50f);
        boolean rejectedVisible = false;
        try {
            MenuSafeArea.requireClear(content, honor.safeArea, badVisible, honor.touch);
        } catch (AssertionError expected) {
            rejectedVisible = true;
        }
        assertTrue(rejectedVisible, "overlapping visible button was accepted");

        MenuSafeArea.Rect badTouch = new MenuSafeArea.Rect(
                content.right - 1f, content.top + 20f,
                content.right + 119f, content.top + 140f);
        boolean rejectedTouch = false;
        try {
            MenuSafeArea.requireClear(content, honor.safeArea, honor.visible, badTouch);
        } catch (AssertionError expected) {
            rejectedTouch = true;
        }
        assertTrue(rejectedTouch, "overlapping touch target was accepted");

        MenuSafeArea.Rect unsafeArea = new MenuSafeArea.Rect(
                0f, 0f, honor.touch.right - 1f, 1920f);
        boolean rejectedSafeArea = false;
        try {
            MenuSafeArea.requireClear(
                    content, unsafeArea, honor.visible, honor.touch);
        } catch (AssertionError expected) {
            rejectedSafeArea = true;
        }
        assertTrue(rejectedSafeArea, "touch target entering the system safe area was accepted");

        System.out.println("MENU_SAFE_AREA_CONTRACT_OK honor="
                + honor.visible.left + "," + honor.visible.top + ","
                + honor.visible.right + "," + honor.visible.bottom
                + " touch=" + honor.touch.left + "," + honor.touch.top + ","
                + honor.touch.right + "," + honor.touch.bottom
                + " content=" + honor.content.left + "," + honor.content.top + ","
                + honor.content.right + "," + honor.content.bottom
                + " side=" + honor.sideRail
                + " bottom_side=" + tall.sideRail
                + " reverse_side=" + honor180.sideRail);
    }
}
