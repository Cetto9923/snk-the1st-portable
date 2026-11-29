package org.snk.the1st;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.DialogInterface;
import android.content.SharedPreferences;
import android.util.AtomicFile;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.widget.ListView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.TreeMap;

/** Version-bound code is installed at startup; choices update an atomic runtime mask. */
final class CheatMenu {
    private static final String TAG = "SNK-Cheats";
    private static final String ASSET = "snk-cheats.json";
    private static final String PLAN = "snk-cheats.plan";
    private static final int MAX_PATCHES = 1024;

    private CheatMenu() {}

    private static final class UnsupportedCatalog extends IOException {
        UnsupportedCatalog() { super("live cheat data unavailable"); }
    }

    private static final class Entry {
        final String id, name, group;
        final int bit;

        Entry(JSONObject object) throws Exception {
            id = object.getString("id");
            name = object.getString("name");
            group = object.optString("group", "");
            bit = object.getInt("bit");
            if (id.isEmpty() || name.isEmpty() || bit < 0 || bit > 31) {
                throw new IOException("invalid cheat entry");
            }
        }
    }

    private static final class Catalog {
        final String buildId;
        final long textSize, pointerOffset, validMask, exclusiveMask;
        final JSONArray patches;
        final ArrayList<Entry> entries = new ArrayList<>();

        Catalog(JSONObject object) throws Exception {
            buildId = object.getString("build_id");
            if (!buildId.matches("[0-9a-f]{32}")) throw new IOException("invalid build id");
            textSize = hexWord(object.getString("text_size"));
            if (textSize == 0) throw new IOException("empty text segment");
            JSONObject live = object.optJSONObject("live");
            if (live == null) throw new UnsupportedCatalog();
            pointerOffset = hexWord(live.getString("pointer_offset"));
            validMask = hexWord(live.getString("valid_mask"));
            exclusiveMask = hexWord(live.getString("exclusive_mask"));
            patches = live.getJSONArray("patches");
            if ((pointerOffset & 7) != 0 || pointerOffset < textSize || validMask == 0
                    || (exclusiveMask & ~validMask) != 0
                    || patches.length() == 0 || patches.length() > MAX_PATCHES) {
                throw new IOException("invalid live cheat metadata");
            }
            JSONArray items = object.getJSONArray("entries");
            if (items.length() == 0 || items.length() > 32) throw new IOException("invalid cheat count");
            Set<String> ids = new HashSet<>();
            Set<String> groups = new HashSet<>();
            long entryMask = 0, groupedMask = 0;
            for (int i = 0; i < items.length(); i++) {
                Entry entry = new Entry(items.getJSONObject(i));
                long bit = 1L << entry.bit;
                if (!ids.add(entry.id) || (entryMask & bit) != 0) throw new IOException("duplicate cheat identity");
                entryMask |= bit;
                if (!entry.group.isEmpty()) {
                    groups.add(entry.group);
                    groupedMask |= bit;
                }
                entries.add(entry);
            }
            if (entryMask != validMask || groupedMask != exclusiveMask || groups.size() > 1) {
                throw new IOException("live cheat mask differs from entries");
            }
        }

        boolean matches(File image) throws IOException {
            byte[] header = new byte[0x50];
            try (FileInputStream input = new FileInputStream(image)) {
                int offset = 0;
                while (offset < header.length) {
                    int count = input.read(header, offset, header.length - offset);
                    if (count < 0) throw new IOException("incomplete NSO header");
                    offset += count;
                }
            }
            if (header[0] != 'N' || header[1] != 'S' || header[2] != 'O' || header[3] != '0') {
                throw new IOException("invalid NSO header");
            }
            StringBuilder actual = new StringBuilder();
            for (int i = 0x40; i < 0x50; i++) {
                actual.append(String.format(Locale.US, "%02x", header[i] & 255));
            }
            long size = 0;
            for (int i = 0; i < 4; i++) size |= (long)(header[0x18 + i] & 255) << (8 * i);
            return buildId.equals(actual.toString()) && textSize == size;
        }

        Set<String> selection(SharedPreferences preferences) {
            Set<String> saved = preferences.getStringSet(buildId, new HashSet<String>());
            Set<String> known = new HashSet<>();
            for (Entry entry : entries) if (saved.contains(entry.id)) known.add(entry.id);
            return known;
        }

        long mask(Set<String> selected) throws IOException {
            long mask = 0;
            for (Entry entry : entries) if (selected.contains(entry.id)) mask |= 1L << entry.bit;
            long exclusive = mask & exclusiveMask;
            if ((mask & ~validMask) != 0 || (exclusive & (exclusive - 1)) != 0) {
                throw new IOException("mutually exclusive cheat choices");
            }
            return mask;
        }
    }

