package org.snk.the1st;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Insets;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.RectF;
import android.hardware.input.InputManager;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.Scanner;

/**
 * Game window form only.
 *
 * The Activity owns a SurfaceView and hands the platform window of that
 * SurfaceView to the native holder. Nothing is rendered into it, no input is
 * consumed and no guest module runs here: this Activity exists so the runtime
 * can obtain a real, presentable window.
 */
public final class GameActivity extends Activity implements SurfaceHolder.Callback, Runnable, DataBundleInstaller.Listener {
    private static final String TAG = "SNK-GameWindow";
    private SurfaceView surface_view;
    private DisplaySnapshot display_snapshot;
    private boolean resumed;
    private boolean padConnected;
    private long padButtons, axisButtons;
    private int padLx, padLy, padRx, padRy;
    private int menuConfirmKey = -1, menuStickX, menuStickY;
    // Virtual (on-screen) pad state; merged with the physical pad in publishPad().
    private long touchButtons;
    private int touchLx, touchLy, touchRx, touchRy;
    private TouchPad touchPad;
    private AlertDialog saveCardsDialog;
    private AlertDialog softKeyboardDialog;
    private long softKeyboardRequestId;
    private InputManager inputManager;
    private FrameLayout rootLayout;
    private LinearLayout setupView;
    private TextView setupText;
    private DataBundleInstaller dataInstaller;
    private Button importButton, storageButton, recoverButton, cancelButton;
    // One immutable root for the runtime, export, restore and quick-save.
    private static volatile File guestSaveExportRoot;
    private static final int PICK_DATA_BUNDLE = 4701;
    private static final GuestStartState GUEST_START = new GuestStartState();
    private static int runningRenderHeight;
    private boolean guestStarted, guestStartFailed, surfaceReady;
    private int guestTerminalState;
    private static WeakReference<GameActivity> currentActivity = new WeakReference<GameActivity>(null);
    private static WeakReference<GameActivity> surfaceOwner = new WeakReference<GameActivity>(null);
    private DeviceProfile selectedDeviceProfile;
    private AudioManager audioManager;
    private final AudioDeviceCallback audioCallback = new GameAudioDeviceCallback();
    private final Handler guestWatchHandler = new Handler(Looper.getMainLooper());
    private final Runnable guestWatch = new GuestWatch(this);
    private boolean fpsVisible;
    private boolean reverseLandscape;
    private String fpsLabel = "FPS …";
    private final FrameRateSampler frameRate = new FrameRateSampler();
    private final Runnable fpsUpdate = new FpsUpdate(this);
    private final TouchPadShortcut padShortcut = new TouchPadShortcut();
    private final Runnable padShortcutDispatch = new PadShortcutDispatch(this);

    static final class FrameRateSampler {
        private long previousFrames = -1, previousMillis;
        void reset() { previousFrames = -1; }
        double sample(long frames, long millis) {
            long deltaFrames = frames - previousFrames;
            long deltaMillis = millis - previousMillis;
            boolean valid = previousFrames >= 0 && frames >= previousFrames && deltaMillis > 0;
            previousFrames = frames;
            previousMillis = millis;
            return valid ? deltaFrames * 1000.0 / deltaMillis : Double.NaN;
        }
    }

    private static final class FpsUpdate implements Runnable {
        private final GameActivity owner;
        FpsUpdate(GameActivity owner) { this.owner = owner; }
        @Override public void run() {
            if (!owner.fpsVisible || !owner.resumed) return;
            double fps = owner.frameRate.sample(GameWindowNative.presentedFrames(), SystemClock.elapsedRealtime());
            owner.fpsLabel = Double.isNaN(fps) ? "FPS …"
                    : String.format(Locale.ROOT, "FPS %.1f", fps);
            if (owner.touchPad != null) owner.touchPad.invalidate();
            owner.guestWatchHandler.postDelayed(this, 1000);
        }
    }

    private void startFpsMonitor() {
        guestWatchHandler.removeCallbacks(fpsUpdate);
        frameRate.reset();
        if (fpsVisible && resumed) guestWatchHandler.post(fpsUpdate);
    }

    private void toggleFpsOverlay() {
        fpsVisible = !fpsVisible;
        getPreferences(MODE_PRIVATE).edit().putBoolean("show_fps", fpsVisible).apply();
        startFpsMonitor();
        if (touchPad != null) touchPad.invalidate();
        Log.i(TAG, "fps_overlay enabled=" + fpsVisible);
    }

    private void restoreScreenOrientation() {
        reverseLandscape = getPreferences(MODE_PRIVATE).getBoolean("reverse_landscape", false);
        applyScreenOrientation();
    }

    private void applyScreenOrientation() {
        // SNK expects a 16:9 landscape viewport; keep sensorLandscape so portrait never breaks rendering.
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
        GameWindowNative.setReverseLandscape(reverseLandscape);
        if (rootLayout != null) rootLayout.setRotation(reverseLandscape ? 180f : 0f);
        if (touchPad != null) touchPad.onDisplayGeometryChanged();
    }

    private void rotateScreen() {
        reverseLandscape = !reverseLandscape;
        getPreferences(MODE_PRIVATE).edit().putBoolean("reverse_landscape", reverseLandscape).apply();
        applyScreenOrientation();
        Log.i(TAG, "screen_orientation reverse_landscape=" + reverseLandscape);
    }

    private void showCheats() {
        String directory = resolveGameDir();
        CheatMenu.show(this, directory == null ? null : new File(directory, "main.nso"));
    }

