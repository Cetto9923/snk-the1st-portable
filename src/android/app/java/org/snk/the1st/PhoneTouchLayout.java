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
        float dp = Math.min(density, Math.min((right - left) / 700f, (bottom - top) / 265f));
        // Keep the two thumb groups within reach on taller tablets and handhelds.
        top = Math.max(top, bottom - 380f * dp);
        float margin = 12f * dp, gap = 10f * dp;
        float action = 48f * dp, pitch = action + 8f * dp;
        float actionRight = right - margin - action / 2f;
        float actionX = actionRight - pitch;
        float smallWidth = 52f * dp, smallHeight = 48f * dp;
        float shoulderWidth = 64f * dp;
        float leftShoulder = left + margin + shoulderWidth / 2f;
        float rightShoulder = right - margin - shoulderWidth / 2f;
        float upperShoulder = top + margin + smallHeight / 2f;
        float actionY = Math.max(bottom - 145f * dp,
                upperShoulder + smallHeight / 2f + gap + action / 2f + pitch);

        float leftRadius = 32f * dp, rightRadius = 28f * dp, dpadRadius = 34f * dp;
        float leftCapture = leftRadius * STICK_CAPTURE;
        float rightCapture = rightRadius * STICK_CAPTURE;
        float dpadCapture = dpadRadius * DPAD_CAPTURE;
        float leftStickX = left + margin + leftCapture;
        float leftStickY = Math.max(bottom - 145f * dp,
                upperShoulder + smallHeight / 2f + gap + leftCapture);
        float rightStickY = bottom - margin - rightCapture;
        float faceLeftX = actionRight - 2f * pitch;
        float verticalGap = Math.max(0f, rightStickY - actionY - action / 2f);
        float requiredGap = rightCapture + gap;
        float horizontalGap = (float)Math.sqrt(Math.max(0f,
                requiredGap * requiredGap - verticalGap * verticalGap));
        float rightStickX = Math.min(right - margin - rightCapture - 120f * dp,
                faceLeftX - action / 2f - horizontalGap);
        float dpadX = left + margin + shoulderWidth + 2f * gap + dpadCapture;
        float dpadY = bottom - margin - dpadCapture;
        float centerX = (left + right) / 2f;
        float systemY = bottom - margin - smallHeight / 2f;

        // The free column above the right-hand controls is also clear in a short window.
        float menuX = centerX;
        // In the order of GameActivity.TouchPad controls.
        return new PhoneTouchLayout(dp, menuX, new Control[] {
            new Control(actionRight, actionY, action, action), // A
            new Control(actionX, actionY + pitch, action, action), // B
            new Control(actionX, actionY - pitch, action, action), // X
            new Control(actionRight - 2f * pitch, actionY, action, action), // Y
            new Control(leftShoulder + shoulderWidth + gap, upperShoulder, shoulderWidth, smallHeight),
            new Control(leftShoulder, upperShoulder, shoulderWidth, smallHeight),
            new Control(rightShoulder - shoulderWidth - gap, upperShoulder, shoulderWidth, smallHeight),
            new Control(rightShoulder, upperShoulder, shoulderWidth, smallHeight),
            new Control(centerX - (smallWidth + gap) / 2f, systemY, smallWidth, smallHeight),
            new Control(centerX + (smallWidth + gap) / 2f, systemY, smallWidth, smallHeight),
            new Control(dpadX, dpadY, 2f * dpadRadius, 2f * dpadRadius),
            new Control(leftStickX, leftStickY, 2f * leftRadius, 2f * leftRadius),
            new Control(rightStickX, rightStickY, 2f * rightRadius, 2f * rightRadius),
            new Control(rightStickX - rightCapture - gap - smallWidth / 2f, rightStickY - rightCapture - gap,
                    smallWidth, smallHeight),
            new Control(leftStickX + leftCapture + gap + smallWidth / 2f, leftStickY,
                    smallWidth, smallHeight),
        });
    }
}
