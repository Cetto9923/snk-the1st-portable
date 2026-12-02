package org.snk.the1st;

import java.util.Locale;

/** Conservative preset selection; actual rendering and present rates remain separately measured. */
final class DeviceProfile {
    final String id;
    final int targetFps;
    final int targetShortEdge;
    final boolean fixedPresentation;
    /** Guest 3D render height used instead of the original docked 1600x900; 0 keeps the original. */
    final int dockedRenderHeight;

    private DeviceProfile(String id, int targetShortEdge, int targetFps) {
        this(id, targetShortEdge, targetFps, false, 0);
    }

    private DeviceProfile(String id, int targetShortEdge, int targetFps, boolean fixedPresentation) {
        this(id, targetShortEdge, targetFps, fixedPresentation, 0);
    }

    private DeviceProfile(String id, int targetShortEdge, int targetFps, boolean fixedPresentation,
                          int dockedRenderHeight) {
        this.id = id;
        this.targetFps = targetFps;
        this.targetShortEdge = targetShortEdge;
        this.fixedPresentation = fixedPresentation;
        this.dockedRenderHeight = dockedRenderHeight;
    }

    int nativeRenderHeight() {
        // Zero preserves the game's original docked 1600x900 render size.
        if (dockedRenderHeight > 0) return dockedRenderHeight;
        return targetShortEdge <= 720 ? targetShortEdge : 0;
    }

    int renderTierWidth() { return targetShortEdge * 16 / 9; }

    int renderTierHeight() { return targetShortEdge; }

    boolean usesDockedRendering() {
        return targetShortEdge >= 900;
    }

    static int formFactorWidthDp(int width, int height, int densityDpi, int windowWidthDp) {
        if (width <= 0 || height <= 0 || densityDpi <= 0) return windowWidthDp;
        return (int)Math.min(Integer.MAX_VALUE, (long)Math.min(width, height) * 160 / densityDpi);
    }

    static DeviceProfile select(String soc, int smallestWidthDp, String override) {
        return select(soc, null, smallestWidthDp, 0, override);
    }

    static DeviceProfile select(String soc, String model, int smallestWidthDp, String override) {
        return select(soc, model, smallestWidthDp, 0, override);
    }

    static DeviceProfile select(String soc, String model, int smallestWidthDp,
                                int displayShortEdge, String override) {
        String id = override == null ? "" : override.trim().toLowerCase(Locale.ROOT);
        String device = model == null ? "" : model.trim().toLowerCase(Locale.ROOT);
        boolean honorGtPro = device.contains("rod2-w69");
        // 2025 年常见的 1.5K / 2K 手机面板：Honor 90 Pro 2700x1224、小米 15 3200x1440、
        // Pixel 9 Pro 2856x1280、三星 S25 2320x1080。游戏在长手机上的 16:9 内容区只有约 600-660dp 高，
        // 与 1080p 平板相差一档，因此长屏手机默认按中等画质（720）而不是锁 30 帧的 540。
        // 2025 panels are tall (Honor 90 Pro 2700x1224 ... Galaxy S25 2320x1080), so the 16:9 content is
        // only ~600-660dp of the short edge either way; picking by density avoids guessing by pixel count.
        // 2025 年常见的 1.5K / 2K 手机面板：Honor 90 Pro 2700x1224、小米 15 3200x1440、
        // Pixel 9 Pro 2856x1280、三星 S25 2320x1080。它们的物理短边都在 1080-1440，
        // 与 1600 起步的平板重叠不多，所以按物理短边 1600 区分形态，而不是写死 900。
        // 手机面板短边普遍 1080-1440 物理像素，用旧阈值 900 会把几乎所有手机判成非手机。
        // 2025 panels are physically 1080-1440 px tall on the short edge and tablets start at 1600,
        // so the old 900 px threshold excluded nearly every real phone.
        // Display must be unlocked for getRealMetrics: a locked or unknown size (0) must not change the verdict.
        boolean tallPhoneDisplay = displayShortEdge > 0 && displayShortEdge < 1600;
        if (id.equals("rg477m")) return new DeviceProfile(id, 450, 30);
        if (id.equals("handheld_mid")) return new DeviceProfile(id, 540, 30);
        if (id.equals("tablet_sd8s"))
            return new DeviceProfile(id, honorGtPro ? 1080 : 900, 60, honorGtPro);
        if (id.equals("tablet_elite")) return new DeviceProfile(id, 900, 60);
        if (id.equals("odin_elite")) return new DeviceProfile(id, 900, 30);
        if (id.equals("phone_mali")) return new DeviceProfile(id, 720, tallPhoneDisplay ? 60 : 30);
        if (id.equals("phone_adreno") || id.equals("phone_sd8g3") || id.equals("phone_mali_high"))
            return new DeviceProfile(id, 900, 60);

        if (honorGtPro) return new DeviceProfile("tablet_sd8s", 1080, 60, true, 720);
        if (device.contains("rg477m") || device.contains("rg-477m") || device.contains("anbernic"))
            return new DeviceProfile("rg477m", 450, 30);
        if (device.contains("tb322fc") || device.contains("y700"))
            return new DeviceProfile("tablet_elite", 900, 60);

        String chip = soc == null ? "" : soc.trim().toLowerCase(Locale.ROOT);
        if (chip.contains("6897") || chip.contains("dimensity 8300") || chip.contains("dimensity 8200")
                || chip.contains("rg477m"))
            return new DeviceProfile("handheld_mid", 540, 30);

        if (socMatchesFamily(chip, "sm8635") && smallestWidthDp >= 600)
            return new DeviceProfile("tablet_sd8s", 900, 60);
        if ((socMatchesFamily(chip, "sm8750") || socMatchesFamily(chip, "sm8850"))
                && smallestWidthDp >= 600)
            return new DeviceProfile("tablet_elite", 900, 60);

        int phoneHeight = displayShortEdge > 0 && displayShortEdge < 900 ? 720 : 900;
        if (socMatchesFamily(chip, "sm8650") || socMatchesFamily(chip, "sm8750")
                || socMatchesFamily(chip, "sm8850") || socMatchesFamily(chip, "sm8550")
                || socMatchesFamily(chip, "sm8635"))
            return new DeviceProfile("phone_adreno", phoneHeight, 60);
        if (socMatchesFamily(chip, "sm8475") || socMatchesFamily(chip, "sm8450")
                || socMatchesFamily(chip, "sm7675") || socMatchesFamily(chip, "sm7475"))
            return new DeviceProfile("phone_adreno", 720, tallPhoneDisplay ? 60 : 30);

        if (chip.matches(".*\\bmt69[0-9]{2}([^0-9].*)?")
                || chip.matches(".*\\bdimensity\\s*9[0-9]{3}([^0-9].*)?"))
            return new DeviceProfile("phone_mali_high", phoneHeight, 30);
        if (chip.startsWith("mt68") || chip.startsWith("mt69") || chip.startsWith("dimensity")
                || chip.startsWith("kirin"))
            return new DeviceProfile("phone_mali", 720, 30);
        return new DeviceProfile("handheld_mid", 720, tallPhoneDisplay ? 60 : 30);
    }

    private static boolean socMatchesFamily(String chip, String family) {
        if (!chip.startsWith(family)) return false;
        return chip.length() == family.length() || !Character.isDigit(chip.charAt(family.length()));
    }
}
