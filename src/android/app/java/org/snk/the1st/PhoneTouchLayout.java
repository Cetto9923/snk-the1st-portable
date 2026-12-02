package org.snk.the1st;

/** Sizing and spacing of the default virtual controller in a phone-size window. */
final class PhoneTouchLayout {
    static final float STICK_CAPTURE = 1.6f;
    static final float DPAD_CAPTURE = 1.1f;

    static final class Control {
        final float x, y, width, height;

        Control(float x, float y, float width, float height) {
            this.x = x;
            this.y = y;
            this.width = width;
            this.height = height;
        }
    }

    final float density, menuX;
    final Control[] controls;

    private PhoneTouchLayout(float density, float menuX, Control[] controls) {
        this.density = density;
        this.menuX = menuX;
        this.controls = controls;
    }

    static PhoneTouchLayout fit(float width, float height, float density, MenuSafeArea.SafeInsets insets) {
        float left = insets.left, right = width - insets.right;
        float top = insets.top, bottom = height - insets.bottom;
        if (right <= left || bottom <= top) {
            left = top = 0f;
            right = width;
            bottom = height;
        }
        // Scale together only in constrained windows, so widening one hit area never consumes its neighbor's gap.
        float dp = Math.min(density, Math.min((right - left) / 540f, (bottom - top) / 265f));
        float margin = 12f * dp, gap = 10f * dp;
        float action = 54f * dp, pitch = action + 18f * dp;
        float actionRight = right - margin - action / 2f;
        float actionBottom = bottom - margin - action / 2f;
        float actionX = actionRight - pitch, actionY = actionBottom - pitch;
        float smallWidth = 52f * dp, smallHeight = 48f * dp;
        float shoulderWidth = 64f * dp;
        float leftShoulder = left + margin + shoulderWidth / 2f;
        float rightShoulder = right - margin - shoulderWidth / 2f;
        float upperShoulder = top + margin + smallHeight / 2f;
        float lowerShoulder = upperShoulder + smallHeight + gap;

        float leftRadius = 37f * dp, rightRadius = 32f * dp, dpadRadius = 38f * dp;
        float leftCapture = leftRadius * STICK_CAPTURE;
        float rightCapture = rightRadius * STICK_CAPTURE;
        float dpadCapture = dpadRadius * DPAD_CAPTURE;
        float leftStickX = left + margin + leftCapture;
        float leftStickY = bottom - margin - leftCapture;
        float rightStickX = actionRight - 2f * pitch - action / 2f - gap - rightCapture;
        float rightStickY = bottom - 128f * dp;
        float dpadX = left + margin + shoulderWidth + 2f * gap + dpadCapture;
        float dpadY = Math.max(top + 64f * dp + dpadCapture, leftStickY - leftCapture - gap - dpadCapture);
        float centerX = (left + right) / 2f;
        float systemY = bottom - margin - smallHeight / 2f;

        // The free column above the right-hand controls is also clear in a short window.
        float menuX = (rightStickX + smallWidth / 2f + actionX - action / 2f) / 2f;
        // In the order of GameActivity.TouchPad controls.
        return new PhoneTouchLayout(dp, menuX, new Control[] {
            new Control(actionX, actionBottom, action, action), // A
            new Control(actionRight, actionY, action, action), // B
            new Control(actionRight - 2f * pitch, actionY, action, action), // X
            new Control(actionX, actionY - pitch, action, action), // Y
            new Control(leftShoulder, lowerShoulder, shoulderWidth, smallHeight),
            new Control(leftShoulder, upperShoulder, shoulderWidth, smallHeight),
            new Control(rightShoulder, lowerShoulder, shoulderWidth, smallHeight),
            new Control(rightShoulder, upperShoulder, shoulderWidth, smallHeight),
            new Control(centerX - (smallWidth + gap) / 2f, systemY, smallWidth, smallHeight),
            new Control(centerX + (smallWidth + gap) / 2f, systemY, smallWidth, smallHeight),
            new Control(dpadX, dpadY, 2f * dpadRadius, 2f * dpadRadius),
            new Control(leftStickX, leftStickY, 2f * leftRadius, 2f * leftRadius),
            new Control(rightStickX, rightStickY, 2f * rightRadius, 2f * rightRadius),
            new Control(rightStickX, rightStickY - rightCapture - gap - smallHeight / 2f,
                    smallWidth, smallHeight),
            new Control(leftStickX + leftCapture + gap + smallWidth / 2f, leftStickY,
                    smallWidth, smallHeight),
        });
    }
}
