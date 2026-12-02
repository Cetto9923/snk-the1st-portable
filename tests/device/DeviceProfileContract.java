package org.snk.the1st;
public class DeviceProfileContract {
    private static void check(String soc, int widthDp, String override, String id, int edge, int fps) {
        DeviceProfile p = DeviceProfile.select(soc, widthDp, override);
        if (!p.id.equals(id) || p.targetShortEdge != edge || p.targetFps != fps)
            throw new AssertionError(soc + ": " + p.id);
        if (p.nativeRenderHeight() != (edge <= 720 ? edge : 0))
            throw new AssertionError("native render height " + soc);
    }

    /** 真实机型参数：smallestWidthDp 与物理短边像素分开传，避免把像素当 dp。 */
    private static void checkScreen(String soc, String model, int widthDp, int shortEdgePx,
                                    String override, String id, int edge, int fps) {
        DeviceProfile p = DeviceProfile.select(soc, model, widthDp, shortEdgePx, override);
        if (!p.id.equals(id) || p.targetShortEdge != edge || p.targetFps != fps)
            throw new AssertionError(soc + " " + model + " shortEdge=" + shortEdgePx
                    + " -> " + p.id + " edge=" + p.targetShortEdge + " fps=" + p.targetFps);
    }
    public static void main(String[] args) {
        check("SM8635", 768, "", "tablet_sd8s", 900, 60);
        check("MT6897", 420, "", "handheld_mid", 540, 30);
        check(null, 0, null, "handheld_mid", 720, 30);
        check("SM8635", 768, "handheld_mid", "handheld_mid", 540, 30);
        check("MT6897", 420, "odin_elite", "odin_elite", 900, 30);
        check("SM8635", 768, "invalid", "tablet_sd8s", 900, 60);
        check("SM8635", 420, "", "phone_adreno", 900, 60);
        check("SM86350", 768, "", "handheld_mid", 720, 30);
        check("SM8635", 0, "", "phone_adreno", 900, 60);
        check("SM8635", 420, "tablet_sd8s", "tablet_sd8s", 900, 60);
        DeviceProfile honor = DeviceProfile.select("SM8635", "HONOR ROD2-W69", 768, 1080, "");
        if (!honor.id.equals("tablet_sd8s") || honor.targetShortEdge != 1080
                || honor.targetFps != 60 || !honor.fixedPresentation
                || honor.nativeRenderHeight() != 720)
            throw new AssertionError("HONOR ROD2-W69 profile");
        DeviceProfile honorOverride = DeviceProfile.select(
                "SM8635", "HONOR ROD2-W69", 768, 1080, "tablet_sd8s");
        if (!honorOverride.id.equals("tablet_sd8s") || honorOverride.targetShortEdge != 1080
                || honorOverride.targetFps != 60 || !honorOverride.fixedPresentation)
            throw new AssertionError("HONOR ROD2-W69 override profile");
        DeviceProfile genericSm8635 = DeviceProfile.select(
                "SM8635", "Generic Tablet", 768, 1080, "");
        if (genericSm8635.fixedPresentation)
            throw new AssertionError("generic SM8635 inherited Honor presentation");
        DeviceProfile rg = DeviceProfile.select("MT6897", "RG477M", 768, "");
        if (!rg.id.equals("rg477m") || rg.targetShortEdge != 450 || rg.targetFps != 30
                || rg.nativeRenderHeight() != 450)
            throw new AssertionError("RG477M profile");
        check("MT6897", 420, "rg477m", "rg477m", 450, 30);
        for (String chip : new String[]{"SM8550", "SM8650", "SM8750", "SM8850"})
            check(chip, 420, "", "phone_adreno", 900, 60);
        for (String chip : new String[]{"SM8450", "SM8475"})
            check(chip, 420, "", "phone_adreno", 720, 30);
        // 真实屏幕参数：dp 与像素必须分开判断，否则长屏手机永远拿到 30。
        checkScreen("SM8475", "HONOR REP-AN00", 360, 1224, "", "phone_adreno", 720, 60);
        checkScreen("SM8475", "Generic", 411, 1260, "", "phone_adreno", 720, 60);
        checkScreen("SM8475", "Generic", 411, 1440, "", "phone_adreno", 720, 60);
        checkScreen("SM8475", "NoDisplay", 411, 0, "", "phone_adreno", 720, 30);
        checkScreen("SM8635", "HONOR ROD2-W69", 800, 1600, "", "tablet_sd8s", 1080, 60);   // 平板固定呈现层，不被手机规则吃掉
        checkScreen("SM8475", "Small", 320, 720, "", "phone_adreno", 720, 60);
        for (String chip : new String[]{"MT6983", "MT6985", "MT6989", "MT6991", "MT6993",
                "MediaTek MT6993", "Dimensity 9000", "Dimensity 9200+", "Dimensity 9300", "Dimensity 9400", "Dimensity 9500"})
            check(chip, 420, "", "phone_mali_high", 900, 30);
        check("SM88500", 420, "", "handheld_mid", 720, 30);
        check("Qualcomm Technologies, Inc SM8750-AB", 420, "", "handheld_mid", 720, 30);
        check("Snapdragon 8 Gen 3", 420, "", "handheld_mid", 720, 30);
        check("Snapdragon 8 Elite", 420, "", "handheld_mid", 720, 30);
        check("SM7675", 420, "", "phone_adreno", 720, 30);
        check("Dimensity 8400", 420, "", "phone_mali", 720, 30);
        DeviceProfile small = DeviceProfile.select("SM8750", "Test", 420, 720, "");
        if (small.targetShortEdge != 720 || small.targetFps != 60)
            throw new AssertionError("physical screen limit");
        if (DeviceProfile.formFactorWidthDp(1600, 2560, 320, 400) != 800
                || DeviceProfile.formFactorWidthDp(0, 0, 0, 420) != 420)
            throw new AssertionError("physical form factor");
        System.out.println("profile selection checks passed; runtime rendering not covered");
    }
}
