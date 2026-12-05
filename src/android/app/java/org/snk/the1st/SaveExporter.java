package org.snk.the1st;

import android.content.Context;
import android.os.Environment;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * Copies the guest save files into the shared Download collection.
 */
final class SaveExporter {
    private static final String TAG = "SNK-SaveExport";

    static final class Result {
        final File directory;
        final int fileCount;
        final long totalBytes;
        final String error;

        Result(File directory, int fileCount, long totalBytes, String error) {
            this.directory = directory;
            this.fileCount = fileCount;
            this.totalBytes = totalBytes;
            this.error = error;
        }

        boolean ok() { return error == null && fileCount > 0; }

        String describe() {
            if (error != null) return "导出失败：" + error;
            return "已导出 " + fileCount + " 个文件，共 " + totalBytes + " 字节至 " + (directory != null ? directory.getAbsolutePath() : "Download");
        }
    }

    private SaveExporter() {}

    static Result export(Context context, File saveRoot) {
        if (context == null) return new Result(null, 0, 0, "缺少 context");
        if (saveRoot == null || !saveRoot.isDirectory())
            return new Result(null, 0, 0, "存档目录不存在：" + saveRoot);
        try {
            File download = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
            if (download == null) return new Result(null, 0, 0, "无法访问公共 Download 目录");
            String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
            File target = new File(download, "SNK-save-" + stamp);
            if (!target.isDirectory() && !target.mkdirs())
                return new Result(null, 0, 0, "无法创建目录 " + target.getAbsolutePath());

            long[] stats = new long[2]; // count, bytes
            copyDirectory(saveRoot, target, stats);

            writeManifest(new File(target, "README.txt"), context, saveRoot, (int)stats[0], stats[1]);
            Log.i(TAG, "export result: count=" + stats[0] + " bytes=" + stats[1] + " target=" + target.getAbsolutePath());
            return new Result(target, (int)stats[0], stats[1], stats[0] == 0 ? "存档目录中未发现文件" : null);
        } catch (Throwable t) {
            Log.e(TAG, "export failed", t);
            return new Result(null, 0, 0, String.valueOf(t.getMessage()));
        }
    }

    private static void copyDirectory(File sourceDir, File targetDir, long[] stats) {
        File[] files = sourceDir.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (f.isDirectory()) {
                File sub = new File(targetDir, f.getName());
                if (sub.isDirectory() || sub.mkdirs()) {
                    copyDirectory(f, sub, stats);
                }
            } else if (f.isFile()) {
                long size = copyFile(f, new File(targetDir, f.getName()));
                if (size >= 0) {
                    stats[0]++;
                    stats[1] += size;
                }
            }
        }
    }

    private static long copyFile(File source, File target) {
        try (InputStream in = new FileInputStream(source);
             OutputStream out = new FileOutputStream(target)) {
            byte[] buffer = new byte[64 * 1024];
            long total = 0;
            int read;
            while ((read = in.read(buffer)) > 0) {
                out.write(buffer, 0, read);
                total += read;
            }
            out.flush();
            return total;
        } catch (IOException | SecurityException e) {
            Log.w(TAG, "copy failed for " + source.getName() + ": " + e.getMessage());
            return -1;
        }
    }

    private static void writeManifest(File manifest, Context context, File saveRoot, int count, long bytes) {
        try (OutputStream out = new FileOutputStream(manifest)) {
            String text = "SNK the 1st save export\n"
                    + "created: " + new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date()) + "\n"
                    + "source: " + saveRoot.getAbsolutePath() + "\n"
                    + "files: " + count + "\n"
                    + "bytes: " + bytes + "\n"
                    + "package: " + context.getPackageName() + "\n"
                    + "device: " + android.os.Build.MANUFACTURER + " " + android.os.Build.MODEL + "\n";
            out.write(text.getBytes("UTF-8"));
            out.flush();
        } catch (IOException | SecurityException e) {
            Log.w(TAG, "manifest write failed: " + e.getMessage());
        }
    }
}
