package org.snk.the1st;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.view.Display;
import android.view.KeyEvent;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.UUID;

/** Standalone Java entry point. It can export a report before the native game starts. */
public final class ReportActivity extends Activity {
    private static final int CREATE_REPORT = 4710;
    private ExportState state;
    private TextView status;
    private Button export;
    private Button save;
    private boolean backArmed;

    @Override public void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Object retained = getLastNonConfigurationInstance();
        state = retained instanceof ExportState ? (ExportState)retained : new ExportState();
        state.owner = new WeakReference<ReportActivity>(this);
        setTitle("导出诊断报告");
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        int padding = (int)(24 * getResources().getDisplayMetrics().density);
        layout.setPadding(padding, padding, padding, padding);
        TextView explanation = new TextView(this);
        explanation.setText("生成 ZIP 以分享设备信息、运行日志和系统退出记录。也可以把报告保存到文件。\n\n报告大小最多 16 MiB。");
        explanation.setTextSize(17);
        layout.addView(explanation);
        export = new Button(this);
        export.setOnClickListener(v -> {
            if (state.report != null) shareReport();
            else startExport(null);
        });
        layout.addView(export);
        save = new Button(this);
        save.setText("选择位置并保存 ZIP");
        save.setOnClickListener(v -> chooseDestination());
        layout.addView(save);
        status = new TextView(this);
        status.setTextIsSelectable(true);
        layout.addView(status);
        setContentView(layout);
        export.requestFocus();
        updateUi();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int code = event.getKeyCode(), action = event.getAction();
        if (code == KeyEvent.KEYCODE_BUTTON_B) {
            if (action == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) backArmed = true;
            else if (action == KeyEvent.ACTION_UP && backArmed) { backArmed = false; finish(); }
            return true;
        }
        if (code == KeyEvent.KEYCODE_BUTTON_A && (action == KeyEvent.ACTION_DOWN || action == KeyEvent.ACTION_UP)) {
            KeyEvent center = new KeyEvent(event.getDownTime(), event.getEventTime(), action,
                    KeyEvent.KEYCODE_DPAD_CENTER, event.getRepeatCount(), event.getMetaState(),
                    event.getDeviceId(), 0, event.getFlags(), event.getSource());
            return super.dispatchKeyEvent(center);
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public Object onRetainNonConfigurationInstance() { return state; }

    @Override protected void onDestroy() {
        if (state.owner.get() == this) state.owner.clear();
        super.onDestroy();
    }

    private void updateUi() {
        status.setText(state.message);
        export.setText(state.report == null ? "一键导出并分享 ZIP" : "分享已导出的 ZIP");
        export.setEnabled(!state.busy && !state.choosing);
        save.setEnabled(!state.busy && !state.choosing);
    }

    private void shareReport() {
        Uri report = state.report;
        try {
            Intent send = new Intent(Intent.ACTION_SEND).setType(ReportFileProvider.MIME_TYPE);
            send.putExtra(Intent.EXTRA_STREAM, report);
            send.setClipData(ClipData.newRawUri("诊断报告", report));
            send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(send, "分享诊断报告"));
        } catch (ActivityNotFoundException | SecurityException e) {
            state.message = "无法打开分享界面。可以选择位置保存 ZIP。";
            updateUi();
        }
    }

    private void chooseDestination() {
        if (state.busy || state.choosing) return;
        Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType(ReportFileProvider.MIME_TYPE);
        intent.putExtra(Intent.EXTRA_TITLE, reportName() + ".zip");
        state.choosing = true;
        state.message = "请选择诊断报告的保存位置。";
        updateUi();
        try {
            startActivityForResult(intent, CREATE_REPORT);
        } catch (ActivityNotFoundException | SecurityException e) {
            state.choosing = false;
            state.message = "无法打开文件保存界面：" + describe(e) + "\n请重试。";
            updateUi();
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != CREATE_REPORT) return;
        state.choosing = false;
        if (resultCode != RESULT_OK) {
            state.message = "已取消保存，可以重新选择位置。";
            updateUi();
            return;
        }
        Uri target = data == null ? null : data.getData();
        if (target == null) {
            state.message = "未取得保存位置，请重试。";
            updateUi();
            return;
        }
        startExport(target);
    }

    private void startExport(Uri target) {
        if (state.busy || state.choosing) return;
        state.busy = true;
        state.message = "正在生成诊断 ZIP…";
        updateUi();
        new Thread(new ExportTask(getApplicationContext(), target, state), "snk-diagnostic-report").start();
    }

    private static String reportName() {
        return "SNK-report-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
    }

    private static final class ExportState {
        WeakReference<ReportActivity> owner;
        boolean busy, choosing;
        Uri report;
        String message = "";
    }

    private static final class ExportTask implements Runnable {
        private final Context context;
        private final Uri destination;
        private final ExportState state;
        private final Handler main = new Handler(Looper.getMainLooper());

