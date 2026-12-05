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
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;

/**
 * Restores guest save files from a previous export in Download into the game's save root.
 */
final class SaveRestorer {
    private static final String TAG = "SNK-SaveRestore";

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
            if (error != null) return "还原失败：" + error;
            return "已从 " + (directory != null ? directory.getName() : "备份") + " 还原 " + fileCount + " 个文件，共 " + totalBytes + " 字节";
        }
    }

    private SaveRestorer() {}

    static List<File> listBackupDirectories() {
        List<File> list = new ArrayList<File>();
        try {
            File download = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
            if (download != null && download.isDirectory()) {
                File[] children = download.listFiles();
                if (children != null) {
                    for (File f : children) {
                        if (f.isDirectory() && (f.getName().startsWith("SNK-save-") || f.getName().startsWith("FFRS-save-"))) {
                            list.add(f);
                        }
                    }
                    Collections.sort(list, new Comparator<File>() {
                        @Override public int compare(File a, File b) {
                            return Long.compare(b.lastModified(), a.lastModified());
                        }
                    });
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "listBackupDirectories failed: " + t.getMessage());
        }
        return list;
    }

    static Result restore(Context context, File backupDir, File targetDir) {
        if (context == null) return new Result(backupDir, 0, 0, "缺少 context");
        if (backupDir == null || !backupDir.isDirectory())
            return new Result(backupDir, 0, 0, "备份目录不存在：" + backupDir);
        if (targetDir == null)
            return new Result(backupDir, 0, 0, "目标存档目录为空");

        if (!targetDir.isDirectory() && !targetDir.mkdirs()) {
            return new Result(backupDir, 0, 0, "无法创建目标存档目录：" + targetDir.getAbsolutePath());
        }

        try {
            long[] stats = new long[2]; // count, bytes
            copyDirectory(backupDir, targetDir, stats);

            if (stats[0] == 0) {
                return new Result(backupDir, 0, 0, "备份目录中未发现可还原的文件");
            }
            Log.i(TAG, "restore complete: count=" + stats[0] + " bytes=" + stats[1] + " from=" + backupDir.getAbsolutePath());
            return new Result(backupDir, (int)stats[0], stats[1], null);
        } catch (Throwable t) {
            Log.e(TAG, "restore failed", t);
            return new Result(backupDir, 0, 0, String.valueOf(t.getMessage()));
        }
    }

    private static void copyDirectory(File sourceDir, File targetDir, long[] stats) {
        File[] files = sourceDir.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (f.getName().equals("README.txt")) continue;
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
}