    private static final class GameAudioDeviceCallback extends AudioDeviceCallback {
        @Override public void onAudioDevicesAdded(AudioDeviceInfo[] devices) { GameWindowNative.audioDevicesChanged(); }
        @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] devices) { GameWindowNative.audioDevicesChanged(); }
    }

    private void publishPad() {
        boolean touchOn = touchPad != null && touchPad.shown;
        if (touchPad != null && touchPad.menuOpen) {
            GameWindowNative.setPadState(padConnected || touchOn, 0L, 0, 0, 0, 0);
            return;
        }
        GameWindowNative.setPadState(padConnected || touchOn || true,
                padButtons | axisButtons | touchButtons | padShortcut.buttons,
                touchLx != 0 ? touchLx : padLx, touchLy != 0 ? touchLy : padLy,
                touchRx != 0 ? touchRx : padRx, touchRy != 0 ? touchRy : padRy);
    }

    private void discoverPad() {
        padConnected = false;
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device != null && ((device.getSources() & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (device.getSources() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)) {
                padConnected = true;
                Log.i(TAG, "game_input device=" + device.getName() + " id=" + id);
                break;
            }
        }
        if (!padConnected) {
            padShortcut.reset();
            guestWatchHandler.removeCallbacks(padShortcutDispatch);
        }
        updateTouchPadVisibility();
        publishPad();
    }

    /** Marker files/touch-pad: "1" always show the virtual pad, "0" never show it, absent = auto. */
    private int touchPadMarker() {
        try {
            File dir = getExternalFilesDir(null);
            if (dir == null) return -1;
            File f = new File(dir, "touch-pad");
            if (!f.exists()) return -1;
            FileInputStream in = new FileInputStream(f);
            try { int c = in.read(); return c == '1' ? 1 : c == '0' ? 0 : -1; } finally { in.close(); }
        } catch (Exception e) {
            return -1;
        }
    }

    private void updateTouchPadVisibility() {
        if (touchPad == null) return;
        int marker = touchPadMarker();
        boolean show = marker == 1 || (marker < 0 && !padConnected);
        touchPad.setShown(show);
        Log.i(TAG, "game_input touch_pad=" + (show ? "shown" : "hidden") + " marker=" + marker + " physical_pad=" + padConnected);
    }

    /** Flip the virtual pad and remember the choice in files/touch-pad ('1' / '0'). */
    void userToggleTouchPad() {
        if (touchPad == null) return;
        boolean now = !touchPad.shown;
        touchPad.setShown(now);
        try {
            File dir = getExternalFilesDir(null);
            if (dir != null) {
                FileOutputStream o = new FileOutputStream(new File(dir, "touch-pad"));
                o.write(now ? '1' : '0');
                o.close();
            }
        } catch (Exception e) {
            Log.w(TAG, "game_input touch_pad marker write failed: " + e.getMessage());
        }
        publishPad();
        Log.i(TAG, "game_input touch_pad=" + (now ? "shown" : "hidden") + " by_user=1");
    }

    private final PadDeviceListener deviceListener = new PadDeviceListener(this);
    private final PadBroadcastReceiver padReceiver = new PadBroadcastReceiver(this);

    private static final class PadReleaseTask implements Runnable {
        private final GameActivity owner;
        private final long mask;
        PadReleaseTask(GameActivity owner, long mask) { this.owner = owner; this.mask = mask; }
        @Override public void run() {
            owner.padButtons &= ~mask;
            owner.publishPad();
            Log.i(TAG, "game_input broadcast released mask=0x" + Long.toHexString(mask));
        }
    }

    private static final class PadBroadcastReceiver extends BroadcastReceiver {
        private final GameActivity owner;
        PadBroadcastReceiver(GameActivity owner) { this.owner = owner; }
        @Override public void onReceive(Context context, Intent intent) {
            int key = intent.getIntExtra("key", -1);
            int bit = intent.getIntExtra("bit", -1);
            int holdMs = intent.getIntExtra("hold_ms", 300);
            if (key >= 0) bit = buttonBit(key);
            if (bit >= 0) {
                final long mask = 1L << bit;
                owner.padButtons |= mask;
                owner.publishPad();
                Log.i(TAG, "game_input broadcast pressed bit=" + bit + " hold_ms=" + holdMs);
                new Handler(Looper.getMainLooper()).postDelayed(new PadReleaseTask(owner, mask), holdMs);
            }
        }
    }

    // Static named class: d8 in older build tools rejects anonymous / inner listener classes here.
    private static final class PadDeviceListener implements InputManager.InputDeviceListener {
        private final GameActivity owner;
        PadDeviceListener(GameActivity owner) { this.owner = owner; }
        @Override public void onInputDeviceAdded(int id) { owner.discoverPad(); }
        @Override public void onInputDeviceRemoved(int id) { owner.discoverPad(); }
        @Override public void onInputDeviceChanged(int id) { owner.discoverPad(); }
    }

    /** Reserve a short window for the physical +/- chord before forwarding a single key. */
    private static final class TouchPadShortcut {
        static final long PLUS = 1L << 10, MINUS = 1L << 11, BOTH = PLUS | MINUS;
        static final long CHORD_MS = 160, TAP_MS = 160;
        long held, buttons, pending, deadline = Long.MAX_VALUE;
        boolean consumed;

        boolean key(int bit, boolean down, long now) {
            flush(now);
            long button = 1L << bit;
            if (down) {
                if ((held & button) != 0) return false;
                held |= button;
                if (consumed) return false;
                if (held == BOTH && buttons == 0 && pending != 0) {
                    consumed = true;
                    pending = 0;
                    deadline = Long.MAX_VALUE;
                    return true;
                }
                if (buttons != 0) buttons |= button;
                else {
                    pending |= button;
                    deadline = now + CHORD_MS;
                }
            } else {
                if ((held & button) == 0) return false;
                held &= ~button;
                if (consumed) {
                    if (held == 0) consumed = false;
                    return false;
                }
                pending &= ~button;
                buttons |= button;
                deadline = now + TAP_MS;
            }
            return false;
        }

        void flush(long now) {
            if (now < deadline) return;
            buttons = held;
            pending = 0;
            deadline = Long.MAX_VALUE;
        }

        void reset() {
            held = buttons = pending = 0;
            deadline = Long.MAX_VALUE;
            consumed = false;
        }
    }

    private static final class PadShortcutDispatch implements Runnable {
        private final GameActivity owner;
        PadShortcutDispatch(GameActivity owner) { this.owner = owner; }
        @Override public void run() {
            owner.padShortcut.flush(SystemClock.uptimeMillis());
            owner.publishPad();
        }
    }

    private static int buttonBit(int key) {
        switch (key) {
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_SPACE:
                return 0;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_ESCAPE:
                return 1;
            case KeyEvent.KEYCODE_BUTTON_Y: return 3;
            case KeyEvent.KEYCODE_BUTTON_X: return 2;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return 4;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return 5;
            case KeyEvent.KEYCODE_BUTTON_L1: return 6;
            case KeyEvent.KEYCODE_BUTTON_R1: return 7;
            case KeyEvent.KEYCODE_BUTTON_L2: return 8;
            case KeyEvent.KEYCODE_BUTTON_R2: return 9;
            case KeyEvent.KEYCODE_BUTTON_START: return 10;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return 11;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 12;
            case KeyEvent.KEYCODE_DPAD_UP: return 13;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 14;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 15;
            default: return -1;
        }
    }

    private void clearPhysicalInputs() {
        padButtons = axisButtons = 0;
        padLx = padLy = padRx = padRy = 0;
        menuConfirmKey = -1;
        menuStickX = 0;
        menuStickY = 0;
    }

    private void toggleMenuFromShortcut() {
        if (touchPad == null) return;
        clearPhysicalInputs();
        if (touchPad.menuOpen) touchPad.closeMenu();
        else touchPad.openMenu();
        publishPad();
    }

    private static int menuAxisDir(float v) {
        return v >= 0.5f ? 1 : v <= -0.5f ? -1 : 0;
    }

    private boolean handleOverlayMenuKey(KeyEvent event) {
        if (event.isSystem()) return super.dispatchKeyEvent(event);
        int code = event.getKeyCode();
        int action = event.getAction();
        if (code == KeyEvent.KEYCODE_DPAD_LEFT || code == KeyEvent.KEYCODE_DPAD_RIGHT
                || code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN) {
            if (action == KeyEvent.ACTION_DOWN) {
                int dx = code == KeyEvent.KEYCODE_DPAD_LEFT ? -1 : code == KeyEvent.KEYCODE_DPAD_RIGHT ? 1 : 0;
                int dy = code == KeyEvent.KEYCODE_DPAD_UP ? -1 : code == KeyEvent.KEYCODE_DPAD_DOWN ? 1 : 0;
                touchPad.moveMenuSelection(dx, dy);
            }
            return true;
        }
        if (code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_DPAD_CENTER
                || code == KeyEvent.KEYCODE_ENTER) {
            if (action == KeyEvent.ACTION_DOWN) {
                if (event.getRepeatCount() == 0) menuConfirmKey = code;
            } else if (action == KeyEvent.ACTION_UP && menuConfirmKey == code) {
                clearPhysicalInputs();
                touchPad.activateSelectedMenuItem();
                publishPad();
            }
            return true;
        }
        if (code == KeyEvent.KEYCODE_BUTTON_B || code == KeyEvent.KEYCODE_BACK) {
            if (action == KeyEvent.ACTION_DOWN) {
                if (event.getRepeatCount() == 0) menuConfirmKey = code;
            } else if (action == KeyEvent.ACTION_UP && (menuConfirmKey == code || code == KeyEvent.KEYCODE_BACK)) {
                clearPhysicalInputs();
                touchPad.closeMenu();
                publishPad();
            }
            return true;
        }
        if (buttonBit(code) >= 0) return true;
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (!guestStarted && dataInstaller != null && dataInstaller.managed) return super.dispatchKeyEvent(event);
        int bit = buttonBit(event.getKeyCode());
        if (bit == 10 || bit == 11) {
            if (event.getAction() != KeyEvent.ACTION_DOWN && event.getAction() != KeyEvent.ACTION_UP)
                return super.dispatchKeyEvent(event);
            long now = SystemClock.uptimeMillis();
            boolean toggle = padShortcut.key(bit, event.getAction() == KeyEvent.ACTION_DOWN, now);
            guestWatchHandler.removeCallbacks(padShortcutDispatch);
            if (padShortcut.deadline != Long.MAX_VALUE)
                guestWatchHandler.postDelayed(padShortcutDispatch, Math.max(0, padShortcut.deadline - now));
            publishPad();
            if (toggle) {
                toggleMenuFromShortcut();
                Log.i(TAG, "game_input pad_shortcut toggled menu=" + (touchPad != null && touchPad.menuOpen));
            }
            return true;
        }
        if (touchPad != null && touchPad.menuOpen) return handleOverlayMenuKey(event);
        if (bit < 0) return super.dispatchKeyEvent(event);
        if (event.getAction() == KeyEvent.ACTION_DOWN) padButtons |= 1L << bit;
        else if (event.getAction() == KeyEvent.ACTION_UP) padButtons &= ~(1L << bit);
        else return super.dispatchKeyEvent(event);
        publishPad();
        Log.i(TAG, "game_input key=" + event.getKeyCode() + " action=" + event.getAction() + " nvn_bit=" + bit);
        return true;
    }

    private static int stick(MotionEvent event, int axis) {
        float value = event.getAxisValue(axis);
        InputDevice device = event.getDevice();
        InputDevice.MotionRange range = device == null ? null : device.getMotionRange(axis, event.getSource());
        if (range != null && Math.abs(value) <= range.getFlat()) value = 0;
        else if (range == null && Math.abs(value) < 0.1f) value = 0;
        return Math.round(Math.max(-1f, Math.min(1f, value)) * 32767f);
    }

    private static boolean hasAxis(InputDevice device, int source, int axis) {
        return device != null && device.getMotionRange(axis, source) != null;
    }

    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        if ((event.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK
                || event.getAction() != MotionEvent.ACTION_MOVE) return super.onGenericMotionEvent(event);
        if (touchPad != null && touchPad.menuOpen) {
            int hatX = menuAxisDir(event.getAxisValue(MotionEvent.AXIS_HAT_X));
            int hatY = menuAxisDir(event.getAxisValue(MotionEvent.AXIS_HAT_Y));
            int ax = menuAxisDir(event.getAxisValue(MotionEvent.AXIS_X));
            int ay = menuAxisDir(event.getAxisValue(MotionEvent.AXIS_Y));
            int nx = hatX != 0 ? hatX : ax;
            int ny = hatY != 0 ? hatY : ay;
            if (nx != menuStickX) {
                if (nx != 0) touchPad.moveMenuSelection(nx, 0);
                menuStickX = nx;
            }
            if (ny != menuStickY) {
                if (ny != 0) touchPad.moveMenuSelection(0, ny);
                menuStickY = ny;
            }
            publishPad();
            return true;
        }
        InputDevice dev = event.getDevice();
        int src = event.getSource();
        int rxAxis, ryAxis, ltAxis, rtAxis;
        if (hasAxis(dev, src, MotionEvent.AXIS_RX) && hasAxis(dev, src, MotionEvent.AXIS_RY)) {
            rxAxis = MotionEvent.AXIS_RX; ryAxis = MotionEvent.AXIS_RY;
            if (hasAxis(dev, src, MotionEvent.AXIS_Z) && hasAxis(dev, src, MotionEvent.AXIS_RZ)) { ltAxis = MotionEvent.AXIS_Z; rtAxis = MotionEvent.AXIS_RZ; }
            else if (hasAxis(dev, src, MotionEvent.AXIS_BRAKE) && hasAxis(dev, src, MotionEvent.AXIS_GAS)) { ltAxis = MotionEvent.AXIS_BRAKE; rtAxis = MotionEvent.AXIS_GAS; }
            else { ltAxis = MotionEvent.AXIS_LTRIGGER; rtAxis = MotionEvent.AXIS_RTRIGGER; }
        } else {
            rxAxis = MotionEvent.AXIS_Z; ryAxis = MotionEvent.AXIS_RZ;
            if (hasAxis(dev, src, MotionEvent.AXIS_LTRIGGER) && hasAxis(dev, src, MotionEvent.AXIS_RTRIGGER)) { ltAxis = MotionEvent.AXIS_LTRIGGER; rtAxis = MotionEvent.AXIS_RTRIGGER; }
            else if (hasAxis(dev, src, MotionEvent.AXIS_BRAKE) && hasAxis(dev, src, MotionEvent.AXIS_GAS)) { ltAxis = MotionEvent.AXIS_BRAKE; rtAxis = MotionEvent.AXIS_GAS; }
            else { ltAxis = MotionEvent.AXIS_LTRIGGER; rtAxis = MotionEvent.AXIS_RTRIGGER; }
        }
        padLx = stick(event, MotionEvent.AXIS_X); padLy = -stick(event, MotionEvent.AXIS_Y);
        padRx = stick(event, rxAxis); padRy = -stick(event, ryAxis);
        axisButtons = 0;
        float hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X), hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
        if (hatX < -0.5f) axisButtons |= 1L << 12;
        if (hatY < -0.5f) axisButtons |= 1L << 13;
        if (hatX > 0.5f) axisButtons |= 1L << 14;
        if (hatY > 0.5f) axisButtons |= 1L << 15;
        if (event.getAxisValue(ltAxis) > 0.5f) axisButtons |= 1L << 8;
        if (event.getAxisValue(rtAxis) > 0.5f) axisButtons |= 1L << 9;
        publishPad();
        return true;
    }

    private static final class TouchPad extends View {
        private static final int T_BTN = 0, T_STICK = 1, T_DPAD = 2;
        private static final int LEGACY_LAYOUT = 0, COMPACT_LAYOUT = 2, PHONE_LAYOUT = 3;
        // 2: positions are fractions of the window but were computed inside the 16:9 content rectangle.
        private static final int CFG_VERSION = 2;
        private static final class Ctl {
            final String name; final int type; final int bit; final float hw, hh;
            float fx, fy, baseHalfWidth, baseHalfHeight, scale = 1f; boolean visible = true;
            Ctl(String n, int t, int b, float hw, float hh) { name = n; type = t; bit = b; this.hw = hw; this.hh = hh; }
        }
        private final GameActivity owner;
        boolean shown;
        private boolean editing, menuOpen;
        private float opacity = 1f;
        private int selected = -1, dragMode, menuSelected;
        private float dragDx, dragDy;
        private final RectF panel = new RectF(), opTrack = new RectF(), scTrack = new RectF();
        private final RectF menuBtn = new RectF(), menuHitTarget = new RectF();
        private final RectF btnReset = new RectF(), btnDone = new RectF(), btnVisibility = new RectF(), btnSelectedVisibility = new RectF();
        private final RectF menuPanel = new RectF();
        private final RectF[] menuItems = new RectF[15];
        private int lsId = -1, rsId = -1, menuId = -1;
        private int r3Id = -1, l3Id = -1;
        private float u, controlUnit, menuUnit, vw, vh, lsKx, lsKy, rsKx, rsKy;
        private int controlLayout;
        private PhoneTouchLayout phoneLayout;
        private boolean hasCustomLayout;
        private int safeInsetLeft, safeInsetRight, safeInsetTop, safeInsetBottom;
        // 游戏内容区（16:9 居中）。横屏长手机左右有黑边、竖屏录制上下有黑边，按钮若按整窗布局就会跑进黑边。
        // The 16:9 game area. A long phone has side bars in landscape, a tall one has top/bottom bars;
        // laying controls out against the whole window put them in the bars, which is what the player saw.
        private float contentLeft, contentTop, contentWidth, contentHeight;
        private final Ctl[] ctls = new Ctl[15];
        private long pressed;
        private final Paint line = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);

        TouchPad(GameActivity owner) {
            super(owner);
            this.owner = owner;
            line.setStyle(Paint.Style.STROKE); line.setStrokeWidth(3f);
            fill.setStyle(Paint.Style.FILL);
            text.setTextAlign(Paint.Align.CENTER);
            ctls[0] = new Ctl("A", T_BTN, 0, 0.60f, 0.60f);
            ctls[1] = new Ctl("B", T_BTN, 1, 0.60f, 0.60f);
            ctls[2] = new Ctl("X", T_BTN, 2, 0.60f, 0.60f);
            ctls[3] = new Ctl("Y", T_BTN, 3, 0.60f, 0.60f);
            ctls[4] = new Ctl("L1", T_BTN, 6, 1.6f, 0.6f);
            ctls[5] = new Ctl("L2", T_BTN, 8, 1.6f, 0.6f);
            ctls[6] = new Ctl("R1", T_BTN, 7, 1.6f, 0.6f);
            ctls[7] = new Ctl("R2", T_BTN, 9, 1.6f, 0.6f);
            ctls[8] = new Ctl("-", T_BTN, 11, 1.1f, 0.55f);
            ctls[9] = new Ctl("+", T_BTN, 10, 1.1f, 0.55f);
            ctls[10] = new Ctl("DPAD", T_DPAD, -1, 1.6f, 1.6f);
            ctls[11] = new Ctl("LS", T_STICK, -1, 1.9f, 1.9f);
            ctls[12] = new Ctl("RS", T_STICK, -1, 1.5f, 1.5f);
            ctls[13] = new Ctl("R3", T_BTN, 5, 0.8f, 0.55f);
            ctls[14] = new Ctl("L3", T_BTN, 4, 0.8f, 0.55f);
            for (int i = 0; i < menuItems.length; i++) menuItems[i] = new RectF();
            setContentDescription("游戏功能菜单");
            setFocusable(false);
        }

        void setShown(boolean s) {
            shown = s;
            if (!s) { editing = false; clearInput(); }
            invalidate();
        }

        private void clearInput() {
            lsId = rsId = r3Id = l3Id = -1; pressed = 0; dragMode = 0;
            boolean hadInput = owner.touchButtons != 0 || owner.touchLx != 0 ||
                    owner.touchLy != 0 || owner.touchRx != 0 || owner.touchRy != 0;
            owner.touchButtons = 0; owner.touchLx = owner.touchLy = owner.touchRx = owner.touchRy = 0;
            if (hadInput) owner.publishPad();
        }

        private float cxOf(Ctl c) { return c.fx * vw; }
        private float cyOf(Ctl c) { return c.fy * vh; }
        private float hwOf(Ctl c) { return c.baseHalfWidth * c.scale; }
        private float hhOf(Ctl c) { return c.baseHalfHeight * c.scale; }
        private void place(int i, float px, float py, float sc) { ctls[i].fx = px / vw; ctls[i].fy = py / vh; ctls[i].scale = sc; }

        private boolean tabletSize(float density) {
            return Math.min(vw, vh) >= 600f * density;
        }

        private void computeContent() {
            contentLeft = contentTop = 0f; contentWidth = vw; contentHeight = vh;
            if (vw <= 0f || vh <= 0f) return;
            int cw = MenuSafeArea.fitWidth((int) vw, (int) vh);
            int ch = MenuSafeArea.fitHeight(cw);
            if (cw <= 0 || ch <= 0) return;
            contentLeft = (vw - cw) / 2f; contentTop = (vh - ch) / 2f;
            contentWidth = cw; contentHeight = ch;
        }

        private void defaults() {
            float density = getResources().getDisplayMetrics().density;
            opacity = 1f;
            for (Ctl c : ctls) c.visible = true;
            controlLayout = tabletSize(density) ? COMPACT_LAYOUT : PHONE_LAYOUT;
            applyControlLayout(density, true);
        }

        private void applyControlLayout(float density, boolean defaultPositions) {
            if (controlLayout == PHONE_LAYOUT) {
                phoneLayout = PhoneTouchLayout.fit(contentWidth, contentHeight, density, mappedInsets());
                controlUnit = 26f * phoneLayout.density;
                for (int i = 0; i < ctls.length; i++) {
                    Ctl ctl = ctls[i];
                    PhoneTouchLayout.Control target = phoneLayout.controls[i];
                    ctl.baseHalfWidth = target.width / 2f;
                    ctl.baseHalfHeight = target.height / 2f;
                    if (defaultPositions) place(i, contentLeft + target.x, contentTop + target.y, 1f);
                }
                return;
            }
            controlUnit = controlLayout == COMPACT_LAYOUT ? Math.min(u, 36f * density) : u;
            for (Ctl ctl : ctls) {
                ctl.baseHalfWidth = ctl.hw * controlUnit;
                ctl.baseHalfHeight = ctl.hh * controlUnit;
            }
            if (defaultPositions && controlLayout == COMPACT_LAYOUT) compactDefaults();
        }

        private void compactDefaults() {
            MenuSafeArea.SafeInsets insets = mappedInsets();
            float x = controlUnit;
            float left = contentLeft + insets.left, right = contentLeft + contentWidth - insets.right;
            float top = contentTop + insets.top, bottom = contentTop + contentHeight - insets.bottom;
            float shoulderTop = top + (bottom - top) * 0.18f;
            float shoulderLower = shoulderTop + 1.35f * x;

            float actionsX = right - 2.8f * x, actionsY = bottom - 2.65f * x;
            float gap = 1.40f * x;
            place(0, actionsX, actionsY + gap, 1.12f);
            place(1, actionsX + gap, actionsY, 1.12f);
            place(2, actionsX - gap, actionsY, 1.12f);
            place(3, actionsX, actionsY - gap, 1.12f);
            place(4, left + 1.60f * x, shoulderLower, 0.70f);
            place(5, left + 1.60f * x, shoulderTop, 0.70f);
            place(6, right - 1.60f * x, shoulderLower, 0.70f);
            place(7, right - 1.60f * x, shoulderTop, 0.70f);

            float centerX = (left + right) * 0.5f;
            place(8, centerX - 0.90f * x, bottom - 0.65f * x, 0.68f);
            place(9, centerX + 0.90f * x, bottom - 0.65f * x, 0.68f);
            place(10, left + 1.70f * x, bottom - 6.45f * x, 0.78f);
            place(11, left + 2.55f * x, bottom - 2.40f * x, 0.79f);
            place(12, right - 6.10f * x, bottom - 5.05f * x, 0.84f);
            place(13, right - 6.10f * x, bottom - 7.80f * x, 0.86f);
            place(14, left + 5.85f * x, bottom - 2.40f * x, 0.86f);
        }

        @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
            // Content first: u, the layouts and the menu all describe the 16:9 area.
            vw = w; vh = h;
            if (w <= 0 || h <= 0) return;
            computeContent();
            u = Math.min(contentWidth, contentHeight) / 15f;
            defaults();
            hasCustomLayout = false;
            loadConfig();
            updateMenuGeometry();
            menuUnit = Math.min(u, 40f * getResources().getDisplayMetrics().density);
            float pw = Math.min(0.46f * w, 18f * u), ph = 8.2f * u;
            panel.set(w / 2f - pw / 2f, h / 2f - ph / 2f, w / 2f + pw / 2f, h / 2f + ph / 2f);
            opTrack.set(panel.left + 4.2f * u, panel.top + 2.6f * u - 0.15f * u, panel.right - 1.0f * u, panel.top + 2.6f * u + 0.15f * u);
            scTrack.set(opTrack.left, panel.top + 4.3f * u - 0.15f * u, opTrack.right, panel.top + 4.3f * u + 0.15f * u);
            float left = panel.left + 0.7f * u, right = panel.right - 0.7f * u;
            float gap = 0.4f * u, mid = panel.centerX();
            float top = panel.top + 5.15f * u, bh = 0.8f * u;
            btnSelectedVisibility.set(left, top, mid - gap / 2f, top + bh);
            btnVisibility.set(mid + gap / 2f, top, right, top + bh);
            top += 1.05f * u;
            btnReset.set(left, top, mid - gap / 2f, top + bh);
            btnDone.set(mid + gap / 2f, top, right, top + bh);
            float mw = Math.min(0.76f * w, 18f * menuUnit), mh = Math.min(11.4f * menuUnit, 0.84f * h);
            menuPanel.set(w / 2f - mw / 2f, h / 2f - mh / 2f, w / 2f + mw / 2f, h / 2f + mh / 2f);
            int rows = (menuItems.length + 1) / 2;
            float spacing = (mh - 1.6f * menuUnit) / rows;
            float iw = (mw - 2.0f * menuUnit) / 2f;
            float ih = spacing - 0.25f * menuUnit;
            for (int i = 0; i < menuItems.length; i++) {
                float ix = menuPanel.left + 0.7f * menuUnit + (i % 2) * (iw + 0.6f * menuUnit);
                float iy = menuPanel.top + 0.55f * menuUnit + (i / 2) * spacing;
                menuItems[i].set(ix, iy, ix + iw, iy + ih);
            }
        }

        @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
            int left = 0, top = 0, right = 0, bottom = 0;
            if (Build.VERSION.SDK_INT >= 30) {
                Insets reserved = insets.getInsetsIgnoringVisibility(WindowInsets.Type.systemGestures()
                        | WindowInsets.Type.navigationBars());
                Insets bars = insets.getInsets(WindowInsets.Type.statusBars() | WindowInsets.Type.captionBar());
                Insets cutout = insets.getInsetsIgnoringVisibility(WindowInsets.Type.displayCutout());
                left = Math.max(reserved.left, Math.max(bars.left, cutout.left));
                top = Math.max(reserved.top, Math.max(bars.top, cutout.top));
                right = Math.max(reserved.right, Math.max(bars.right, cutout.right));
                bottom = Math.max(reserved.bottom, Math.max(bars.bottom, cutout.bottom));
            } else {
                if (Build.VERSION.SDK_INT >= 29) {
                    Insets gestures = insets.getSystemGestureInsets();
                    left = Math.max(left, gestures.left);
                    top = Math.max(top, gestures.top);
                    right = Math.max(right, gestures.right);
                    bottom = Math.max(bottom, gestures.bottom);
                }
                left = Math.max(left, insets.getStableInsetLeft());
                top = Math.max(top, insets.getSystemWindowInsetTop());
                right = Math.max(right, insets.getStableInsetRight());
                bottom = Math.max(bottom, insets.getStableInsetBottom());
                if (Build.VERSION.SDK_INT >= 28 && insets.getDisplayCutout() != null) {
                    left = Math.max(left, insets.getDisplayCutout().getSafeInsetLeft());
                    top = Math.max(top, insets.getDisplayCutout().getSafeInsetTop());
                    right = Math.max(right, insets.getDisplayCutout().getSafeInsetRight());
                    bottom = Math.max(bottom, insets.getDisplayCutout().getSafeInsetBottom());
                }
            }
            if (left != safeInsetLeft || top != safeInsetTop ||
                    right != safeInsetRight || bottom != safeInsetBottom) {
                safeInsetLeft = left;
                safeInsetTop = top;
                safeInsetRight = right;
                safeInsetBottom = bottom;
                onDisplayGeometryChanged();
            }
            return super.onApplyWindowInsets(insets);
        }

        private MenuSafeArea.SafeInsets mappedInsets() {
            return MenuSafeArea.mapInsets(safeInsetLeft, safeInsetTop, safeInsetRight,
                    safeInsetBottom, owner.reverseLandscape);
        }

        void onDisplayGeometryChanged() {
            if (vw <= 0f || vh <= 0f) return;
            if (!editing && !hasCustomLayout) {
                clearInput();
                defaults();
            } else if (controlLayout == PHONE_LAYOUT) {
                applyControlLayout(getResources().getDisplayMetrics().density, false);
            }
            updateMenuGeometry();
            invalidate();
        }

        private void updateMenuGeometry() {
            float density = getResources().getDisplayMetrics().density;
            // On phones keep the launcher above the gameplay controls in both orientations.
            boolean keepPhysicalCorner = owner.reverseLandscape && tabletSize(density);
            float menuX = controlLayout == PHONE_LAYOUT ? phoneLayout.menuX : Float.NaN;
            float menuDensity = controlLayout == PHONE_LAYOUT ? phoneLayout.density : density;
            MenuSafeArea.Placement placement = MenuSafeArea.place((int)vw, (int)vh,
                    menuDensity, mappedInsets(), keepPhysicalCorner, menuX);
            MenuSafeArea.Rect visible = placement.visible;
            MenuSafeArea.Rect touch = placement.touch;
            menuBtn.set(visible.left, visible.top, visible.right, visible.bottom);
            menuHitTarget.set(touch.left, touch.top, touch.right, touch.bottom);
        }

        private File cfgFile() { File d = owner.getExternalFilesDir(null); return d == null ? null : new File(d, "touch-pad.cfg"); }

        private void saveConfig() {
            try {
                File f = cfgFile(); if (f == null) return;
                StringBuilder sb = new StringBuilder();
                sb.append("cfg-version ").append(CFG_VERSION).append('\n');
                if (controlLayout != LEGACY_LAYOUT) sb.append("touch-layout ").append(controlLayout).append('\n');
                sb.append("opacity ").append(opacity).append('\n');
                for (Ctl c : ctls) sb.append(c.name).append(' ').append(c.fx).append(' ').append(c.fy).append(' ').append(c.scale).append(' ').append(c.visible ? 1 : 0).append('\n');
                FileOutputStream o = new FileOutputStream(f); o.write(sb.toString().getBytes(StandardCharsets.UTF_8)); o.close();
                hasCustomLayout = true;
            } catch (Exception e) { Log.w(TAG, "touch_pad cfg save failed: " + e.getMessage()); }
        }

        private void loadConfig() {
            try {
                File f = cfgFile(); if (f == null || !f.exists()) return;
                BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(f), StandardCharsets.UTF_8));
                String ln;
                int savedLayout = LEGACY_LAYOUT, version = 0;
                while ((ln = r.readLine()) != null) {
                    String[] t = ln.trim().split("\\s+");
                    if (t.length == 2 && "cfg-version".equals(t[0])) {
                        version = Integer.parseInt(t[1]);
                        continue;
                    }
                    if (t.length == 2 && "touch-layout".equals(t[0])) {
                        if ("2".equals(t[1])) savedLayout = COMPACT_LAYOUT;
                        else if ("3".equals(t[1])) savedLayout = PHONE_LAYOUT;
                        continue;
                    }
                    if (t.length == 2 && t[0].equals("opacity")) {
                        opacity = Math.max(0.15f, Math.min(1f, Float.parseFloat(t[1])));
                        continue;
                    }
                    if (t.length != 4 && t.length != 5) continue;
                    for (Ctl c : ctls) if (c.name.equals(t[0])) {
                        c.fx = Math.max(0f, Math.min(1f, Float.parseFloat(t[1])));
                        c.fy = Math.max(0f, Math.min(1f, Float.parseFloat(t[2])));
                        c.scale = Math.max(0.5f, Math.min(2f, Float.parseFloat(t[3])));
                        if (t.length == 5) c.visible = !t[4].equals("0");
                        hasCustomLayout = true;
                    }
                }
                r.close();
                // 旧版把控件按整窗布局，横屏长手机上落到黑边里。位置不可迁移，旧文件直接按新默认值。
                // Older builds laid controls out against the whole window, which on a long phone lands in the
                // letterbox. Those fractions are meaningless now, so an unversioned file keeps the new defaults.
                if (version < CFG_VERSION) { hasCustomLayout = false; return; }
                if (hasCustomLayout) {
                    controlLayout = savedLayout;
                    applyControlLayout(getResources().getDisplayMetrics().density, false);
                }
            } catch (Exception e) { Log.w(TAG, "touch_pad cfg load failed: " + e.getMessage()); }
        }

        private void resetDefaults() {
            defaults();
            hasCustomLayout = false;
            File f = cfgFile(); if (f != null) f.delete();
            selected = -1; invalidate();
        }

        private void openMenu() {
            clearInput();
            menuOpen = true;
            menuSelected = 0;
            Log.i(TAG, "game_input touch_pad menu=on");
            invalidate();
        }

        private void closeMenu() {
            menuOpen = false;
            Log.i(TAG, "game_input touch_pad menu=off");
            invalidate();
        }

        void enterEdit() {
            shown = true; editing = true; selected = -1; dragMode = 0;
            menuOpen = false;
            clearInput();
            Log.i(TAG, "game_input touch_pad edit=on");
            invalidate();
        }

        private void exitEdit() {
            editing = false; dragMode = 0; selected = -1;
            saveConfig();
            Log.i(TAG, "game_input touch_pad edit=off opacity=" + opacity);
            invalidate();
        }

        private void editVisibility() {
            String[] names = new String[ctls.length];
            boolean[] chosen = new boolean[ctls.length];
            for (int i = 0; i < ctls.length; i++) {
                names[i] = ctls[i].name;
                chosen[i] = ctls[i].visible;
            }
            CheatMenu.showDialog(new AlertDialog.Builder(owner)
                    .setTitle("显示的虚拟按键")
                    .setMultiChoiceItems(names, chosen, (dialog, which, checked) -> chosen[which] = checked)
                    .setNegativeButton("取消", null)
                    .setPositiveButton("确定", (dialog, which) -> {
                        clearInput();
                        for (int i = 0; i < ctls.length; i++) ctls[i].visible = chosen[i];
                        saveConfig();
                        invalidate();
                    }));
        }

        private boolean onMenuTouch(MotionEvent e) {
            int act = e.getActionMasked();
            if (act != MotionEvent.ACTION_DOWN) return true;
            float x = e.getX(), y = e.getY();
            if (!menuPanel.contains(x, y)) { closeMenu(); return true; }
            for (int i = 0; i < menuItems.length; i++) {
                if (!menuItems[i].contains(x, y)) continue;
                activateMenuItem(i);
                return true;
            }
            return true;
        }

        void moveMenuSelection(int dx, int dy) {
            int count = menuItems.length;
            if (count <= 0) return;
            if (menuSelected < 0 || menuSelected >= count) menuSelected = 0;
            int cols = 2;
            int rows = (count + cols - 1) / cols;
            int row = menuSelected / cols;
            int col = menuSelected % cols;
            if (dx != 0) {
                int step = dx > 0 ? 1 : -1;
                col = (col + step + cols) % cols;
                if (row * cols + col >= count) col = count - 1 - row * cols;
            }
            if (dy != 0) {
                int step = dy > 0 ? 1 : -1;
                do {
                    row = (row + step + rows) % rows;
                } while (row * cols + col >= count);
            }
            menuSelected = row * cols + col;
            invalidate();
        }

        private void activateMenuItem(int i) {
            menuSelected = i;
            menuOpen = false;
            if (editing) exitEdit();
            invalidate();
            if (i == 0) owner.exportSaves();
            else if (i == 1) owner.showCheats();
            else if (i == 2) owner.restoreSave();
            else if (i == 3) owner.quickSave();
            else if (i == 4) owner.quickLoad();
            else if (i == 5) enterEdit();
            else if (i == 6) owner.userToggleTouchPad();
            else if (i == 7) owner.openSoftKeyboardInput();
            else if (i == 8) owner.startActivity(new Intent(owner, ReportActivity.class));
            else if (i == 9) owner.toggleFpsOverlay();
            else if (i == 10) owner.rotateScreen();
            else if (i == 11) owner.openDisplaySettings();
            else if (i == 12) owner.quickSlotSave();
            else if (i == 13) owner.quickSlotLoad();
            else editVisibility();
        }

        void activateSelectedMenuItem() {
            int i = menuSelected >= 0 && menuSelected < menuItems.length ? menuSelected : 0;
            activateMenuItem(i);
        }

        private boolean hit(Ctl c, float x, float y) {
            float cx = cxOf(c), cy = cyOf(c);
            if (c.type == T_BTN) return Math.abs(x - cx) <= hwOf(c) && Math.abs(y - cy) <= hhOf(c);
            return Math.hypot(x - cx, y - cy) <= hwOf(c);
        }

        private float track(RectF t, float x) { return Math.max(0f, Math.min(1f, (x - t.left) / t.width())); }

        private boolean onEditTouch(MotionEvent e) {
            int act = e.getActionMasked(); float x = e.getX(), y = e.getY();
            if (act == MotionEvent.ACTION_DOWN) {
                if (panel.contains(x, y)) {
                    if (btnDone.contains(x, y)) { exitEdit(); return true; }
                    if (btnReset.contains(x, y)) { resetDefaults(); return true; }
                    if (btnVisibility.contains(x, y)) { editVisibility(); return true; }
                    if (btnSelectedVisibility.contains(x, y) && selected >= 0) {
                        ctls[selected].visible = !ctls[selected].visible;
                        saveConfig();
                        invalidate();
                        return true;
                    }
                    RectF o = new RectF(opTrack); o.inset(-0.4f * u, -0.6f * u);
                    RectF sc = new RectF(scTrack); sc.inset(-0.4f * u, -0.6f * u);
                    if (o.contains(x, y)) { dragMode = 1; opacity = 0.15f + 0.85f * track(opTrack, x); invalidate(); return true; }
                    if (sc.contains(x, y) && selected >= 0) { dragMode = 2; ctls[selected].scale = 0.5f + 1.5f * track(scTrack, x); invalidate(); return true; }
                    return true;
                }
                for (int i = ctls.length - 1; i >= 0; i--) if (hit(ctls[i], x, y)) {
                    selected = i; dragMode = 3; dragDx = x - cxOf(ctls[i]); dragDy = y - cyOf(ctls[i]); invalidate(); return true;
                }
                selected = -1; invalidate(); return true;
            }
            if (act == MotionEvent.ACTION_MOVE) {
                if (dragMode == 1) opacity = 0.15f + 0.85f * track(opTrack, x);
                else if (dragMode == 2 && selected >= 0) ctls[selected].scale = 0.5f + 1.5f * track(scTrack, x);
                else if (dragMode == 3 && selected >= 0) {
                    Ctl c = ctls[selected];
                    c.fx = Math.max(0f, Math.min(1f, (x - dragDx) / vw)); c.fy = Math.max(0f, Math.min(1f, (y - dragDy) / vh));
                }
                invalidate(); return true;
            }
            if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) dragMode = 0;
            return true;
        }

        @Override public boolean onTouchEvent(MotionEvent e) {
            int act = e.getActionMasked(), idx = e.getActionIndex();
            if (menuOpen) return onMenuTouch(e);
            if ((act == MotionEvent.ACTION_DOWN || act == MotionEvent.ACTION_POINTER_DOWN)
                    && menuId < 0 && menuHitTarget.contains(e.getX(idx), e.getY(idx))) {
                menuId = e.getPointerId(idx);
                invalidate();
                return true;
            }
            if ((act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_POINTER_UP || act == MotionEvent.ACTION_CANCEL)
                    && menuId >= 0 && e.getPointerId(idx) == menuId) {
                menuId = -1;
                if (act != MotionEvent.ACTION_CANCEL) openMenu();
                invalidate();
                return true;
            }
            if (act == MotionEvent.ACTION_DOWN && shown && !editing &&
                    !hitsInteractiveControl(e.getX(idx), e.getY(idx))) return false;
            if (!shown) return false;
            if (editing) return onEditTouch(e);
            if (act == MotionEvent.ACTION_DOWN || act == MotionEvent.ACTION_POINTER_DOWN) {
                int pid = e.getPointerId(idx); float x = e.getX(idx), y = e.getY(idx);
                Ctl ls = ctls[11], rs = ctls[12], r3 = ctls[13], l3 = ctls[14];
                if (ls.visible && lsId < 0 && Math.hypot(x - cxOf(ls), y - cyOf(ls)) < hwOf(ls) * PhoneTouchLayout.STICK_CAPTURE) lsId = pid;
                else if (rs.visible && rsId < 0 && Math.hypot(x - cxOf(rs), y - cyOf(rs)) < hwOf(rs) * PhoneTouchLayout.STICK_CAPTURE) rsId = pid;
                else if (r3.visible && r3Id < 0 && hit(r3, x, y)) r3Id = pid;
                else if (l3.visible && l3Id < 0 && hit(l3, x, y)) l3Id = pid;
            }
            boolean up = act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_POINTER_UP, cancel = act == MotionEvent.ACTION_CANCEL;
            if (up) {
                int pid = e.getPointerId(idx);
                if (pid == lsId) lsId = -1;
                if (pid == rsId) rsId = -1;
                if (pid == r3Id) r3Id = -1;
                if (pid == l3Id) l3Id = -1;
            }
            long buttons = 0; int lx = 0, ly = 0, rx = 0, ry = 0;
            Ctl ls = ctls[11], rs = ctls[12], dp = ctls[10], r3 = ctls[13], l3 = ctls[14];
            lsKx = cxOf(ls); lsKy = cyOf(ls); rsKx = cxOf(rs); rsKy = cyOf(rs);
            if (cancel) { lsId = rsId = r3Id = l3Id = -1; }
            else {
                for (int i = 0; i < e.getPointerCount(); i++) {
                    if (up && i == idx) continue;
                    int pid = e.getPointerId(i); float x = e.getX(i), y = e.getY(i);
                    if (pid == lsId && ls.visible) {
                        float r = hwOf(ls), nx = (x - cxOf(ls)) / r, ny = (y - cyOf(ls)) / r, len = (float) Math.hypot(nx, ny);
                        if (len > 1f) { nx /= len; ny /= len; len = 1f; }
                        if (len > 0.15f) { lx = Math.round(nx * 32767f); ly = Math.round(-ny * 32767f); }
                        lsKx = cxOf(ls) + nx * r; lsKy = cyOf(ls) + ny * r;
                    } else if (pid == rsId && rs.visible) {
                        float r = hwOf(rs), nx = (x - cxOf(rs)) / r, ny = (y - cyOf(rs)) / r, len = (float) Math.hypot(nx, ny);
                        if (len > 1f) { nx /= len; ny /= len; len = 1f; }
                        if (len > 0.15f) { rx = Math.round(nx * 32767f); ry = Math.round(-ny * 32767f); }
                        rsKx = cxOf(rs) + nx * r; rsKy = cyOf(rs) + ny * r;
                    } else if (pid == r3Id && r3.visible) {
                        buttons |= 1L << r3.bit;
                    } else if (pid == l3Id && l3.visible) {
                        buttons |= 1L << l3.bit;
                    } else {
                        for (int k = 0; k < 10; k++) if (ctls[k].visible && hit(ctls[k], x, y)) buttons |= 1L << ctls[k].bit;
                        if (dp.visible) {
                            float dx = x - cxOf(dp), dy = y - cyOf(dp), dist = (float) Math.hypot(dx, dy), R = hwOf(dp);
                            if (dist < R * PhoneTouchLayout.DPAD_CAPTURE && dist > R * 0.18f) {
                                if (Math.abs(dx) > Math.abs(dy)) buttons |= dx < 0 ? 1L << 12 : 1L << 14;
                                else buttons |= dy < 0 ? 1L << 13 : 1L << 15;
                            }
                        }
                    }
                }
            }
            pressed = buttons;
            if (buttons != owner.touchButtons || lx != owner.touchLx || ly != owner.touchLy || rx != owner.touchRx || ry != owner.touchRy) {
                owner.touchButtons = buttons; owner.touchLx = lx; owner.touchLy = ly; owner.touchRx = rx; owner.touchRy = ry;
                owner.publishPad();
                Log.i(TAG, "game_input touch buttons=0x" + Long.toHexString(buttons) + " L=" + lx + "," + ly + " R=" + rx + "," + ry);
            }
            invalidate();
            return true;
        }

        private boolean hitsInteractiveControl(float x, float y) {
            for (int i = 0; i < 10; i++)
                if (ctls[i].visible && hit(ctls[i], x, y)) return true;
            Ctl dp = ctls[10], ls = ctls[11], rs = ctls[12], r3 = ctls[13], l3 = ctls[14];
            if (dp.visible && Math.hypot(x - cxOf(dp), y - cyOf(dp)) <= hwOf(dp) * PhoneTouchLayout.DPAD_CAPTURE) return true;
            if (ls.visible && Math.hypot(x - cxOf(ls), y - cyOf(ls)) <= hwOf(ls) * PhoneTouchLayout.STICK_CAPTURE) return true;
            if (rs.visible && Math.hypot(x - cxOf(rs), y - cyOf(rs)) <= hwOf(rs) * PhoneTouchLayout.STICK_CAPTURE) return true;
            return (r3.visible && hit(r3, x, y)) || (l3.visible && hit(l3, x, y));
        }

        private int col(int alpha) { return (Math.max(0, Math.min(255, Math.round(alpha * opacity))) << 24) | 0xFFFFFF; }

        @Override protected void onDraw(Canvas c) {
            line.setColor(0x50FFFFFF); text.setColor(0xA0FFFFFF);
            if (!menuBtn.isEmpty()) {
                text.setTextSize(17f * getResources().getDisplayMetrics().scaledDensity);
                fill.setColor(menuOpen ? 0xA0404550 : 0x80202226);
                float radius = menuBtn.height() / 4f;
                c.drawRoundRect(menuBtn, radius, radius, fill);
                c.drawRoundRect(menuBtn, radius, radius, line);
                c.drawText("≡", menuBtn.centerX(),
                        menuBtn.centerY() - (text.ascent() + text.descent()) / 2f, text);
            }
            if (shown) {
                text.setTextSize(0.65f * controlUnit);
                for (int i = 0; i < ctls.length; i++) if (editing || ctls[i].visible) drawCtl(c, i);
                if (editing) drawPanel(c);
            }
            if (owner.fpsVisible) {
                text.setTextSize(0.26f * u);
                float width = text.measureText(owner.fpsLabel) + 0.24f * u;
                fill.setColor(0xB0000000);
                c.drawRoundRect(0.18f * u, 0.18f * u, 0.18f * u + width, 0.70f * u, 0.08f * u, 0.08f * u, fill);
                text.setColor(0xFFFFFFFF);
                text.setTextAlign(Paint.Align.LEFT);
                c.drawText(owner.fpsLabel, 0.30f * u, 0.53f * u, text);
                text.setTextAlign(Paint.Align.CENTER);
            }
            if (menuOpen) drawMenu(c);
        }

        private void drawCtl(Canvas c, int i) {
            Ctl k = ctls[i]; float cx = cxOf(k), cy = cyOf(k), hw = hwOf(k), hh = hhOf(k);
            if (editing && !k.visible) c.saveLayerAlpha(cx - hw - 8, cy - hh - 8, cx + hw + 8, cy + hh + 8, 75);
            line.setColor(col(0xB0)); text.setColor(col(0xD0));
            float labelUnit = controlLayout == PHONE_LAYOUT ? controlUnit : u;
            text.setTextSize(0.65f * labelUnit * Math.min(1.4f, k.scale));
            if (k.type == T_BTN) {
                boolean on = (pressed & (1L << k.bit)) != 0;
                RectF r = new RectF(cx - hw, cy - hh, cx + hw, cy + hh);
                fill.setColor(col(on ? 0x70 : 0x28));
                c.drawRoundRect(r, hh / 1.5f, hh / 1.5f, fill); c.drawRoundRect(r, hh / 1.5f, hh / 1.5f, line);
                c.drawText(k.name, cx, cy + text.getTextSize() / 3f, text);
            } else if (k.type == T_STICK) {
                fill.setColor(col(0x20)); c.drawCircle(cx, cy, hw, fill); c.drawCircle(cx, cy, hw, line);
                float kx = i == 11 ? lsKx : rsKx, ky = i == 11 ? lsKy : rsKy;
                if (editing || (i == 11 ? lsId : rsId) < 0) { kx = cx; ky = cy; }
                fill.setColor(col(0x80)); c.drawCircle(kx, ky, hw * 0.4f, fill);
            } else {
                String[] arrow = {"<", "^", ">", "v"}; float[][] off = {{-1, 0}, {0, -1}, {1, 0}, {0, 1}};
                for (int a = 0; a < 4; a++) {
                    boolean on = (pressed & (1L << (12 + a))) != 0;
                    float ax = cx + off[a][0] * hw * 0.6f, ay = cy + off[a][1] * hw * 0.6f, hs = hw * 0.3f;
                    RectF r = new RectF(ax - hs, ay - hs, ax + hs, ay + hs);
                    fill.setColor(col(on ? 0x70 : 0x28));
                    c.drawRoundRect(r, hs / 2f, hs / 2f, fill); c.drawRoundRect(r, hs / 2f, hs / 2f, line);
                    c.drawText(arrow[a], r.centerX(), r.centerY() + text.getTextSize() / 3f, text);
                }
            }
            if (editing && i == selected) {
                Paint.Style st = line.getStyle(); float sw = line.getStrokeWidth();
                line.setColor(0xFFFFD040); line.setStrokeWidth(5f);
                if (k.type == T_BTN) c.drawRect(cx - hw - 6, cy - hh - 6, cx + hw + 6, cy + hh + 6, line);
                else c.drawCircle(cx, cy, hw + 6, line);
                line.setStrokeWidth(sw); line.setStyle(st);
            }
            if (editing && !k.visible) c.restore();
        }

        private void drawMenu(Canvas c) {
            fill.setColor(0xE0101418); c.drawRoundRect(menuPanel, u * 0.5f, u * 0.5f, fill);
            line.setColor(0xA0FFFFFF); c.drawRoundRect(menuPanel, u * 0.5f, u * 0.5f, line);
            text.setTextAlign(Paint.Align.CENTER);
            text.setColor(0xFFFFFFFF); text.setTextSize(0.52f * menuUnit);
            String[] labels = {
                    "导出存档",
                    "金手指",
                    "还原存档",
                    "备份存档",
                    "恢复备份",
                    "编辑按键布局",
                    shown ? "隐藏虚拟按键" : "显示虚拟按键",
                    "输入软件键盘",
                    "导出诊断报告",
                    owner.fpsVisible ? "关闭帧率显示" : "开启帧率显示",
                    "旋转屏幕180°",
                    "画质与帧率",
                    "按键显示设置",
                    "即时存档",
                    "即时读档"
            };
            float baseStroke = line.getStrokeWidth();
            for (int i = 0; i < menuItems.length; i++) {
                RectF r = menuItems[i];
                boolean focused = i == menuSelected;
                fill.setColor(focused ? 0x803B82F6 : 0x40FFFFFF); c.drawRoundRect(r, u * 0.3f, u * 0.3f, fill);
                line.setColor(focused ? 0xFFFFD040 : 0xA0FFFFFF);
                if (focused) line.setStrokeWidth(Math.max(baseStroke, 0.08f * menuUnit));
                c.drawRoundRect(r, u * 0.3f, u * 0.3f, line);
                if (focused) line.setStrokeWidth(baseStroke);
                text.setColor(0xFFFFFFFF); text.setTextSize(0.45f * menuUnit);
                c.drawText(labels[i], r.centerX(), r.centerY() + 0.15f * menuUnit, text);
            }
            text.setTextSize(0.36f * menuUnit); text.setColor(0xB0FFFFFF);
            c.drawText("方向键+A 选择 · B/+−或空白处取消", menuPanel.centerX(), menuPanel.bottom - 0.45f * menuUnit, text);
        }

        private void drawPanel(Canvas c) {
            fill.setColor(0xD8101418); c.drawRoundRect(panel, u * 0.5f, u * 0.5f, fill);
            line.setColor(0xA0FFFFFF); c.drawRoundRect(panel, u * 0.5f, u * 0.5f, line);
            text.setColor(0xFFFFFFFF); text.setTextSize(0.5f * u);
            c.drawText("拖动按键移动位置，点选后调大小", panel.centerX(), panel.top + 1.0f * u, text);
            text.setTextSize(0.38f * u); text.setColor(0x90FFFFFF);
            c.drawText("点选按键后可隐藏，列表可恢复", panel.centerX(), panel.top + 1.75f * u, text);
            text.setTextSize(0.5f * u); text.setColor(0xFFFFFFFF);
            Paint.Align al = text.getTextAlign(); text.setTextAlign(Paint.Align.LEFT);
            c.drawText("透明度", panel.left + 1.0f * u, opTrack.centerY() + 0.18f * u, text);
            c.drawText(selected >= 0 ? "大小 " + ctls[selected].name : "大小", panel.left + 1.0f * u, scTrack.centerY() + 0.18f * u, text);
            text.setTextAlign(al);
            drawSlider(c, opTrack, (opacity - 0.15f) / 0.85f, true);
            drawSlider(c, scTrack, selected >= 0 ? (ctls[selected].scale - 0.5f) / 1.5f : 0f, selected >= 0);
            RectF[] actions = {btnSelectedVisibility, btnVisibility, btnReset, btnDone};
            String[] labels = {selected < 0 ? "先点选按键" : (ctls[selected].visible ? "隐藏 " : "显示 ") + ctls[selected].name,
                    "按键显示设置", "恢复默认", "完成"};
            for (int i = 0; i < actions.length; i++) {
                RectF r = actions[i]; boolean enabled = i != 0 || selected >= 0;
                fill.setColor(enabled ? 0x40FFFFFF : 0x20FFFFFF); c.drawRoundRect(r, u * 0.25f, u * 0.25f, fill);
                line.setColor(enabled ? 0xA0FFFFFF : 0x50FFFFFF); c.drawRoundRect(r, u * 0.25f, u * 0.25f, line);
                text.setColor(enabled ? 0xFFFFFFFF : 0x70FFFFFF); text.setTextSize(0.40f * u);
                c.drawText(labels[i], r.centerX(), r.centerY() + 0.14f * u, text);
            }
        }

        private void drawSlider(Canvas c, RectF t, float v, boolean enabled) {
            v = Math.max(0f, Math.min(1f, v));
            fill.setColor(enabled ? 0x60FFFFFF : 0x20FFFFFF); c.drawRoundRect(t, t.height() / 2f, t.height() / 2f, fill);
            fill.setColor(enabled ? 0xFFFFD040 : 0x40FFFFFF);
            c.drawCircle(t.left + t.width() * v, t.centerY(), 0.45f * u, fill);
        }
    }

    @Override protected void onResume() {
        super.onResume();
        Log.i(TAG, "lifecycle onResume");
        resumed = true;
        startFpsMonitor();
        discoverPad();
        if (!guestStarted && dataInstaller != null) dataInstaller.rescanDirectory();
        if (!guestStarted) recheckGame();
        if (guestStarted) startGuestWatch();
        GameWindowNative.setFocusState(hasWindowFocus() ? 1 : 2);
    }

    @Override protected void onPause() {
        Log.i(TAG, "lifecycle onPause");
        resumed = false;
        cancelActiveSoftKeyboard();
        guestWatchHandler.removeCallbacks(fpsUpdate);
        guestWatchHandler.removeCallbacks(guestWatch);
        guestWatchHandler.removeCallbacks(padShortcutDispatch);
        padShortcut.reset();
        clearPhysicalInputs();
        if (currentActivity.get() == this) {
            if (touchPad != null) touchPad.clearInput();
            publishPad();
            GameWindowNative.setFocusState(3);
        }
        super.onPause();
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        currentActivity = new WeakReference<GameActivity>(this);
        int startState = GUEST_START.get();
        guestStarted = startState == GuestStartState.STARTING || startState == GuestStartState.STARTED;
        guestStartFailed = startState == GuestStartState.FAILED;
        ensureDefaultMarkers();
        restoreScreenOrientation();
        fpsVisible = getPreferences(MODE_PRIVATE).getBoolean("show_fps", false);
        GameWindowNative.setFramePacingActivity(this);
        dataInstaller = DataBundleInstaller.get(this);
        dataInstaller.attach(this);
        audioManager = (AudioManager)getSystemService(AUDIO_SERVICE);
        if (audioManager != null) audioManager.registerAudioDeviceCallback(audioCallback, new Handler(Looper.getMainLooper()));
        selectedDeviceProfile = deviceProfile();
        if (!guestStarted) {
            int initHeight = selectedRenderHeight();
            if (initHeight == 0) initHeight = selectedDeviceProfile.nativeRenderHeight();
            else if (initHeight == 900) initHeight = 0;
            GameWindowNative.setDisplaySettings(requestedGameFps(), initHeight);
        }
        configureWindow();
        if (selectedDeviceProfile.fixedPresentation) {
            surface_view = new AspectFitSurfaceView(this);
            surface_view.getHolder().setFixedSize(
                    selectedDeviceProfile.renderTierWidth(), selectedDeviceProfile.renderTierHeight());
        } else {
            surface_view = new SurfaceView(this);
        }
        boolean opaqueSurface = true;
        try (FileInputStream marker = new FileInputStream(new File(getExternalFilesDir(null), "gfx-surface-rgba"))) {
            opaqueSurface = marker.read() != '1';
        } catch (IOException ignored) { }
        surface_view.getHolder().setFormat(opaqueSurface ? PixelFormat.RGBX_8888 : PixelFormat.RGBA_8888);
        FrameLayout root = new FrameLayout(this);
        rootLayout = root;
        root.setBackgroundColor(0xFF000000);
        FrameLayout.LayoutParams surfaceParams = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                Gravity.CENTER);
        root.addView(surface_view, surfaceParams);
        touchPad = new TouchPad(this);
        root.addView(touchPad, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        buildSetupView();
        setContentView(root);
        applyScreenOrientation();
        refreshSetup();
        inputManager = (InputManager)getSystemService(Context.INPUT_SERVICE);
        if (inputManager != null) inputManager.registerInputDeviceListener(deviceListener, new Handler(Looper.getMainLooper()));
        surface_view.getHolder().addCallback(this);
        IntentFilter filter = new IntentFilter("org.snk.the1st.PAD_INPUT");
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(padReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(padReceiver, filter, android.Manifest.permission.DUMP, null);
        }
    }

    private static final class AspectFitSurfaceView extends SurfaceView {
        AspectFitSurfaceView(Context context) { super(context); }

        @Override protected void onMeasure(int widthSpec, int heightSpec) {
            int availableWidth = MeasureSpec.getSize(widthSpec);
            int availableHeight = MeasureSpec.getSize(heightSpec);
            int width = MenuSafeArea.fitWidth(availableWidth, availableHeight);
            setMeasuredDimension(width, MenuSafeArea.fitHeight(width));
        }
    }

    private DeviceProfile deviceProfile() {
        String override = "";
        File dir = getExternalFilesDir(null);
        if (dir != null) {
            try (Scanner input = new Scanner(new File(dir, "device-profile"))) {
                if (input.hasNext()) override = input.next();
            } catch (Exception ignored) { }
        }
        String soc = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : Build.HARDWARE;
        int smallestWidthDp = getResources().getConfiguration().smallestScreenWidthDp;
        DisplayMetrics metrics = new DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(metrics);
        smallestWidthDp = DeviceProfile.formFactorWidthDp(metrics.widthPixels, metrics.heightPixels,
                DisplayMetrics.DENSITY_DEVICE_STABLE, smallestWidthDp);
        DeviceProfile profile = DeviceProfile.select(soc, Build.MODEL, smallestWidthDp,
                Math.min(metrics.widthPixels, metrics.heightPixels), override);
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode mode = display == null ? null : display.getMode();
        Log.i(TAG, "device_profile id=" + profile.id + " soc=" + soc
                + " override=" + (override.isEmpty() ? "none" : override)
                + " smallest_width_dp=" + smallestWidthDp
                + " target_short_edge=" + profile.targetShortEdge
                + " target_fps=" + profile.targetFps
                + " display_short_edge=" + (mode == null ? 0 : Math.min(mode.getPhysicalWidth(), mode.getPhysicalHeight()))
                + " display_hz=" + (mode == null ? 0 : mode.getRefreshRate())
                + " gpu=see_vulkan_device_log operation_mode=docked"
                + " render_tier=" + ((profile.dockedRenderHeight > 0)
                        ? ("docked_" + profile.dockedRenderHeight + "p") : "original_docked")
                + " requested_render_height=" + selectedRenderHeight());
        return profile;
    }

    private static final int[] FRAME_RATE_CHOICES = {0, 30, 40, 60};
    private static final int[] RENDER_HEIGHT_CHOICES = {0, 450, 540, 720, 900};

    private int selectedFrameRate() {
        return getPreferences(MODE_PRIVATE).getInt("frame_rate_limit", 0);
    }

    private int selectedRenderHeight() {
        return getPreferences(MODE_PRIVATE).getInt("render_height", 0);
    }

    private static RadioGroup displayOptions(GameActivity activity,
            LinearLayout panel, String title, String[] labels, int[] choices, int selected) {
        TextView heading = new TextView(activity);
        heading.setText(title);
        panel.addView(heading);
        RadioGroup options = new RadioGroup(activity);
        for (int i = 0; i < labels.length; i++) {
            RadioButton option = new RadioButton(activity);
            option.setId(View.generateViewId());
            option.setText(labels[i]);
            option.setTag(choices[i]);
            options.addView(option);
            if (choices[i] == selected || (selected == 0 && i == 0)) options.check(option.getId());
        }
        panel.addView(options);
        return options;
    }

    private void openDisplaySettings() {
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(20 * getResources().getDisplayMetrics().density);
        panel.setPadding(padding, padding / 2, padding, 0);
        final RadioGroup rates = displayOptions(this, panel, "帧率上限",
                new String[]{"沿用原设置", "30 FPS", "40 FPS", "60 FPS"},
                FRAME_RATE_CHOICES, selectedFrameRate());
        final RadioGroup quality = displayOptions(this, panel, "游戏渲染分辨率（重开游戏后生效）",
                new String[]{"沿用设备默认", "固定 450p", "固定 540p", "固定 720p", "原生动态（最高 900p）"},
                RENDER_HEIGHT_CHOICES, selectedRenderHeight());
        ScrollView scroll = new ScrollView(this);
        scroll.addView(panel);
        CheatMenu.showDialog(new AlertDialog.Builder(this)
                .setTitle("画质与帧率")
                .setView(scroll)
                .setNegativeButton("取消", null)
                .setPositiveButton("应用", (dialog, which) -> {
                    int fps = (int) rates.findViewById(rates.getCheckedRadioButtonId()).getTag();
                    int height = (int) quality.findViewById(quality.getCheckedRadioButtonId()).getTag();
                    int previousFps = selectedFrameRate();
                    if (!getPreferences(MODE_PRIVATE).edit().putInt("frame_rate_limit", fps)
                            .putInt("render_height", height).commit()) {
                        toast("画质与帧率设置保存失败");
                        return;
                    }
                    int effectiveNativeHeight = height == 0 ? selectedDeviceProfile.nativeRenderHeight()
                            : (height == 900 ? 0 : height);
                    GameWindowNative.setDisplaySettings(fps, guestStarted ? runningRenderHeight : effectiveNativeHeight);
                    if (fps != previousFps) {
                        configureWindow();
                        if (surface_view != null) applySurfaceFrameRate(surface_view.getHolder().getSurface());
                    }
                    if (guestStarted && height != runningRenderHeight) {
                        CheatMenu.showDialog(new AlertDialog.Builder(this).setTitle("重开游戏后应用画质")
                                .setMessage("请先在游戏内保存进度。保存后退出并重新打开应用。")
                                .setNegativeButton("稍后退出", null)
                                .setPositiveButton("退出游戏", (confirm, action) -> {
                                    finishAndRemoveTask();
                                    android.os.Process.killProcess(android.os.Process.myPid());
                                }));
                    }
                }));
    }

    private static void writeMarkerIfMissing(File marker, String value) {
        if (marker == null || marker.exists()) return;
        File parent = marker.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) return;
        try (FileOutputStream out = new FileOutputStream(marker)) {
            out.write(value.getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) { }
    }

    private void ensureDefaultMarkers() {
        File dir = getExternalFilesDir(null);
        if (dir == null) return;
        writeMarkerIfMissing(new File(dir, "gfx-legacy-waitall"), "0\n");
        writeMarkerIfMissing(new File(dir, "gfx-readback-cached"), "1\n");
        writeMarkerIfMissing(new File(dir, "gfx-depth-aspect"), "auto\n");
        writeMarkerIfMissing(new File(dir, "gfx-async-pipelines"), "0\n");
        writeMarkerIfMissing(new File(dir, "gfx-fence-spin-us"), "0\n");
        writeMarkerIfMissing(new File(dir, "gfx-audio-paced-transport"), "1\n");
        writeMarkerIfMissing(new File(dir, "gfx-codex-audio-dump"), "0\n");
        writeMarkerIfMissing(new File(dir, "gfx-codex-frame-metrics"), "0\n");
        writeMarkerIfMissing(new File(dir, "gfx-surface-frame-rate"), "1\n");
    }

    private int requestedDisplayHzMarker() {
        File dir = getExternalFilesDir(null);
        if (dir == null) return 0;
        try (Scanner input = new Scanner(new File(dir, "gfx-display-hz"))) {
            if (input.hasNextInt()) {
                int value = input.nextInt();
                if (value >= 0 && value <= 240) return value;
            }
        } catch (Exception ignored) { }
        return 0;
    }

    private boolean surfaceFrameRateDeclarationEnabled() {
        File dir = getExternalFilesDir(null);
        if (dir == null) return true;
        try (FileInputStream marker = new FileInputStream(new File(dir, "gfx-surface-frame-rate"))) {
            return marker.read() != '0';
        } catch (IOException ignored) {
            return true;
        }
    }

    private void applySurfaceFrameRate(Surface surface) {
        if (surface == null || !surface.isValid()) return;
        if (!surfaceFrameRateDeclarationEnabled()) return;
        float targetHz = requestedDisplayHzMarker();
        if (targetHz <= 0.0f) {
            int targetFps = requestedGameFps();
            if (targetFps == 30 || targetFps == 40 || targetFps == 60) {
                targetHz = requestedDisplayHz > 0.0f ? requestedDisplayHz : targetFps;
            } else if (requestedDisplayHz > 0.0f) {
                targetHz = requestedDisplayHz;
            }
        }
        if (targetHz <= 0.0f) return;
        try {
            if (Build.VERSION.SDK_INT >= 31) {
                surface.setFrameRate(targetHz, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT,
                        Surface.CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS);
                Log.i(TAG, "surface_frame_rate_request: hz=" + targetHz + " strategy=only_if_seamless");
            } else if (Build.VERSION.SDK_INT >= 30) {
                surface.setFrameRate(targetHz, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
                Log.i(TAG, "surface_frame_rate_request: hz=" + targetHz + " strategy=default");
            }
        } catch (IllegalArgumentException e) {
            Log.w(TAG, "surface_frame_rate_request rejected", e);
        }
    }

    private int requestedGameFps() {
        int selected = selectedFrameRate();
        if (selected > 0) return selected;
        File dir = getExternalFilesDir(null);
        if (dir != null) {
            try (Scanner input = new Scanner(new File(dir, "gfx-target-fps"))) {
                if (input.hasNextInt()) {
                    int value = input.nextInt();
                    if (value >= 0) return value;
                }
            } catch (Exception ignored) { }
        }
        return selectedDeviceProfile != null ? selectedDeviceProfile.targetFps : 0;
    }

    private float requestedDisplayHz = 60.0f;

    private void configureWindow() {
        Window window = getWindow();
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (surface_view != null) surface_view.setKeepScreenOn(true);
        try {
            WindowManager.LayoutParams lp = window.getAttributes();
            int target = requestedGameFps();
            requestedDisplayHz = 0.0f;
            Display display = getWindowManager().getDefaultDisplay();
            if (selectedDeviceProfile != null && selectedDeviceProfile.fixedPresentation && display != null) {
                requestedDisplayHz = requestedDisplayHzMarker();
                if (requestedDisplayHz <= 0.0f) requestedDisplayHz = selectedDeviceProfile.targetFps;
                Display.Mode current = display.getMode();
                lp.preferredDisplayModeId = 0;
                for (Display.Mode mode : display.getSupportedModes()) {
                    if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                            && mode.getPhysicalHeight() == current.getPhysicalHeight()
                            && Math.abs(mode.getRefreshRate() - requestedDisplayHz) < 0.5f) {
                        lp.preferredDisplayModeId = mode.getModeId();
                        break;
                    }
                }
                lp.preferredRefreshRate = requestedDisplayHz;
            } else if ((target == 0 || target > 30) && display != null) {
                Display.Mode current = display.getMode();
                boolean compatibleOnly = false;
                File dataDir = getExternalFilesDir(null);
                if (selectedDeviceProfile != null && selectedDeviceProfile.id.equals("tablet_sd8s") && target > 0 && dataDir != null) {
                    try (FileInputStream marker = new FileInputStream(new File(dataDir, "gfx-display-compatible"))) {
                        compatibleOnly = marker.read() == '1';
                    } catch (IOException ignored) { }
                }
                if (compatibleOnly) {
                    boolean found = false;
                    for (Display.Mode mode : display.getSupportedModes()) {
                        float multiple = mode.getRefreshRate() / target;
                        if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                                && mode.getPhysicalHeight() == current.getPhysicalHeight()
                                && multiple >= 1.0f && Math.abs(multiple - Math.round(multiple)) < 0.01f) found = true;
                    }
                    compatibleOnly = found;
                }
                for (Display.Mode mode : display.getSupportedModes()) {
                    float multiple = target > 0 ? mode.getRefreshRate() / target : 0;
                    if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                            && mode.getPhysicalHeight() == current.getPhysicalHeight()
                            && (!compatibleOnly || (multiple >= 1.0f && Math.abs(multiple - Math.round(multiple)) < 0.01f))
                            && mode.getRefreshRate() > requestedDisplayHz) {
                        requestedDisplayHz = mode.getRefreshRate();
                        lp.preferredDisplayModeId = mode.getModeId();
                    }
                }
                lp.preferredRefreshRate = requestedDisplayHz;
            }
            Log.i(TAG, "display_request: target_fps=" + target
                    + " requested_hz=" + requestedDisplayHz
                    + " mode_id=" + lp.preferredDisplayModeId);
            window.setAttributes(lp);
        } catch (Throwable ignored) { }
        View decor = window.getDecorView();
        if (Build.VERSION.SDK_INT >= 30) {
            window.setDecorFitsSystemWindows(false);
        } else {
            window.setFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN,
                    WindowManager.LayoutParams.FLAG_FULLSCREEN);
            decor.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        GameWindowNative.setFocusState(resumed ? (hasFocus ? 1 : 2) : 3);
        if (!hasFocus) return;
        if (!guestStarted) recheckGame();
        Window window = getWindow();
        View decor = window.getDecorView();
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController controller = decor.getWindowInsetsController();
            if (controller == null) controller = window.getInsetsController();
            if (controller == null) {
                Log.w(TAG, "window insets controller is not available yet");
                return;
            }
            controller.hide(WindowInsets.Type.systemBars());
            controller.setSystemBarsBehavior(
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        } else {
            decor.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        if (currentActivity.get() != this) return;
        Surface surface = holder.getSurface();
        if (surface == null || !surface.isValid()) {
            Log.e(TAG, "surface_created without a valid Surface; no window is published");
            return;
        }
        surfaceOwner = new WeakReference<GameActivity>(this);
        applySurfaceFrameRate(surface);
        display_snapshot = captureDisplaySnapshot();
        long[] window = GameWindowNative.setSurface(surface);
        if (window == null) {
            Log.e(TAG, "surface_created: native window call returned null");
            return;
        }
        DisplaySnapshot snapshot = display_snapshot;
        Log.i(TAG, "window_form display_width_px=" + snapshot.width_px
                + " display_height_px=" + snapshot.height_px
                + " surface_width_px=" + surface_view.getWidth()
                + " surface_height_px=" + surface_view.getHeight()
                + " refresh_rate_hz=" + snapshot.refresh_rate_hz
                + " native_width_px=" + window[2] + " native_height_px=" + window[3]
                + " native_generation=" + window[5]);
        if (getIntent() != null && getIntent().getBooleanExtra("run_probe", false)) {
            Thread probe = new Thread(new VulkanProbeTask(), "ffrs-vk-probe");
            probe.start();
        }
        surfaceReady = true;
        if (getIntent() == null || getIntent().getBooleanExtra("run_guest", true)) {
            if (!guestStarted) startGuest();
        }
    }

    private static final String DEFAULT_GAME_DIR = "/data/local/tmp/snk-the1st";
    private static final String[] REQUIRED_MODULES = {"main.nso", "rtld.nso", "sdk.nso", "subsdk0.nso"};

    static List<String> findMissingModules(File gameDir) {
        ArrayList<String> missing = new ArrayList<String>();
        if (gameDir == null) return missing;
        for (String name : REQUIRED_MODULES) {
            File f = new File(gameDir, name);
            if (!f.isFile() || f.length() == 0) missing.add(name);
        }
        return missing;
    }

    private static boolean hasGame(File dir) {
        if (dir == null) return false;
        File nso = new File(dir, "main.nso");
        File rom = new File(dir, "romfs");
        if (!nso.canRead() || !rom.isDirectory()) return false;
        return findMissingModules(dir).isEmpty();
    }

    private static void shallowScanForSnk(File dir, int depth, int maxDepth, List<File> results, int[] counter, int maxEntries) {
        if (dir == null || depth > maxDepth || counter[0] >= maxEntries) return;
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File child : children) {
            if (counter[0] >= maxEntries) break;
            if (child == null || !child.isDirectory()) continue;
            counter[0]++;
            String name = child.getName();
            if (name.startsWith(".") || name.equalsIgnoreCase("Android") || name.equalsIgnoreCase("DCIM")
                    || name.equalsIgnoreCase("Pictures") || name.equalsIgnoreCase("Movies")
                    || name.equalsIgnoreCase("Music") || name.equalsIgnoreCase("Alarms")
                    || name.equalsIgnoreCase("Podcasts") || name.equalsIgnoreCase("Ringtones")
                    || name.equalsIgnoreCase("Notifications") || name.equalsIgnoreCase("Recordings")
                    || name.equalsIgnoreCase("MIUI") || name.equalsIgnoreCase("ColorOS")
                    || name.equalsIgnoreCase("Huawei") || name.equalsIgnoreCase("Honor")) {
                continue;
            }
            if (name.equalsIgnoreCase("SNK")) {
                if (!results.contains(child)) results.add(child);
            } else if (depth < maxDepth) {
                shallowScanForSnk(child, depth + 1, maxDepth, results, counter, maxEntries);
            }
        }
    }

    private File[] candidateGameDirs() {
        java.util.LinkedHashSet<File> list = new java.util.LinkedHashSet<File>();
        java.util.LinkedHashSet<File> roots = new java.util.LinkedHashSet<File>();
        roots.add(Environment.getExternalStorageDirectory());
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            android.os.storage.StorageManager manager =
                    (android.os.storage.StorageManager) getSystemService(STORAGE_SERVICE);
            if (manager != null) {
                for (android.os.storage.StorageVolume volume : manager.getStorageVolumes()) {
                    File root = volume.getDirectory();
                    if (root != null && (Environment.MEDIA_MOUNTED.equals(volume.getState())
                            || Environment.MEDIA_MOUNTED_READ_ONLY.equals(volume.getState()))) {
                        roots.add(root);
                    }
                }
            }
        }
        for (File ext : getExternalFilesDirs(null)) {
            if (ext != null) {
                String path = ext.getAbsolutePath();
                int idx = path.indexOf("/Android/data");
                if (idx > 0) {
                    File r = new File(path.substring(0, idx));
                    if (r.isDirectory() && r.canRead()) roots.add(r);
                }
            }
        }
        File storageRoot = new File("/storage");
        if (storageRoot.isDirectory()) {
            File[] subs = storageRoot.listFiles();
            if (subs != null) {
                for (File s : subs) {
                    if (s != null && s.isDirectory() && s.canRead()) {
                        String name = s.getName();
                        if (!name.equals("self") && !name.equals("knox")) roots.add(s);
                    }
                }
            }
        }
        File mntMediaRw = new File("/mnt/media_rw");
        if (mntMediaRw.isDirectory()) {
            File[] subs = mntMediaRw.listFiles();
            if (subs != null) for (File s : subs) if (s != null && s.isDirectory() && s.canRead()) roots.add(s);
        }
        String[] common = {
                "SNK", "snk", "Trails", "trails", "Sora", "sora",
                "Games/SNK", "games/SNK", "Games/snk", "games/snk",
                "Download/SNK", "download/SNK", "Download/snk", "download/snk",
                "Documents/SNK", "documents/SNK", "Documents/snk", "documents/snk",
                "ROMs/SNK", "roms/SNK", "ROMs/snk", "roms/snk",
                "Switch/SNK", "switch/SNK", "Switch/snk", "switch/snk",
                "ROMs/Switch/SNK", "roms/switch/SNK"
        };
        for (File root : roots) {
            for (String child : common) list.add(new File(root, child));
            list.add(root);
        }
        for (File ext : getExternalFilesDirs(null)) {
            if (ext != null) {
                list.add(new File(ext, "game"));
                list.add(new File(ext, "SNK"));
                list.add(new File(ext, "snk"));
                list.add(ext);
            }
        }
        ArrayList<File> shallowFound = new ArrayList<File>();
        int[] counter = new int[]{0};
        for (File root : roots) shallowScanForSnk(root, 1, 2, shallowFound, counter, 64);
        for (File f : shallowFound) list.add(f);
        list.add(new File(DEFAULT_GAME_DIR));
        File tmp = new File("/data/local/tmp");
        if (tmp.isDirectory()) {
            File[] subs = tmp.listFiles();
            if (subs != null) {
                for (File s : subs) {
                    if (s != null && s.isDirectory() && s.getName().startsWith("snk-") && !list.contains(s)) list.add(s);
                }
            }
        }
        return list.toArray(new File[0]);
    }

    private String resolveGameDir() {
        String fromIntent = getIntent() == null ? null : getIntent().getStringExtra("game_dir");
        if (fromIntent != null && !fromIntent.isEmpty()) return fromIntent;
        File appFiles = getExternalFilesDir(null);
        if (appFiles != null) {
            try (Scanner input = new Scanner(new File(appFiles, "game-directory"))) {
                if (input.hasNextLine()) {
                    File configured = new File(input.nextLine().trim());
                    if (hasGame(configured)) return configured.getAbsolutePath();
                }
            } catch (Exception ignored) { }
        }
        if (dataInstaller != null && dataInstaller.managed) {
            return dataInstaller.root == null ? null : dataInstaller.root.getAbsolutePath();
        }
        for (File d : candidateGameDirs()) {
            if (hasGame(d)) {
                String resolved = d.getAbsolutePath();
                Log.i(TAG, "resolveGameDir: autodiscovered game_dir=" + resolved);
                return resolved;
            }
        }
        return null;
    }

    private boolean allFilesAccess() {
        return Build.VERSION.SDK_INT < Build.VERSION_CODES.R || Environment.isExternalStorageManager();
    }

    private void buildSetupView() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        box.setBackgroundColor(0xFF101418);
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        box.setPadding(pad, pad, pad, pad);
        TextView t = new TextView(this);
        t.setTextColor(0xFFFFFFFF);
        t.setTextSize(18f);
        t.setGravity(Gravity.CENTER);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(t);
        box.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        Button grant = new Button(this);
        grant.setText("授予文件访问权限");
        grant.setOnClickListener(new SetupClick(this, 0));
        Button retry = new Button(this);
        retry.setText("重新检查游戏数据");
        retry.setOnClickListener(new SetupClick(this, 1));
        Button report = new Button(this);
        report.setText("导出诊断报告");
        report.setOnClickListener(new SetupClick(this, 7));
        LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        bp.topMargin = pad / 2;
        if (dataInstaller != null && dataInstaller.managed) {
            if (dataInstaller.directoryMode) {
                importButton = setupButton("允许读取游戏目录", 0, box);
                recoverButton = setupButton("重新查找并检查目录", 6, box);
            } else {
                importButton = setupButton("选择同目录的数据包", 2, box);
                storageButton = setupButton("切换导入位置", 3, box);
                recoverButton = setupButton("验证并恢复已导入版本", 4, box);
            }
            cancelButton = setupButton(dataInstaller.directoryMode ? "取消检查" : "取消导入", 5, box);
            setupButton("导出诊断报告", 7, box);
        } else {
            box.addView(grant, bp);
            box.addView(retry, bp);
            box.addView(report, bp);
        }
        box.setVisibility(View.GONE);
        box.setClickable(true);
        setupView = box;
        setupText = t;
        rootLayout.addView(box, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private Button setupButton(String label, int action, LinearLayout box) {
        Button button = new Button(this);
        button.setText(label);
        button.setOnClickListener(new SetupClick(this, action));
        box.addView(button, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return button;
    }

    @Override public void onDataStateChanged() {
        if (isFinishing() || isDestroyed() || guestStarted) return;
        refreshSetup();
        if (!dataInstaller.busy && dataInstaller.root != null) recheckGame();
    }

    private void chooseDataBundle() {
        if (dataInstaller.busy) return;
        Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        pick.addCategory(Intent.CATEGORY_OPENABLE);
        pick.setType("*/*");
        pick.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { startActivityForResult(pick, PICK_DATA_BUNDLE); }
        catch (android.content.ActivityNotFoundException e) {
            setupText.setText("此设备没有系统文件选择器，请先启用系统文件管理器。数据未改动。");
        }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == PICK_DATA_BUNDLE && result == RESULT_OK && data != null && data.getData() != null)
            dataInstaller.install(data.getData());
    }

    private static final class SetupClick implements View.OnClickListener {
        private final GameActivity owner; private final int action;
        SetupClick(GameActivity o, int a) { owner = o; action = a; }
        @Override public void onClick(View v) {
            if (action == 0) owner.requestFileAccess();
            else if (action == 1) owner.recheckGame();
            else if (action == 2) owner.chooseDataBundle();
            else if (action == 3) owner.dataInstaller.cycleStorage();
            else if (action == 4) owner.dataInstaller.recover();
            else if (action == 5) owner.dataInstaller.cancel();
            else if (action == 6) owner.dataInstaller.rescanDirectory();
            else if (action == 7) owner.startActivity(new Intent(owner, ReportActivity.class));
        }
    }

    void requestFileAccess() {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } else {
                requestPermissions(new String[] { "android.permission.READ_EXTERNAL_STORAGE" }, 1);
            }
        } catch (Exception e) {
            try { startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)); }
            catch (Exception e2) { Log.w(TAG, "file access settings unavailable: " + e2.getMessage()); }
        }
    }

    void recheckGame() {
        if (guestStarted) return;
        startGuest();
    }

    private void refreshSetup() {
        if (setupView == null) return;
        if (guestTerminalState == 2 || guestTerminalState == 3) {
            setupText.setText(guestTerminalState == 3
                    ? "【游戏运行异常退出】\n\n游戏线程已异常中止。\n请点击下方「导出诊断报告」查看具体错误并发送排查。"
                    : "【游戏已退出】\n\n如需排查启动或退出问题，可点击下方「导出诊断报告」。");
            setupView.setVisibility(View.VISIBLE);
            return;
        }
        if (guestStarted) { setupView.setVisibility(View.GONE); return; }
        if (guestStartFailed) {
            setupText.setText("【游戏启动失败】\n\n本地启动检查未通过（可能是金手指或运行环境异常）。\n请点击下方「导出诊断报告」查看详细原因。");
            setupView.setVisibility(View.VISIBLE);
            return;
        }
        if (dataInstaller != null && dataInstaller.managed) {
            setupText.setText("Handheld Native Lab · Preview\n\n" + dataInstaller.message
                    + "\n\n" + dataInstaller.storageText());
            importButton.setEnabled(!dataInstaller.busy);
            if (storageButton != null) storageButton.setEnabled(!dataInstaller.busy);
            recoverButton.setEnabled(!dataInstaller.busy);
            cancelButton.setVisibility(dataInstaller.busy ? View.VISIBLE : View.GONE);
            setupView.setVisibility(View.VISIBLE);
            return;
        }
        File ext = getExternalFilesDir(null);
        StringBuilder sb = new StringBuilder();
        sb.append("【空之轨迹 the 1st · 数据安装与自动发现】\n\n");
        File[] candidates = candidateGameDirs();
        ArrayList<File> partialDirs = new ArrayList<File>();
        for (File d : candidates) {
            if (d == null) continue;
            boolean nso = new File(d, "main.nso").canRead();
            boolean rom = new File(d, "romfs").isDirectory();
            if (nso || rom) partialDirs.add(d);
        }
        if (!partialDirs.isEmpty()) {
            for (File d : partialDirs) {
                boolean nso = new File(d, "main.nso").canRead();
                boolean rom = new File(d, "romfs").isDirectory();
                List<String> missing = findMissingModules(d);
                if (nso && rom && !missing.isEmpty()) {
                    sb.append("⚠️ 【数据包不完整】发现目录：").append(d.getAbsolutePath()).append("\n");
                    for (String name : missing) sb.append("   ❌ ").append(name).append("\n");
                    sb.append("\n");
                } else if (!nso || !rom) {
                    sb.append("⚠️ 【发现部分文件】").append(d.getAbsolutePath())
                            .append("\n  main.nso: ").append(nso ? "✓" : "❌")
                            .append("  romfs: ").append(rom ? "✓" : "❌").append("\n\n");
                }
            }
        } else {
            sb.append("未在设备常见路径中检测到完整游戏数据。\n\n");
        }
        if (!allFilesAccess()) {
            sb.append("⚠️ 【尚未授予所有文件访问权限】请点击「授予文件访问权限」允许本应用管理所有文件。\n\n");
        } else {
            sb.append("✓ 已获取「所有文件访问」权限。\n\n");
        }
        sb.append("支持路径：内部存储根目录/SNK 或 Games/SNK");
        if (ext != null) sb.append("\n免权限专属目录：").append(ext.getAbsolutePath()).append("/game");
        sb.append("\n\n提示：如遇到闪退，可长按桌面应用图标或点击下方「导出诊断报告」发送给开发者排查。");
        setupText.setText(sb.toString());
        setupView.setVisibility(View.VISIBLE);
    }

    private static final long GUEST_QUOTA_BYTES = 3221225472L;
    private static final long GUEST_STACK_BYTES = 2097152L;
    private static final long GUEST_RESOURCE_BYTES = 67108864L;

    private void startGuest() {
        if (dataInstaller != null && dataInstaller.managed && dataInstaller.busy) { refreshSetup(); return; }
        if (guestStarted || (getIntent() != null && !getIntent().getBooleanExtra("run_guest", true))) return;
        android.os.PowerManager power = (android.os.PowerManager)getSystemService(POWER_SERVICE);
        Surface surface = surface_view == null ? null : surface_view.getHolder().getSurface();
        boolean interactive = power != null && power.isInteractive();
        boolean valid = surfaceReady && surface != null && surface.isValid()
                && surface_view.getWidth() > 0 && surface_view.getHeight() > 0;
        if (!resumed || !hasWindowFocus() || !interactive || !valid) {
            Log.i(TAG, "guest_start deferred resumed=" + resumed + " focused=" + hasWindowFocus()
                    + " interactive=" + interactive + " surfaceReady=" + surfaceReady + " validSurface=" + valid);
            return;
        }
        String game_dir = resolveGameDir();
        if (game_dir == null) {
            Log.e(TAG, "guest_image_unreadable: no game folder found; showing setup screen");
            refreshSetup();
            return;
        }
        List<String> missingModules = findMissingModules(new File(game_dir));
        if (!missingModules.isEmpty()) {
            Log.e(TAG, "guest_modules_missing in " + game_dir + ": " + missingModules);
            refreshSetup();
            return;
        }
        String image = game_dir + "/main.nso";
        String romfs = game_dir + "/romfs";
        if (!new File(image).canRead()) {
            Log.e(TAG, "guest_image_unreadable path=" + image);
            refreshSetup();
            return;
        }
        boolean managed = dataInstaller != null && dataInstaller.managed && dataInstaller.root != null
                && dataInstaller.root.getAbsolutePath().equals(game_dir);
        File files = managed ? dataInstaller.runtimeRoot : getExternalFilesDir(null);
        File runtimeSaveRoot = SaveExporter.runtimeRoot(managed, getFilesDir(), files);
        try {
            if (runtimeSaveRoot != null) SaveRestorer.recoverInterrupted(runtimeSaveRoot);
        } catch (IOException error) {
            Log.e(TAG, "save recovery failed", error);
            toast("无法恢复上一次还原的存档，请重试");
            return;
        }
        if (!GUEST_START.begin()) {
            int state = GUEST_START.get();
            guestStarted = state == GuestStartState.STARTING || state == GuestStartState.STARTED;
            guestStartFailed = state == GuestStartState.FAILED;
            refreshSetup();
            return;
        }
        guestStarted = true;
        if (!CheatMenu.prepare(this, new File(image), files)) {
            GUEST_START.finish(false);
            guestStarted = false;
            guestStartFailed = true;
            refreshSetup();
            return;
        }
        Log.i(TAG, "guest_start hide_setup_view game_dir=" + game_dir);
        if (setupView != null) setupView.setVisibility(View.GONE);
        // Use one immutable path for both the runtime and the export UI. It is
        // also what the native loader derives when no root is passed, so export,
        // restore and quick-save always point at the directory the guest writes.
        guestSaveExportRoot = runtimeSaveRoot;
        int prefHeight = selectedRenderHeight();
        runningRenderHeight = prefHeight;
        int effectiveNativeHeight = prefHeight == 0 ? selectedDeviceProfile.nativeRenderHeight()
                : (prefHeight == 900 ? 0 : prefHeight);
        int effectiveFps = requestedGameFps();
        GameWindowNative.setDisplaySettings(effectiveFps, effectiveNativeHeight);
        GameWindowNative.setProfileTargetFps(effectiveFps, selectedDeviceProfile.id.equals("tablet_sd8s"));
        GameWindowNative.setProfileRenderHeight(effectiveNativeHeight);
        GameWindowNative.setProfileGraphicsTuning(selectedDeviceProfile.id.equals("rg477m"));
        String log_path = files == null ? null : new File(files, "guest_boot.log").getAbsolutePath();
        Thread guest = new Thread(new GuestBootTask(image, romfs, log_path,
                runtimeSaveRoot == null ? null : runtimeSaveRoot.getAbsolutePath()), "ffrs-guest");
        guest.start();
    }

    void openSoftKeyboardInput() {
        openSoftKeyboardInput(null, null);
    }

    private void openSoftKeyboardInput(String requestedInitial, String requestedGuide) {
        openSoftKeyboardInput(0, requestedInitial, requestedGuide);
    }

    private void openSoftKeyboardInput(long requestId, String requestedInitial,
                                       String requestedGuide) {
        if (softKeyboardDialog != null && softKeyboardDialog.isShowing()) {
            if (requestId != 0) GameWindowNative.completeSwkbd(requestId, false, null);
            return;
        }
        final EditText input = new EditText(this);
        String current = GameWindowNative.getSwkbdText();
        if (current == null || current.isEmpty()) {
            current = requestedInitial == null ? "" : requestedInitial;
        }
        input.setText(current);
        input.setSelection(current.length());
        String guide = requestedGuide == null || requestedGuide.isEmpty()
                ? "设置游戏内请求软键盘时的输入内容（如主角名称、存档备注）："
                : requestedGuide;
        final AlertDialog[] dialogRef = new AlertDialog[1];
        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle("软件键盘输入 (nn::swkbd)")
                .setMessage(guide)
                .setView(input)
                .setNegativeButton("取消", (ignored, which) ->
                        finishSoftKeyboard(dialogRef[0], requestId, false, null))
                .setPositiveButton("确定", (ignored, which) -> {
                    String text = input.getText().toString();
                    finishSoftKeyboard(dialogRef[0], requestId, true, text);
                    toast("已提交软键盘文本: " + text);
                    Log.i(TAG, "swkbd completed text=" + text);
                })
                .create();
        dialogRef[0] = dialog;
        softKeyboardDialog = dialog;
        softKeyboardRequestId = requestId;
        dialog.setOnCancelListener(ignored ->
                finishSoftKeyboard(dialog, requestId, false, null));
        dialog.setOnDismissListener(ignored ->
                finishSoftKeyboard(dialog, requestId, false, null));
        dialog.show();
        CheatMenu.enableGamepad(dialog);
    }

    /** Called by the native swkbd HLE on the guest thread. */
    static void requestSoftKeyboard(final long requestId, final String initial,
                                    final String guide) {
        new Handler(Looper.getMainLooper()).post(() -> {
            GameActivity activity = currentActivity.get();
            if (activity != null && !activity.isFinishing() && !activity.isDestroyed()) {
                activity.openSoftKeyboardInput(requestId, initial, guide);
            } else {
                GameWindowNative.completeSwkbd(requestId, false, null);
            }
        });
    }

    private void finishSoftKeyboard(AlertDialog dialog, long requestId,
                                    boolean accepted, String text) {
        if (dialog != softKeyboardDialog || requestId != softKeyboardRequestId) return;
        softKeyboardDialog = null;
        softKeyboardRequestId = 0;
        GameWindowNative.completeSwkbd(requestId, accepted, text);
    }

    private void cancelActiveSoftKeyboard() {
        AlertDialog dialog = softKeyboardDialog;
        if (dialog == null) return;
        long requestId = softKeyboardRequestId;
        softKeyboardDialog = null;
        softKeyboardRequestId = 0;
        GameWindowNative.completeSwkbd(requestId, false, null);
        dialog.dismiss();
    }

    private void exportSaves() {
        File root = guestSaveExportRoot;
        if (root == null) {
            toast("找不到存档目录，请等游戏进入标题画面后再试");
            return;
        }
        toast("正在导出存档…");
        new Thread(new SaveExportTask(this, root), "snk-save-export").start();
    }

    private static final class SaveExportTask implements Runnable {
        private final GameActivity owner;
        private final File root;
        SaveExportTask(GameActivity owner, File root) { this.owner = owner; this.root = root; }
        @Override public void run() {
            final SaveExporter.Result result = SaveExporter.export(owner, root);
            new Handler(Looper.getMainLooper()).post(new SaveExportReport(owner, result));
        }
    }

    private static final class SaveExportReport implements Runnable {
        private final GameActivity owner;
        private final SaveExporter.Result result;
        SaveExportReport(GameActivity owner, SaveExporter.Result result) { this.owner = owner; this.result = result; }
        @Override public void run() {
            Log.i(TAG, "save_export " + result.describe());
            owner.toast(result.ok()
                    ? "存档已导出到 " + result.directory.getAbsolutePath()
                            + "\n共 " + result.fileCount + " 个文件，" + result.totalBytes + " 字节"
                    : "导出失败：" + result.error);
        }
    }

    void restoreSave() {
        File root = guestSaveExportRoot;
        if (root == null) {
            toast("找不到存档目录，请等游戏进入标题画面后再试");
            return;
        }
        final File saveRoot = root;
        final List<File> backups = SaveRestorer.listBackupDirectories();
        if (backups.isEmpty()) {
            toast("在 Download 目录未找到导出的备份 (SNK-save-*)");
            return;
        }
        List<String> items = new ArrayList<String>();
        for (File b : backups) items.add(b.getName() + " (" + timeStamp(b.lastModified()) + ")");
        CheatMenu.showDialog(new AlertDialog.Builder(this)
                .setTitle("选择要恢复的存档")
                .setItems(items.toArray(new CharSequence[0]), (dialog, which) -> {
                    File chosen = backups.get(which);
                    toast("正在恢复存档…");
                    new Thread(new SaveRestoreTask(GameActivity.this, chosen, saveRoot), "snk-save-restore").start();
                })
                .setNegativeButton("取消", null));
    }

    private static final class SaveRestoreTask implements Runnable {
        private final GameActivity owner;
        private final File backupDir, targetDir;
        SaveRestoreTask(GameActivity owner, File backupDir, File targetDir) {
            this.owner = owner; this.backupDir = backupDir; this.targetDir = targetDir;
        }
        @Override public void run() {
            final SaveRestorer.Result result = SaveRestorer.restore(owner, backupDir, targetDir);
            new Handler(Looper.getMainLooper()).post(new SaveRestoreReport(owner, result));
        }
    }

    private static final class SaveRestoreReport implements Runnable {
        private final GameActivity owner;
        private final SaveRestorer.Result result;
        SaveRestoreReport(GameActivity owner, SaveRestorer.Result result) { this.owner = owner; this.result = result; }
        @Override public void run() {
            Log.i(TAG, "save_restore " + result.describe());
            if (result.ok()) owner.toast("存档恢复成功！\n共恢复 " + result.fileCount + " 个文件，请重启游戏生效");
            else owner.toast("恢复失败：" + result.error);
        }
    }

    private File quickSaveDir() {
        File dir = getExternalFilesDir(null);
        if (dir == null) return null;
        File q = new File(dir, "snk-quicksave");
        if (!q.isDirectory() && !q.mkdirs()) return null;
        return q;
    }

    void quickSave() {
        File root = guestSaveExportRoot;
        File[] files = root == null ? null : root.listFiles();
        if (files == null || files.length == 0) {
            showFlowMessage("备份未完成", "还没有可备份的存档。请先在游戏内保存进度。");
            return;
        }
        File dest = nextSnapshotDir();
        if (dest == null) {
            showFlowMessage("备份未完成", "无法创建备份目录，请检查可用存储空间后重试。");
            return;
        }
        int count = 0;
        long bytes = 0, savedAt = 0;
        try {
            for (File f : files) {
                if (!f.isFile()) continue;
                if (f.getName().endsWith(".tmp") || f.getName().endsWith(".bak")) continue;
                copyFile(f, new File(dest, f.getName()));
                bytes += f.length();
                savedAt = Math.max(savedAt, f.lastModified());
                count++;
            }
            if (count == 0) throw new IOException("没有找到存档文件");
            writeText(new File(dest, "meta.txt"), snapshotNote(dest));
            File completed = new File(dest.getParentFile(), dest.getName().substring(".saving-".length()));
            if (!dest.renameTo(completed)) throw new IOException("无法完成备份目录写入");
            captureThumbnail(new File(completed, "thumb.png"));
            showFlowMessage("存档已备份", "备份时间：" + timeStamp(completed.lastModified())
                    + "\n最近存档写入：" + timeStamp(savedAt)
                    + "\n共 " + count + " 个文件。\n\n需要恢复时，打开菜单中的“恢复备份”。");
            Log.i(TAG, "quick save: " + completed.getName() + " " + count + " files " + bytes + " bytes");
        } catch (Exception e) {
            Log.w(TAG, "quick save failed: " + e.getMessage());
            showFlowMessage("备份未完成", "本次备份未完成，请检查存储空间后重试。\n" + e.getMessage());
        }
    }

    private File nextSnapshotDir() {
        File dir = quickSaveDir();
        if (dir == null) return null;
        int n = 1;
        File[] kids = dir.listFiles();
        if (kids != null) {
            for (File f : kids) {
                if (!f.isDirectory() || !f.getName().startsWith("save-")) continue;
                try { n = Math.max(n, Integer.parseInt(f.getName().substring(5)) + 1); }
                catch (NumberFormatException ignored) { }
            }
        }
        File target = new File(dir, String.format(Locale.ROOT, ".saving-save-%03d", n));
        while (target.exists()) {
            n++;
            target = new File(dir, String.format(Locale.ROOT, ".saving-save-%03d", n));
        }
        return target.mkdirs() ? target : null;
    }

    private List<File> snapshots() {
        List<File> out = new ArrayList<File>();
        File dir = quickSaveDir();
        if (dir == null) return out;
        File[] kids = dir.listFiles();
        if (kids != null) {
            for (File f : kids) if (f.isDirectory() && f.getName().startsWith("save-")) out.add(f);
            out.sort((a, b) -> Long.compare(b.lastModified(), a.lastModified()));
        }
        return out;
    }

    private File guestSaveExportRootForSlot() { return guestSaveExportRoot; }

    void quickLoad() { openSaveCards(); }

    static final int QUICK_SLOTS = 5;

    private File quickSlotDir(int slot) {
        File base = quickSaveDir();
        return base == null ? null : new File(base, String.format(Locale.ROOT, "slot-%02d", slot));
    }

    private File quickSlotMeta(int slot) {
        File base = quickSaveDir();
        return base == null ? null : new File(base, String.format(Locale.ROOT, "slot-%02d.meta", slot));
    }

    private String quickSlotDescription(int slot) {
        File note = quickSlotMeta(slot);
        if (note == null || !note.isFile()) return "（空）";
        try (BufferedReader r = new BufferedReader(new InputStreamReader(
                new FileInputStream(note), StandardCharsets.UTF_8))) {
            String first = r.readLine();
            if (first != null && !first.trim().isEmpty()) return first.trim();
        } catch (Exception ignored) { }
        return "（时间未知）";
    }

    void quickSlotSave() {
        String[] names = new String[QUICK_SLOTS];
        for (int i = 0; i < QUICK_SLOTS; i++)
            names[i] = "存档槽 " + (i + 1) + "  " + quickSlotDescription(i);
        CheatMenu.showDialog(new AlertDialog.Builder(this)
                .setTitle("即时存档到")
                .setItems(names, (dialog, which) -> QuickSlot.save(this, which))
                .setNegativeButton("取消", null));
    }

    /** 列表里除槽位外还带回滚点；末项始终是空的「回滚点」区。 */
    private String undoDescription() {
        File f = undoSlotDir(0);
        if (f == null || !f.isDirectory()) return "（空）";
        return timeStamp(f.lastModified()) + "  读档/覆盖前自动保存";
    }

    void quickSlotLoad() {
        boolean hasUndo = undoSlotDir(0) != null && undoSlotDir(0).isDirectory();
        String[] names = new String[QUICK_SLOTS + (hasUndo ? 1 : 0)];
        boolean any = hasUndo;
        for (int i = 0; i < QUICK_SLOTS; i++) {
            names[i] = "存档槽 " + (i + 1) + "  " + quickSlotDescription(i);
            File dir = quickSlotDir(i);
            any |= dir != null && dir.isDirectory();
        }
        if (hasUndo) names[QUICK_SLOTS] = "回滚点  " + undoDescription();
        if (!any) {
            showFlowMessage("还没有即时存档", "请先在游戏内保存进度，再用菜单里的“即时存档”记下一个槽位。");
            return;
        }
        CheatMenu.showDialog(new AlertDialog.Builder(this)
                .setTitle("从即时存档读档")
                .setItems(names, (dialog, which) -> {
                    if (hasUndo && which == QUICK_SLOTS) QuickSlot.restoreUndo(this);
                    else QuickSlot.restore(this, which);
                })
                .setNegativeButton("取消", null));
    }

    private static final int UNDO_SLOTS = 3;

    /** 回滚点目录：snk-quicksave/undo-<n>，轮转保留最近 UNDO_SLOTS 个。 */
    private File undoSlotDir(int n) {
        File base = quickSaveDir();
        return base == null ? null : new File(base, "undo-" + n);
    }

    /** 把当前存档目录整份复制成下一个撤销点；失败只记日志，不阻止读档。 */
    private void saveUndoSlot() {
        File root = guestSaveExportRoot;
        File base = quickSaveDir();
        if (root == null || base == null || !root.isDirectory()) return;
        File[] list = root.listFiles();
        if (list == null || list.length == 0) return;
        File target = undoSlotDir(0);
        if (target == null) return;
        try {
            // 轮转：新内容要落到 undo-0，所以先把 0..18 依次挪到 1..19 腾出位置。
            // Rotate upward so undo-0 is free for the new copy; undo-N is the Nth-most recent.
            for (int n = UNDO_SLOTS - 1; n > 0; n--) {
                File dst = undoSlotDir(n);
                if (dst != null && dst.exists()) deleteTree(dst);
                File src = undoSlotDir(n - 1);
                if (src != null && src.exists()) src.renameTo(dst);
            }
            File staging = new File(base, "undo-0.saving");
            if (staging.exists()) deleteTree(staging);
            if (!staging.mkdirs()) return;
            int copied = 0;
            for (File f : list) {
                if (!f.isFile()) continue;
                if (f.getName().endsWith(".tmp") || f.getName().endsWith(".bak")) continue;
                copyFile(f, new File(staging, f.getName()));
                copied++;
            }
            if (copied == 0) { deleteTree(staging); return; }
            writeText(new File(staging, "meta.txt"), "读档前自动保存 " + timeStamp(System.currentTimeMillis()));
            if (target.exists()) deleteTree(target);
            if (!staging.renameTo(target)) Log.w(TAG, "undo slot staged but not moved");
            else Log.i(TAG, "undo slot saved " + copied + " files");
        } catch (Exception e) {
            Log.w(TAG, "undo slot failed: " + e.getMessage());
        }
    }
    /** 槽位的存/读放在独立线程；任何失败只提示，不抛出。 */
    static final class QuickSlot {
        private QuickSlot() { }

        static void save(GameActivity owner, int slot) { run(owner, slot, true); }

        static void restore(GameActivity owner, int slot) { run(owner, slot, false); }

        /** 把 undo-0 放回游戏存档位置。 */
        static void restoreUndo(GameActivity owner) {
            File dir = owner.undoSlotDir(0);
            File root = owner.guestSaveExportRootForSlot();
            owner.toast("正在恢复回滚点…");
            new Thread(() -> {
                String failure = null;
                int files = 0;
                try {
                    if (dir == null || !dir.isDirectory()) throw new IOException("还没有回滚点");
                    if (root == null) throw new IOException("找不到存档目录");
                    SaveRestorer.Result result = SaveRestorer.restoreSnapshot(owner, dir, root);
                    if (result == null || !result.ok())
                        throw new IOException(result == null ? "无法恢复" : String.valueOf(result.error));
                    files = result.fileCount;
                } catch (Exception e) {
                    failure = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
                }
                final String problem = failure;
                final int restored = files;
                new Handler(Looper.getMainLooper()).post(() -> {
                    if (problem != null) owner.showFlowMessage("回滚未完成", problem);
                    else owner.showFlowMessage("已回到读档前",
                            "已放回 " + restored + " 个文件。\n\n" + RELOAD_STEPS);
                });
            }, "snk-quick-undo").start();
        }

        private static void run(GameActivity owner, int slot, boolean saving) {
            owner.toast(saving ? "正在写入即时存档…" : "正在恢复即时存档…");
            new Thread(() -> {
                String failure = null;
                int files = 0;
                try {
                    File root = owner.guestSaveExportRootForSlot();
                    File dir = owner.quickSlotDir(slot);
                    File meta = owner.quickSlotMeta(slot);
                    if (root == null || dir == null || meta == null)
                        throw new IOException("找不到存档目录");
                    if (saving) {
                        File[] list = root.listFiles();
                        if (list == null || list.length == 0)
                            throw new IOException("还没有可记录的存档，请先在游戏内保存");
                        owner.saveUndoSlot();
                        File staging = new File(dir.getParentFile(), dir.getName() + ".saving");
                        if (staging.exists()) deleteTree(staging);
                        if (!staging.mkdirs()) throw new IOException("无法创建存档目录");
                        for (File f : list) {
                            if (!f.isFile()) continue;
                            if (f.getName().endsWith(".tmp") || f.getName().endsWith(".bak")) continue;
                            copyFile(f, new File(staging, f.getName()));
                            files++;
                        }
                        if (files == 0) throw new IOException("没有找到存档文件");
                        writeText(new File(staging, "meta.txt"),
                                "即时存档 槽 " + (slot + 1) + " " + timeStamp(System.currentTimeMillis()));
                        // 先换到旁边，新的就位后才删除旧内容；任何一步失败都把旧的放回去。
                        // Never destroy the slot before the replacement is in place; keep rollback.
                        File previous = new File(dir.getParentFile(), dir.getName() + ".previous");
                        if (previous.exists()) deleteTree(previous);
                        if (dir.exists()) {
                            if (!dir.renameTo(previous)) {
                                deleteTree(staging);
                                throw new IOException("无法移动旧槽，原内容保留");
                            }
                        }
                        if (!staging.renameTo(dir)) {
                            if (previous.exists()) previous.renameTo(dir);
                            throw new IOException("无法完成槽位写入，原内容已恢复");
                        }
                        if (previous.exists()) deleteTree(previous);
                        writeText(meta, timeStamp(dir.lastModified()) + "  " + files + " 个文件");
                    } else {
                        if (!dir.isDirectory()) throw new IOException("这个槽位还没有即时存档");
                        // 读档前把当前内容存成撤销点，否则多槽位实际就是覆盖原档。
                        // Snapshot what is about to be replaced, so a restore is still reversible.
                        owner.saveUndoSlot();
                        SaveRestorer.Result result =
                                SaveRestorer.restoreSnapshot(owner, dir, root);
                        if (result == null || !result.ok())
                            throw new IOException(result == null ? "无法恢复" : String.valueOf(result.error));
                        files = result.fileCount;
                    }
                } catch (Exception e) {
                    failure = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
                }
                final String problem = failure;
                final int restored = files;
                new Handler(Looper.getMainLooper()).post(() -> {
                    if (problem != null) {
                        Log.w(TAG, "quick slot " + (slot + 1) + (saving ? " save" : " load") + " failed: " + problem);
                        owner.showFlowMessage("即时存档未完成", problem);
                    } else if (saving) {
                        Log.i(TAG, "quick slot " + (slot + 1) + " saved " + restored + " files");
                        owner.toast("已写入即时存档 槽 " + (slot + 1) + "（" + restored + " 个文件）");
                    } else {
                        Log.i(TAG, "quick slot " + (slot + 1) + " restored " + restored + " files");
                        owner.showFlowMessage("即时存档已恢复",
                                "已放回 " + restored + " 个存档文件。\n\n" + RELOAD_STEPS);
                    }
                });
            }, "snk-quick-slot").start();
        }

        /** 槽位目录与普通快照目录共用的删除。 */
        private static void deleteTree(File dir) {
            File[] kids = dir.listFiles();
            if (kids != null) for (File f : kids) deleteTree(f);
            dir.delete();
        }
    }


    void openSaveCards() {
        final List<File> snaps = snapshots();
        if (snaps.isEmpty()) {
            showFlowMessage("还没有备份", "请先在游戏内保存进度，再打开菜单选择“备份存档”。");
            return;
        }
        ScrollView scroll = new ScrollView(this);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(24, 24, 24, 24);
        scroll.addView(box);

        final File latest = snaps.get(0);
        Button quickBtn = new Button(this);
        quickBtn.setText("恢复最新备份（" + latest.getName() + " · " + timeStamp(latest.lastModified()) + "）");
        quickBtn.setTextSize(14f);
        quickBtn.setTextColor(0xFF00E676);
        quickBtn.setOnClickListener(new SaveCardClick(this, latest));
        box.addView(quickBtn);

        TextView hint = new TextView(this);
        hint.setText("先在游戏系统菜单返回标题，再选择要恢复的备份。恢复完成后选择读取存档。长按可删除备份。");
        hint.setTextSize(12f);
        hint.setPadding(0, 16, 0, 12);
        box.addView(hint);

        for (int i = 0; i < snaps.size(); i++) box.addView(saveCard(snaps.get(i), i == 0));
        saveCardsDialog = CheatMenu.showDialog(new AlertDialog.Builder(this)
                .setTitle("恢复存档备份")
                .setView(scroll)
                .setPositiveButton("关闭", null));
    }

    private View saveCard(final File snap, boolean isLatest) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(8, 12, 8, 12);
        ImageView shot = new ImageView(this);
        Bitmap bmp = BitmapFactory.decodeFile(new File(snap, "thumb.png").getAbsolutePath());
        if (bmp != null) shot.setImageBitmap(bmp);
        row.addView(shot, new LinearLayout.LayoutParams(480, 307));
        LinearLayout txt = new LinearLayout(this);
        txt.setOrientation(LinearLayout.VERTICAL);
        txt.setPadding(24, 0, 0, 0);
        TextView title = new TextView(this);
        title.setText(snap.getName() + "  " + timeStamp(snap.lastModified()) + (isLatest ? " ★ 最新" : ""));
        title.setTextSize(16f);
        if (isLatest) title.setTextColor(0xFF00E676);
        txt.addView(title);
        TextView slotNotice = new TextView(this);
        slotNotice.setText("恢复后请在标题画面读取对应存档");
        slotNotice.setTextSize(11f);
        slotNotice.setTextColor(0xFF80D8FF);
        txt.addView(slotNotice);
        TextView note = new TextView(this);
        note.setText(cardNote(snap));
        note.setTextSize(12f);
        txt.addView(note);
        row.addView(txt);
        row.setOnClickListener(new SaveCardClick(this, snap));
        row.setOnLongClickListener(new SaveCardLongClick(this, snap));
        return row;
    }

    private String cardNote(File snap) {
        File meta = new File(snap, "meta.txt");
        if (!meta.isFile()) return "";
        StringBuilder sb = new StringBuilder();
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(meta), StandardCharsets.UTF_8))) {
            String line;
            while ((line = r.readLine()) != null) sb.append(line).append('\n');
        } catch (Exception e) { Log.w(TAG, "snapshot meta unreadable: " + e.getMessage()); }
        return sb.toString().trim();
    }

    void loadSnapshot(File snap) {
        final File root = guestSaveExportRoot;
        if (root == null || snap == null || !snap.isDirectory()) {
            showFlowMessage("恢复未完成", "找不到存档或备份目录，请重试。");
            return;
        }
        toast("正在恢复存档备份…");
        new Thread(() -> {
            final SaveRestorer.Result result =
                    SaveRestorer.restoreSnapshot(GameActivity.this, snap, root);
            new Handler(Looper.getMainLooper()).post(() -> {
                if (saveCardsDialog != null) saveCardsDialog.dismiss();
                if (result.ok()) {
                    showFlowMessage("备份已恢复，请读档生效",
                            "已恢复 " + result.fileCount + " 个存档文件。\n\n" + RELOAD_STEPS);
                    Log.i(TAG, "quick load: " + snap.getName() + " " + result.fileCount + " files");
                } else {
                    Log.w(TAG, "quick load failed: " + result.error);
                    showFlowMessage("恢复未完成",
                            "旧存档未被替换。请检查存储空间和备份后重试。\n" + result.error);
                }
            });
        }, "snk-snapshot-restore").start();
    }

    private static final class SaveCardClick implements View.OnClickListener {
        private final GameActivity owner; private final File snap;
        SaveCardClick(GameActivity o, File s) { owner = o; snap = s; }
        @Override public void onClick(View v) { owner.loadSnapshot(snap); }
    }

    private static final class SaveCardLongClick implements View.OnLongClickListener {
        private final GameActivity owner; private final File snap;
        SaveCardLongClick(GameActivity o, File s) { owner = o; snap = s; }
        @Override public boolean onLongClick(View v) {
            deleteTree(snap);
            owner.toast("已删除 " + snap.getName());
            if (owner.saveCardsDialog != null) owner.saveCardsDialog.dismiss();
            return true;
        }
    }

    private static void copyFile(File from, File to) throws IOException {
        long size = from.length(), modified = from.lastModified();
        File stage = File.createTempFile(".snk-copy-", ".tmp", to.getParentFile());
        try {
            try (InputStream in = new FileInputStream(from); FileOutputStream out = new FileOutputStream(stage)) {
                byte[] buffer = new byte[65536];
                int n;
                while ((n = in.read(buffer)) > 0) out.write(buffer, 0, n);
                out.getFD().sync();
            }
            if (stage.length() != size || from.length() != size || from.lastModified() != modified)
                throw new IOException("存档正在更新，请在游戏内保存完成后重试");
            stage.setLastModified(modified);
            if (!stage.renameTo(to)) throw new IOException("无法写入目标存档");
        } finally {
            if (stage.exists()) stage.delete();
        }
    }

    private static void deleteTree(File dir) {
        File[] kids = dir.listFiles();
        if (kids != null) for (File f : kids) deleteTree(f);
        dir.delete();
    }

    private static void writeText(File file, String text) {
        try (FileOutputStream os = new FileOutputStream(file)) {
            os.write(text.getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) { Log.w(TAG, "text write failed: " + e.getMessage()); }
    }

    private static String timeStamp(long when) {
        return new SimpleDateFormat("MM-dd HH:mm:ss", Locale.CHINA).format(new Date(when));
    }

    private String snapshotNote(File dest) {
        return "SNK the 1st snapshot " + dest.getName() + " " + timeStamp(dest.lastModified());
    }

    private static final String RELOAD_STEPS = "请在游戏系统菜单返回标题画面，然后选择读取存档即可生效。";

    private void showFlowMessage(String title, String message) {
        CheatMenu.showDialog(new AlertDialog.Builder(this).setTitle(title).setMessage(message).setPositiveButton("确定", null));
    }

    private void toast(String message) {
        Toast.makeText(this, message, Toast.LENGTH_LONG).show();
    }

    private void captureThumbnail(final File dest) {
        if (surface_view == null) return;
        final int w = surface_view.getWidth(), h = surface_view.getHeight();
        if (w <= 0 || h <= 0) return;
        final Bitmap shot = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        try {
            PixelCopy.request(surface_view, shot, new ThumbCopy(dest, shot), new Handler(Looper.getMainLooper()));
        } catch (Exception e) {
            shot.recycle();
            Log.w(TAG, "thumbnail request failed: " + e.getMessage());
        }
    }

    private static final class ThumbCopy implements PixelCopy.OnPixelCopyFinishedListener {
        private final File dest; private final Bitmap source;
        ThumbCopy(File d, Bitmap s) { dest = d; source = s; }
        @Override public void onPixelCopyFinished(int result) {
            if (result != PixelCopy.SUCCESS) { source.recycle(); return; }
            try (FileOutputStream os = new FileOutputStream(dest)) {
                Bitmap small = Bitmap.createScaledBitmap(source, 480, 307, true);
                small.compress(Bitmap.CompressFormat.PNG, 90, os);
                small.recycle();
            } catch (Exception e) { Log.w(TAG, "thumbnail write failed: " + e.getMessage()); }
            finally { source.recycle(); }
        }
    }

    private static final class GuestBootTask implements Runnable {
        private final String image, romfs, log_path, saveRoot;
        GuestBootTask(String image, String romfs, String log_path, String saveRoot) {
            this.image = image; this.romfs = romfs; this.log_path = log_path; this.saveRoot = saveRoot;
        }
        @Override public void run() {
            long thread = -1;
            try {
                thread = saveRoot == null ? GameWindowNative.nativeStartGuest(image, romfs, log_path,
                        GUEST_QUOTA_BYTES, GUEST_STACK_BYTES, GUEST_RESOURCE_BYTES, new String[0])
                        : GameWindowNative.nativeStartInstalledGuest(image, romfs, log_path,
                        GUEST_QUOTA_BYTES, GUEST_STACK_BYTES, GUEST_RESOURCE_BYTES, new String[0], saveRoot);
                Log.i(TAG, "guest_start thread=" + thread + " guest_in_app_process=true transcript=" + log_path);
            } finally {
                GUEST_START.finish(thread >= 0);
                new Handler(Looper.getMainLooper()).post(new GuestStartChanged());
            }
        }
    }

    private static final class GuestStartChanged implements Runnable {
        @Override public void run() {
            GameActivity activity = currentActivity.get();
            if (activity == null || activity.isFinishing() || activity.isDestroyed()) return;
            int state = GUEST_START.get();
            activity.guestStarted = state == GuestStartState.STARTING || state == GuestStartState.STARTED;
            activity.guestStartFailed = state == GuestStartState.FAILED;
            activity.refreshSetup();
            if (state == GuestStartState.STARTED) activity.startGuestWatch();
        }
    }

    private void startGuestWatch() {
        guestWatchHandler.removeCallbacks(guestWatch);
        guestWatchHandler.post(guestWatch);
    }

    private static final class GuestWatch implements Runnable {
        private final WeakReference<GameActivity> activity;
        GuestWatch(GameActivity owner) { activity = new WeakReference<GameActivity>(owner); }
        @Override public void run() {
            GameActivity owner = activity.get();
            if (owner == null || currentActivity.get() != owner || owner.isFinishing() || owner.isDestroyed()) return;
            int state = GameWindowNative.nativeGuestThreadState();
            if (state == 2 || state == 3) {
                owner.guestTerminalState = state;
                owner.refreshSetup();
            } else if (owner.guestStarted) {
                owner.guestWatchHandler.postDelayed(this, 500);
            }
        }
    }

    private static final class VulkanProbeTask implements Runnable {
        @Override public void run() {
            int rc = GameWindowNative.nativeRunVulkanProbe();
            Log.i(TAG, "vulkan_probe rc=" + rc + " (host probe, not a game frame)");
        }
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (currentActivity.get() != this) return;
        Log.i(TAG, "surface_changed format=" + format + " width_px=" + width + " height_px=" + height);
        long[] window = GameWindowNative.setSurface(holder.getSurface());
        if (window != null) {
            Log.i(TAG, "window_readback present=" + window[0]
                    + " pointer=0x" + Long.toHexString(window[1])
                    + " width_px=" + window[2] + " height_px=" + window[3]
                    + " format=" + window[4] + " generation=" + window[5]);
        }
        if (!guestStarted) recheckGame();
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        Log.i(TAG, "surface_destroyed entering");
        surfaceReady = false;
        if (surfaceOwner.get() == this) {
            GameWindowNative.clearSurface();
            surfaceOwner.clear();
            Log.i(TAG, "surface_destroyed native_window_cleared");
        }
    }

    private final Handler exitHandler = new Handler(Looper.getMainLooper());
    @Override public void run() {
        if (isFinishing() || isDestroyed()) return;
        if (GameWindowNative.hostExitReady(false)) finish();
        else exitHandler.postDelayed(this, 50);
    }

    @Override public void onBackPressed() {
        if (touchPad != null && touchPad.menuOpen) {
            touchPad.closeMenu();
            return;
        }
        if (!guestStarted) {
            if (dataInstaller != null && dataInstaller.busy) dataInstaller.cancel();
            else finish();
            return;
        }
        if (GameWindowNative.hostExitReady(true)) finish();
        else { exitHandler.removeCallbacks(this); exitHandler.postDelayed(this, 50); }
    }

    @SuppressWarnings("deprecation")
    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (guestStarted && ((level >= TRIM_MEMORY_RUNNING_MODERATE && level < TRIM_MEMORY_UI_HIDDEN)
                || level >= TRIM_MEMORY_BACKGROUND)) {
            int severity = (level >= TRIM_MEMORY_RUNNING_CRITICAL && level < TRIM_MEMORY_UI_HIDDEN)
                    || level >= TRIM_MEMORY_MODERATE ? 2 : 1;
            GameWindowNative.requestMemoryTrim(severity);
            Log.i(TAG, "memory pressure trim level=" + level + " severity=" + severity);
        }
    }

    @SuppressWarnings("deprecation")
    @Override public void onLowMemory() {
        super.onLowMemory();
        if (guestStarted) GameWindowNative.requestMemoryTrim(2);
    }

    @Override protected void onStop() {
        Log.i(TAG, "lifecycle onStop");
        super.onStop();
    }

    @Override protected void onDestroy() {
        Log.i(TAG, "lifecycle onDestroy");
        cancelActiveSoftKeyboard();
        try { unregisterReceiver(padReceiver); } catch (Throwable ignored) {}
        exitHandler.removeCallbacks(this);
        guestWatchHandler.removeCallbacks(fpsUpdate);
        guestWatchHandler.removeCallbacks(guestWatch);
        guestWatchHandler.removeCallbacks(padShortcutDispatch);
        if (dataInstaller != null) dataInstaller.detach(this);
        if (audioManager != null) audioManager.unregisterAudioDeviceCallback(audioCallback);
        if (surfaceOwner.get() == this) {
            GameWindowNative.clearSurface();
            surfaceOwner.clear();
        }
        if (currentActivity.get() == this) currentActivity.clear();
        super.onDestroy();
    }

    @SuppressWarnings("deprecation")
    private DisplaySnapshot captureDisplaySnapshot() {
        DisplaySnapshot snapshot = new DisplaySnapshot();
        snapshot.captured_elapsed_realtime_ns = SystemClock.elapsedRealtimeNanos();
        DisplayMetrics metrics = getResources().getDisplayMetrics();
        snapshot.density_dpi = metrics.densityDpi;
        snapshot.density = metrics.density;
        View content = findViewById(android.R.id.content);
        if (content != null) {
            snapshot.content_width_px = content.getWidth();
            snapshot.content_height_px = content.getHeight();
        }
        try {
            if (Build.VERSION.SDK_INT >= 30) {
                android.view.WindowMetrics window = getWindowManager().getCurrentWindowMetrics();
                Rect bounds = window.getBounds();
                snapshot.width_px = bounds.width();
                snapshot.height_px = bounds.height();
                snapshot.size_source = "WindowManager.currentWindowMetrics.bounds";
                Insets insets = window.getWindowInsets().getInsetsIgnoringVisibility(
                        WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                snapshot.inset_left_px = insets.left;
                snapshot.inset_top_px = insets.top;
                snapshot.inset_right_px = insets.right;
                snapshot.inset_bottom_px = insets.bottom;
                snapshot.insets_source = DisplaySnapshot.MODERN_INSETS_SOURCE;
                snapshot.insets_measured = true;
            } else {
                View decor = getWindow().getDecorView();
                snapshot.width_px = decor.getWidth();
                snapshot.height_px = decor.getHeight();
                snapshot.size_source = "Window.decorView.measured_bounds";
            }
        } catch (RuntimeException failure) {
            snapshot.error = "Window measurement: " + failure.toString();
        }
        try {
            Display display = Build.VERSION.SDK_INT >= 30
                    ? getDisplay() : getWindowManager().getDefaultDisplay();
            if (display != null) {
                snapshot.display_id = display.getDisplayId();
                snapshot.rotation = display.getRotation();
                snapshot.refresh_rate_hz = display.getRefreshRate();
                snapshot.current_mode_id = display.getMode().getModeId();
            }
        } catch (RuntimeException failure) {
            snapshot.error += " Display measurement: " + failure.toString();
        }
        return snapshot;
    }
}