        ExportTask(Context context, Uri destination, ExportState state) {
            this.context = context;
            this.destination = destination;
            this.state = state;
        }

        private DiagnosticReport.Result writeReport(OutputStream stream) {
            String metadata = buildMetadata(context);
            File external = context.getExternalFilesDir(null);
            File runtime = new File(context.getFilesDir(), "runtime");
            List<DiagnosticReport.Trace> traces = new ArrayList<DiagnosticReport.Trace>();
            String exitHistory = exitHistory(context, traces);
            return DiagnosticReport.write(stream, metadata, exitHistory, external, runtime, traces);
        }

        @Override public void run() {
            DiagnosticReport.Result result;
            Uri shared = null;
            File partial = null;
            try {
                if (destination != null) {
                    try (OutputStream stream = context.getContentResolver().openOutputStream(destination, "w")) {
                        result = writeReport(stream);
                    }
                } else {
                    File directory = ReportFileProvider.directory(context);
                    if (!directory.isDirectory() && !directory.mkdirs() && !directory.isDirectory())
                        throw new IOException("无法创建诊断报告目录");
                    String name = reportName() + "-" + UUID.randomUUID();
                    partial = new File(directory, name + ".pending");
                    File completed = new File(directory, name + ".zip");
                    try (OutputStream stream = new FileOutputStream(partial)) {
                        result = writeReport(stream);
                    }
                    if (result.ok()) {
                        if (!partial.renameTo(completed)) throw new IOException("无法保存诊断 ZIP");
                        shared = ReportFileProvider.uri(context, completed);
                    }
                }
            } catch (Exception e) {
                result = new DiagnosticReport.Result(0, 0, describe(e));
            } finally {
                if (partial != null && partial.exists()) partial.delete();
            }
            final DiagnosticReport.Result finalResult = result;
            final Uri sharedReport = shared;
            main.post(new Runnable() {
                @Override public void run() {
                    state.busy = false;
                    state.message = finalResult.describe();
                    if (sharedReport != null) state.report = sharedReport;
                    ReportActivity current = state.owner.get();
                    if (current != null) {
                        current.updateUi();
                        if (sharedReport != null && current.hasWindowFocus()) current.shareReport();
                    }
                }
            });
        }
    }