    private static long hexWord(String value) throws IOException {
        if (!value.matches("[0-9a-fA-F]{1,8}")) throw new IOException("invalid patch word");
        return Long.parseLong(value, 16);
    }

    private static Catalog load(Activity activity) throws Exception {
        try (InputStream input = activity.getAssets().open(ASSET)) {
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            byte[] buffer = new byte[4096];
            int count;
            while ((count = input.read(buffer)) != -1) {
                if (output.size() + count > 262144) throw new IOException("cheat catalog too large");
                output.write(buffer, 0, count);
            }
            return new Catalog(new JSONObject(output.toString("UTF-8")));
        }
    }

    private static SharedPreferences preferences(Activity activity) {
        return activity.getSharedPreferences("snk-cheats", Activity.MODE_PRIVATE);
    }

    private static void notice(Activity activity, String message) {
        Toast.makeText(activity, message, Toast.LENGTH_LONG).show();
    }

    private static final class GamepadDialogHook
            implements DialogInterface.OnKeyListener, View.OnGenericMotionListener {
        private final AlertDialog dialog;
        private boolean bArmed;
        private int stickX, stickY;

        GamepadDialogHook(AlertDialog dialog) {
            this.dialog = dialog;
        }

        private static int dirOf(float v) {
            return v >= 0.5f ? 1 : v <= -0.5f ? -1 : 0;
        }

        private boolean sendDpad(int keyCode, KeyEvent template) {
            Window w = dialog.getWindow();
            if (w == null) return false;
            long t = template.getEventTime();
            int dev = template.getDeviceId();
            int src = template.getSource();
            KeyEvent down = new KeyEvent(t, t, KeyEvent.ACTION_DOWN, keyCode, 0,
                    template.getMetaState(), dev, 0, 0, src);
            KeyEvent up = new KeyEvent(t, t, KeyEvent.ACTION_UP, keyCode, 0,
                    template.getMetaState(), dev, 0, 0, src);
            boolean handled = w.superDispatchKeyEvent(down);
            w.superDispatchKeyEvent(up);
            return handled;
        }

        @Override public boolean onKey(DialogInterface d, int keyCode, KeyEvent event) {
            if (event.isSystem()) return false;
            int action = event.getAction();
            if (keyCode == KeyEvent.KEYCODE_BUTTON_B || keyCode == KeyEvent.KEYCODE_BACK) {
                if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return true;
                if (action == KeyEvent.ACTION_DOWN) {
                    if (event.getRepeatCount() == 0) bArmed = true;
                } else if (bArmed) {
                    bArmed = false;
                    ((Dialog)d).cancel();
                } else if (keyCode == KeyEvent.KEYCODE_BACK) {
                    ((Dialog)d).cancel();
                }
                return true;
            }
            if (keyCode == KeyEvent.KEYCODE_BUTTON_A) {
                if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return true;
                Window w = dialog.getWindow();
                if (w == null) return false;
                View current = dialog.getCurrentFocus();
                if (current == null) focusInitial(dialog);
                else if (current.isInTouchMode()) current.requestFocusFromTouch();
                KeyEvent center = new KeyEvent(event.getDownTime(), event.getEventTime(), action,
                        KeyEvent.KEYCODE_DPAD_CENTER, event.getRepeatCount(), event.getMetaState(),
                        event.getDeviceId(), 0, event.getFlags(), event.getSource());
                w.superDispatchKeyEvent(center);
                return true;
            }
            return false;
        }

        @Override public boolean onGenericMotion(View v, MotionEvent event) {
            if ((event.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK
                    || event.getAction() != MotionEvent.ACTION_MOVE) return false;
            int hatX = dirOf(event.getAxisValue(MotionEvent.AXIS_HAT_X));
            int hatY = dirOf(event.getAxisValue(MotionEvent.AXIS_HAT_Y));
            int ax = dirOf(event.getAxisValue(MotionEvent.AXIS_X));
            int ay = dirOf(event.getAxisValue(MotionEvent.AXIS_Y));
            int nx = hatX != 0 ? hatX : ax;
            int ny = hatY != 0 ? hatY : ay;
            if (nx == stickX && ny == stickY && nx == 0 && ny == 0) return false;
            long now = event.getEventTime();
            KeyEvent dummy = new KeyEvent(now, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_UNKNOWN, 0,
                    0, event.getDeviceId(), 0, 0, InputDevice.SOURCE_DPAD);
            if (nx != 0 || ny != 0) {
                View current = dialog.getCurrentFocus();
                if (current == null) focusInitial(dialog);
                else if (current.isInTouchMode()) current.requestFocusFromTouch();
            }
            if (nx != stickX) {
                if (nx < 0) sendDpad(KeyEvent.KEYCODE_DPAD_LEFT, dummy);
                else if (nx > 0) sendDpad(KeyEvent.KEYCODE_DPAD_RIGHT, dummy);
                stickX = nx;
            }
            if (ny != stickY) {
                if (ny < 0) sendDpad(KeyEvent.KEYCODE_DPAD_UP, dummy);
                else if (ny > 0) sendDpad(KeyEvent.KEYCODE_DPAD_DOWN, dummy);
                stickY = ny;
            }
            return true;
        }
    }

    private static void focusInitial(AlertDialog dialog) {
        ListView list = dialog.getListView();
        if (list != null && list.getCount() > 0) {
            if (!list.hasFocus() || list.isInTouchMode()) {
                list.requestFocusFromTouch();
                list.setSelection(0);
            }
            return;
        }
        View positive = dialog.getButton(DialogInterface.BUTTON_POSITIVE);
        if (positive != null && (dialog.getCurrentFocus() == null || positive.isInTouchMode())) {
            positive.requestFocusFromTouch();
        }
    }

    static AlertDialog enableGamepad(AlertDialog dialog) {
        GamepadDialogHook hook = new GamepadDialogHook(dialog);
        dialog.setOnKeyListener(hook);
        Window w = dialog.getWindow();
        if (w != null) {
            w.getDecorView().setOnGenericMotionListener(hook);
            w.getDecorView().post(() -> {
                if (dialog.isShowing()) focusInitial(dialog);
            });
        }
        focusInitial(dialog);
        return dialog;
    }

    static AlertDialog showDialog(AlertDialog.Builder builder) {
        AlertDialog dialog = builder.create();
        dialog.show();
        return enableGamepad(dialog);
    }

    private static final class SelectionController implements DialogInterface.OnMultiChoiceClickListener {
        final Activity activity;
        final Catalog catalog;
        final SharedPreferences preferences;
        final boolean[] checked;
        Set<String> accepted;
        AlertDialog dialog;

        SelectionController(Activity activity, Catalog catalog) {
            this.activity = activity;
            this.catalog = catalog;
            preferences = preferences(activity);
            accepted = catalog.selection(preferences);
            checked = new boolean[catalog.entries.size()];
            refresh();
        }

        void refresh() {
            for (int i = 0; i < checked.length; i++) {
                checked[i] = accepted.contains(catalog.entries.get(i).id);
                if (dialog != null) dialog.getListView().setItemChecked(i, checked[i]);
            }
        }

        @Override public void onClick(DialogInterface source, int which, boolean enabled) {
            Set<String> selected = new HashSet<>(accepted);
            Entry entry = catalog.entries.get(which);
            if (enabled) {
                if (!entry.group.isEmpty()) {
                    for (Entry other : catalog.entries) {
                        if (entry.group.equals(other.group)) selected.remove(other.id);
                    }
                }
                selected.add(entry.id);
            } else selected.remove(entry.id);
            apply(selected);
        }

        void apply(Set<String> selected) {
            try {
                long mask = catalog.mask(selected);
                // Commit first, so a disk failure leaves the running mask intact.
                if (!preferences.edit().putStringSet(catalog.buildId, selected).commit()) {
                    boolean restored = preferences.edit().putStringSet(catalog.buildId, accepted).commit();
                    Log.e(TAG, "preference commit failed; previous selection restored=" + restored);
                    throw new IOException("cheat preference commit failed");
                }
                int status = GameWindowNative.setCheatMask(catalog.buildId, (int)mask);
                if (status < 0) {
                    boolean restored = preferences.edit().putStringSet(catalog.buildId, accepted).commit();
                    Log.e(TAG, "live mask rejected status=" + status + " preferencesRestored=" + restored);
                    throw new IOException("live cheat request rejected");
                }
                accepted = new HashSet<>(selected);
                notice(activity, status == 0 ? "已即时应用并保存。" : "已保存，游戏初始化后自动应用。");
                Log.i(TAG, "live choices mask=0x" + Long.toHexString(mask) + " status=" + status);
            } catch (Exception error) {
                Log.e(TAG, "live cheat update failed", error);
                notice(activity, "金手指切换失败，界面已恢复上次选择。");
            }
            refresh();
        }
    }

    static void show(final Activity activity, File image) {
        try {
            final Catalog catalog = load(activity);
            if (image == null || !catalog.matches(image)) {
                showDialog(new AlertDialog.Builder(activity).setTitle("金手指")
                        .setMessage("当前游戏资源版本尚无匹配的金手指。")
                        .setPositiveButton("确定", null));
                return;
            }
            final SelectionController controller = new SelectionController(activity, catalog);
            String[] names = new String[catalog.entries.size()];
            for (int i = 0; i < names.length; i++) names[i] = catalog.entries.get(i).name;
            controller.dialog = new AlertDialog.Builder(activity).setTitle("金手指 · 即时生效")
                    .setMultiChoiceItems(names, controller.checked, controller)
                    .setPositiveButton("完成", null)
                    .setNeutralButton("全部关闭", new DialogInterface.OnClickListener() {
                        @Override public void onClick(DialogInterface dialog, int which) {
                            controller.apply(new HashSet<String>());
                        }
                    })
                    .create();
            controller.dialog.show();
            enableGamepad(controller.dialog);
        } catch (FileNotFoundException missing) {
            notice(activity, "此安装包尚未包含兼容的金手指。");
        } catch (UnsupportedCatalog unsupported) {
            notice(activity, "此安装包缺少实时金手指数据，请安装实时开关版。");
        } catch (Exception error) {
            Log.e(TAG, "cheat menu failed", error);
            notice(activity, "金手指读取失败，请检查游戏资源与安装包。");
        }
    }

    private static void clearPlan(AtomicFile plan) throws IOException {
        plan.delete();
        if (plan.getBaseFile().exists()) throw new IOException("cannot clear previous startup plan");
    }

    /** Install every validated gate at startup, with the persisted initial mask. */
    static boolean prepare(Activity activity, File image, File runtimeDirectory) {
        if (runtimeDirectory == null) {
            Log.e(TAG, "runtime directory unavailable");
            notice(activity, "运行目录不可用，无法准备金手指设置。");
            return false;
        }
        AtomicFile plan = new AtomicFile(new File(runtimeDirectory, PLAN));
        FileOutputStream output = null;
        try {
            Catalog catalog;
            try {
                catalog = load(activity);
            } catch (FileNotFoundException missing) {
                clearPlan(plan);
                return true;
            } catch (UnsupportedCatalog unsupported) {
                clearPlan(plan);
                Log.w(TAG, "live cheat data unavailable; previous plan cleared");
                return true;
            }
            if (!catalog.matches(image)) {
                clearPlan(plan);
                notice(activity, "当前游戏版本与金手指不匹配，已关闭本次金手指。");
                Log.w(TAG, "startup cheats skipped because game build differs");
                return true;
            }
            long mask = catalog.mask(catalog.selection(preferences(activity)));
            TreeMap<Long, long[]> merged = new TreeMap<>();
            for (int i = 0; i < catalog.patches.length(); i++) {
                JSONArray words = catalog.patches.getJSONArray(i);
                if (words.length() != 3) throw new IOException("invalid patch row");
                long offset = hexWord(words.getString(0));
                long expected = hexWord(words.getString(1));
                long replacement = hexWord(words.getString(2));
                if ((offset & 3) != 0) throw new IOException("unaligned patch");
                long[] previous = merged.get(offset);
                if (previous != null) {
                    if (previous[0] != expected) throw new IOException("conflicting patch expectations");
                    if (replacement == expected) continue;
                    if (previous[1] != expected && previous[1] != replacement) {
                        throw new IOException("conflicting patch values");
                    }
                }
                merged.put(offset, new long[]{expected, replacement});
            }
            if (merged.size() > MAX_PATCHES) throw new IOException("too many startup patches");
            for (long offset = catalog.pointerOffset; offset < catalog.pointerOffset + 8; offset += 4) {
                long[] word = merged.get(offset);
                if (word == null || word[0] != 0 || word[1] != 0) throw new IOException("invalid live pointer slot");
            }
            StringBuilder text = new StringBuilder("NSO-TEXT-PATCHES-2\n");
            text.append(catalog.buildId).append('\n').append(Long.toHexString(catalog.textSize)).append('\n');
            text.append(String.format(Locale.US, "%08x %08x %08x %08x\n",
                    catalog.pointerOffset, catalog.validMask, catalog.exclusiveMask, mask));
            for (java.util.Map.Entry<Long, long[]> patch : merged.entrySet()) {
                text.append(String.format(Locale.US, "%08x %08x %08x\n",
                        patch.getKey(), patch.getValue()[0], patch.getValue()[1]));
            }
            output = plan.startWrite();
            output.write(text.toString().getBytes("UTF-8"));
            plan.finishWrite(output);
            output = null;
            Log.i(TAG, "live startup plan prepared build=" + catalog.buildId + " mask=0x"
                    + Long.toHexString(mask) + " words=" + merged.size());
            return true;
        } catch (Exception error) {
            if (output != null) plan.failWrite(output);
            Log.e(TAG, "startup cheat preparation failed", error);
            notice(activity, "金手指设置校验失败，游戏尚未启动。请检查设置后重试。");
            return false;
        }
    }
}
