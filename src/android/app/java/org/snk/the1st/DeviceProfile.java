package org.snk.the1st;

import java.util.Locale;

/**
 * Conservative preset selection; actual rendering and present rates remain separately measured.
 *
 * The profile carries the resolution tier (the short edge of the internal
 * render target) and the target frame rate. The tier decides the operation mode,
 * and the guest's render target follows from that.
 */
final class DeviceProfile {
    final String id;
    final int targetFps;
    final int targetShortEdge;

    private DeviceProfile(String id, int targetShortEdge, int targetFps) {
        this.id = id;
        this.targetShortEdge = targetShortEdge;
        this.targetFps = targetFps;
    }

    int renderTierWidth() { return targetShortEdge * 16 / 9; }

    int renderTierHeight() { return targetShortEdge; }

    boolean usesDockedRendering() {
        return targetShortEdge >= 1080;
    }

    boolean declaresSurfaceFrameRate() {
        return targetShortEdge <= 720;
    }

    int surfaceFrameRateRequest(int displayModeHz, int gameTargetFps) {
        if (displayModeHz > 0) return displayModeHz;
        return gameTargetFps > 0 ? gameTargetFps : 0;
    }

    static int formFactorWidthDp(int physicalWidth, int physicalHeight, int stableDensityDpi,
                                 int windowWidthDp) {
        if (physicalWidth <= 0 || physicalHeight <= 0 || stableDensityDpi <= 0)
            return windowWidthDp;
        return (int)Math.min(Integer.MAX_VALUE,
                (long)Math.min(physicalWidth, physicalHeight) * 160 / stableDensityDpi);
    }

    static DeviceProfile select(String soc, int smallestWidthDp, String override) {
        return select(soc, null, smallestWidthDp, override);
    }

    static DeviceProfile select(String soc, String model, int smallestWidthDp, String override) {
        String id = override == null ? "" : override.trim().toLowerCase(Locale.ROOT);
        if (id.equals("handheld_mid")) return new DeviceProfile(id, 720, 30);
        if (id.equals("tablet_sd8s")) return new DeviceProfile(id, 1080, 60);
        if (id.equals("tablet_elite")) return new DeviceProfile(id, 1080, 60);
        if (id.equals("phone_sd8g3")) return new DeviceProfile(id, 1080, 60);
        if (id.equals("phone_mid")) return new DeviceProfile(id, 1080, 60);
        if (id.equals("phone_mali")) return new DeviceProfile(id, 1080, 60);
        if (id.equals("odin_elite")) return new DeviceProfile(id, 1080, 30);

        String mod = model == null ? "" : model.trim().toLowerCase(Locale.ROOT);
        if (mod.contains("rg477m") || mod.contains("anbernic") || mod.contains("rg-477m")) {
            return new DeviceProfile("handheld_mid", 720, 30);
        }
        if (mod.contains("tb322fc") || mod.contains("y700")) {
            return new DeviceProfile("tablet_elite", 1080, 60);
        }

        String chip = soc == null ? "" : soc.trim().toLowerCase(Locale.ROOT);
        if (chip.contains("6897") || chip.contains("dimensity 8300") || chip.contains("dimensity 8200")
                || chip.contains("rg477m") || chip.equals("handheld_mid")) {
            return new DeviceProfile("handheld_mid", 720, 30);
        }

        if (chip.equals("sm8750") && smallestWidthDp >= 600) return new DeviceProfile("tablet_elite", 1080, 60);
        if (chip.equals("sm8635") && smallestWidthDp >= 600) return new DeviceProfile("tablet_sd8s", 1080, 60);
        if (chip.equals("sm8635")) return new DeviceProfile("phone_mid", 1080, 60);
        if (chip.startsWith("mt69") || chip.startsWith("kirin")) {
            return new DeviceProfile("phone_mali", 1080, 60);
        }
        if (chip.equals("sm8750") || chip.equals("sm8650") || chip.equals("sm8550")
                || chip.equals("sm8475") || chip.equals("sm8450") || chip.equals("sm7675")
                || chip.equals("sm7475")
                || (!chip.isEmpty() && !chip.equals("mt6897")
                    && !chip.equals("sm86350") && !chip.equals("sm86500") && smallestWidthDp > 0)) {
            return new DeviceProfile("phone_sd8g3", 1080, 60);
        }
        return new DeviceProfile("handheld_mid", 720, 30);
    }
}