    private static String buildMetadata(Context context) {
        StringBuilder text = new StringBuilder();
        text.append("SNK the 1st diagnostic metadata\n");
        text.append("created=").append(new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssXXX", Locale.US).format(new Date())).append('\n');
        text.append("package=").append(context.getPackageName()).append('\n');
        try {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            text.append("version_name=").append(info.versionName).append('\n');
            text.append("version_code=").append(Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode).append('\n');
        } catch (Exception e) { text.append("package_info=").append(describe(e)).append('\n'); }
        text.append("device=").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append('\n');
        text.append("brand=").append(Build.BRAND).append('\n');
        text.append("product=").append(Build.PRODUCT).append('\n');
        text.append("hardware=").append(Build.HARDWARE).append('\n');
        text.append("board=").append(Build.BOARD).append('\n');
        if (Build.VERSION.SDK_INT >= 31) text.append("soc_model=").append(Build.SOC_MODEL).append('\n');
        text.append("fingerprint=").append(Build.FINGERPRINT).append('\n');
        text.append("android_version=").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        text.append("supported_abis=").append(String.join(",", Build.SUPPORTED_ABIS)).append('\n');
        try {
            long pageSize = android.system.Os.sysconf(android.system.OsConstants._SC_PAGESIZE);
            text.append("host_page_size=").append(pageSize).append('\n');
        } catch (Throwable ignored) { }
        try {
            ActivityManager am = (ActivityManager)context.getSystemService(Context.ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                text.append("ram_total_mib=").append(mi.totalMem / (1024L * 1024L))
                        .append("\nram_avail_mib=").append(mi.availMem / (1024L * 1024L))
                        .append("\nram_low_memory=").append(mi.lowMemory).append('\n');
            }
        } catch (Throwable ignored) { }
        try {
            android.content.SharedPreferences prefs = context.getSharedPreferences("GameActivity", Context.MODE_PRIVATE);
            text.append("pref_frame_rate_limit=").append(prefs.getInt("frame_rate_limit", 0))
                    .append("\npref_render_height=").append(prefs.getInt("render_height", 0))
                    .append("\npref_reverse_landscape=").append(prefs.getBoolean("reverse_landscape", false)).append('\n');
        } catch (Throwable ignored) { }
        try {
            File external = context.getExternalFilesDir(null);
            String soc = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : Build.HARDWARE;
            String override = profileOverride(external);
            int smallest = context.getResources().getConfiguration().smallestScreenWidthDp;
            android.view.WindowManager windows = (android.view.WindowManager)context.getSystemService(Context.WINDOW_SERVICE);
            Display display = windows == null ? null : windows.getDefaultDisplay();
            Display.Mode mode = display == null ? null : display.getMode();
            if (mode != null) text.append("display_mode=")
                    .append(mode.getPhysicalWidth()).append('x').append(mode.getPhysicalHeight())
                    .append('@').append(mode.getRefreshRate()).append("\n");
            int width = DeviceProfile.formFactorWidthDp(mode == null ? 0 : mode.getPhysicalWidth(),
                    mode == null ? 0 : mode.getPhysicalHeight(), DisplayMetrics.DENSITY_DEVICE_STABLE, smallest);
            DeviceProfile profile = DeviceProfile.select(soc, Build.MODEL, width, override);
            text.append("\nprofile=").append(profile.id)
                    .append("\nprofile_target_fps=").append(profile.targetFps)
                    .append("\nprofile_render_size=").append(profile.renderTierWidth()).append('x').append(profile.renderTierHeight());
        } catch (Exception e) { text.append("\nprofile=unavailable ").append(describe(e)); }
        return text.append('\n').toString();
    }

    private static String profileOverride(File external) throws IOException {
        if (external == null) return "";
        File source = new File(external.getCanonicalFile(), "device-profile");
        if (!source.isFile() || !source.getCanonicalFile().equals(source)) return "";
        byte[] buffer = new byte[128];
        try (FileInputStream input = new FileInputStream(source)) {
            int count = input.read(buffer);
            if (count <= 0) return "";
            String[] words = new String(buffer, 0, count, StandardCharsets.UTF_8).trim().split("\\s+", 2);
            String word = words[0];
            return word.matches("[A-Za-z0-9_]{1,32}") ? word : "";
        }
    }

    private static String exitHistory(Context context, List<DiagnosticReport.Trace> traces) {
        if (Build.VERSION.SDK_INT < 30) return "unavailable: historical exit reasons require Android API 30 or newer\n";
        return ExitHistoryApi30.collect(context, traces);
    }

    private static final class ExitHistoryApi30 {
        static String collect(Context context, List<DiagnosticReport.Trace> traces) {
            try {
                ActivityManager manager = (ActivityManager)context.getSystemService(Context.ACTIVITY_SERVICE);
                if (manager == null) return "unavailable: ActivityManager unavailable\n";
                List<ApplicationExitInfo> exits = manager.getHistoricalProcessExitReasons(context.getPackageName(), 0, 8);
                if (exits == null || exits.isEmpty()) return "unavailable: no historical exit records returned for this package\n";
                StringBuilder text = new StringBuilder("package=" + context.getPackageName() + "\n");
                for (int i = 0; i < Math.min(8, exits.size()); i++) {
                    ApplicationExitInfo exit = exits.get(i);
                    String description = exit.getDescription();
                    if (description != null && description.length() > 4096) description = description.substring(0, 4096) + " [truncated]";
                    text.append("\nexit=").append(i + 1)
                            .append("\nreason=").append(exit.getReason()).append(" (").append(reasonName(exit.getReason())).append(')')
                            .append("\nstatus=").append(exit.getStatus()).append("\ntimestamp_ms=").append(exit.getTimestamp())
                            .append("\npid=").append(exit.getPid()).append("\nprocess=").append(exit.getProcessName())
                            .append("\nimportance=").append(exit.getImportance()).append("\npss_kib=").append(exit.getPss())
                            .append("\nrss_kib=").append(exit.getRss()).append("\ndescription=").append(description).append('\n');
                    traces.add(Build.VERSION.SDK_INT >= 31 ? TraceApi31.open(exit)
                            : new DiagnosticReport.Trace(null, "system trace collection requires Android API 31 or newer"));
                }
                return text.toString();
            } catch (Exception e) { return "unavailable: " + describe(e) + "\n"; }
        }

        private static String reasonName(int reason) {
            switch (reason) {
                case 1: return "EXIT_SELF";
                case 2: return "SIGNALED";
                case 3: return "LOW_MEMORY";
                case 4: return "CRASH";
                case 5: return "CRASH_NATIVE";
                case 6: return "ANR";
                case 7: return "INITIALIZATION_FAILURE";
                case 8: return "PERMISSION_CHANGE";
                case 9: return "EXCESSIVE_RESOURCE_USAGE";
                case 10: return "USER_REQUESTED";
                case 11: return "USER_STOPPED";
                case 12: return "DEPENDENCY_DIED";
                case 13: return "OTHER";
                case 14: return "FREEZER";
                default: return "UNKNOWN";
            }
        }
    }

    private static final class TraceApi31 {
        static DiagnosticReport.Trace open(ApplicationExitInfo exit) {
            try {
                InputStream input = exit.getTraceInputStream();
                return new DiagnosticReport.Trace(input, input == null ? "system returned no trace for this exit" : null);
            } catch (Exception e) { return new DiagnosticReport.Trace(null, describe(e)); }
        }
    }

    private static String describe(Exception error) {
        String message = error.getMessage();
        return error.getClass().getSimpleName() + (message == null ? "" : " " + message);
    }
}
