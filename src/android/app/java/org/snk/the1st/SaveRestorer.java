package org.snk.the1st;

import android.content.Context;
import android.os.Environment;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.Locale;
import java.nio.charset.StandardCharsets;

/**
 * Restores guest save files from a previous export in Download into the game's save root.
 */
final class SaveRestorer {
    private static final String TAG = "SNK-SaveRestore";
    private static final LinkOption NO_LINKS = LinkOption.NOFOLLOW_LINKS;
    private enum Source { EXPORT, SNAPSHOT, LIVE }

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

    static Result restoreFiles(File backupDir, File targetDir) {
        return restoreFiles(backupDir, targetDir, Source.EXPORT);
    }

    static Result restoreSnapshotFiles(File backupDir, File targetDir) {
        return restoreFiles(backupDir, targetDir, Source.SNAPSHOT);
    }

    static Result snapshotFiles(File saveRoot, File targetDir) {
        return restoreFiles(saveRoot, targetDir, Source.LIVE);
    }

    static boolean hasSnapshotData(File saveRoot) throws IOException {
        if (!Files.isDirectory(saveRoot.toPath(), NO_LINKS)) return false;
        Map<String, Path> files = new TreeMap<>();
        collect(saveRoot.toPath(), saveRoot.toPath(), files, Source.LIVE);
        return !files.isEmpty();
    }

    static boolean hasRecoverableSnapshot(File directory) {
        if (directory == null) return false;
        Path target = directory.toPath();
        return Files.isDirectory(target, NO_LINKS) || Files.isDirectory(previousPath(target), NO_LINKS);
    }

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
        return restoreFiles(backupDir, targetDir);
    }

    static Result restoreSnapshot(Context context, File backupDir, File targetDir) {
        if (context == null) return new Result(backupDir, 0, 0, "缺少 context");
        return restoreSnapshotFiles(backupDir, targetDir);
    }

    private static Path previousPath(Path target) {
        return target.resolveSibling(".snk-previous-" + target.getFileName());
    }

    // If the process died between the two directory renames, recover the old
    // directory before a guest can create a fresh, empty save root.
    static synchronized void recoverInterrupted(File directory) throws IOException {
        Path target = directory.toPath();
        Path previous = previousPath(target);
        if (Files.notExists(target, NO_LINKS) && Files.isDirectory(previous, NO_LINKS)) {
            Files.move(previous, target, StandardCopyOption.ATOMIC_MOVE);
        }
    }

    private static synchronized Result restoreFiles(File backupDir, File targetDir,
                                       Source kind) {
        if (backupDir == null || !backupDir.isDirectory())
            return new Result(backupDir, 0, 0, "备份目录不存在：" + backupDir);
        if (targetDir == null)
            return new Result(backupDir, 0, 0, "目标存档目录为空");

        Path staging = null;
        Path previous = null;
        Path target = null;
        try {
            Path source = backupDir.toPath().toRealPath();
            File parent = targetDir.getParentFile();
            if (parent == null || (!parent.isDirectory() && !parent.mkdirs())) {
                throw new IOException("无法创建目标存档父目录");
            }
            Path parentPath = parent.toPath().toRealPath();
            target = parentPath.resolve(targetDir.getName());
            if (target.startsWith(source)) throw new IOException("目标存档不能位于备份目录内");
            if (source.startsWith(target)) throw new IOException("备份目录不能位于目标存档内");

            recoverInterrupted(target.toFile());
            staging = Files.createTempDirectory(parentPath, ".snk-restore-");
            Map<String, byte[]> expected = collectAndVerify(source, staging, kind);
            if (expected.isEmpty()) throw new IOException("备份目录中未发现可还原的文件");

            Map<String, Path> restored = new TreeMap<>();
            collect(staging, staging, restored, Source.EXPORT);
            if (!expected.keySet().equals(restored.keySet())) {
                throw new IOException("临时恢复目录的文件列表与备份不一致");
            }
            long total = 0;
            for (Map.Entry<String, Path> entry : restored.entrySet()) {
                if (!Arrays.equals(expected.get(entry.getKey()), sha256(entry.getValue()))) {
                    throw new IOException("临时恢复目录校验失败：" + entry.getKey());
                }
                total += Files.size(entry.getValue());
            }

            if (Files.exists(target, NO_LINKS)) {
                if (!Files.isDirectory(target, NO_LINKS)) {
                    throw new IOException("目标存档路径不是目录");
                }
                Path rollback = previousPath(target);
                if (Files.exists(rollback, NO_LINKS)) {
                    SaveExporter.cleanup(rollback);
                    if (Files.exists(rollback, NO_LINKS))
                        throw new IOException("无法清理上一次还原的存档副本");
                }
                previous = rollback;
                Files.move(target, previous, StandardCopyOption.ATOMIC_MOVE);
            }
            try {
                Files.move(staging, target, StandardCopyOption.ATOMIC_MOVE);
                staging = null;
            } catch (IOException moveFailure) {
                if (previous != null) {
                    try {
                        Files.move(previous, target, StandardCopyOption.ATOMIC_MOVE);
                        previous = null;
                    } catch (IOException rollbackFailure) {
                        moveFailure.addSuppressed(rollbackFailure);
                    }
                }
                throw moveFailure;
            }

            if (previous != null) {
                SaveExporter.cleanup(previous);
                previous = null;
            }
            Log.i(TAG, "restore complete: count=" + expected.size() + " bytes=" + total
                    + " from=" + backupDir.getAbsolutePath());
            return new Result(backupDir, expected.size(), total, null);
        } catch (IOException | SecurityException | NoSuchAlgorithmException t) {
            Log.e(TAG, "restore failed", t);
            return new Result(backupDir, 0, 0, String.valueOf(t.getMessage()));
        } finally {
            if (staging != null) SaveExporter.cleanup(staging);
            if (previous != null) {
                try {
                    if (!Files.exists(target, NO_LINKS)) {
                        Files.move(previous, target, StandardCopyOption.ATOMIC_MOVE);
                        previous = null;
                    }
                } catch (IOException restoreFailure) {
                    Log.e(TAG, "restore rollback failed", restoreFailure);
                }
                if (previous != null) {
                    Log.e(TAG, "previous save retained at " + previous);
                }
            }
        }
    }

    private static Map<String, byte[]> collectAndVerify(Path source, Path staging,
                                                        Source kind)
            throws IOException, NoSuchAlgorithmException {
        Map<String, Path> files = new TreeMap<>();
        collect(source, source, files, kind);
        Map<String, byte[]> expected = new TreeMap<>();
        for (Map.Entry<String, Path> entry : files.entrySet()) {
            Path copy = staging.resolve(entry.getKey());
            Files.createDirectories(copy.getParent());
            Files.copy(entry.getValue(), copy, NO_LINKS);
            expected.put(entry.getKey(), sha256(entry.getValue()));
        }
        Path manifest = source.resolve("README.txt");
        if (kind == Source.LIVE) {
            Map<String, Path> current = new TreeMap<>();
            collect(source, source, current, kind);
            if (!expected.keySet().equals(current.keySet()))
                throw new IOException("存档列表正在更新，请保存完成后重试");
            for (Map.Entry<String, Path> entry : current.entrySet()) {
                if (!Arrays.equals(expected.get(entry.getKey()), sha256(entry.getValue())))
                    throw new IOException("存档正在更新，请保存完成后重试");
            }
        }
        if (kind == Source.EXPORT && Files.isRegularFile(manifest, NO_LINKS)) {
            List<String> lines = Files.readAllLines(manifest, StandardCharsets.UTF_8);
            if (lines.size() >= 2 && lines.get(0).equals("SNK the 1st save export")
                    && lines.get(1).equals("SHA-256")) {
                List<String> records = new ArrayList<>();
                for (Map.Entry<String, byte[]> entry : expected.entrySet()) {
                    StringBuilder record = new StringBuilder();
                    for (byte b : entry.getValue())
                        record.append(String.format(Locale.ROOT, "%02x", b & 255));
                    records.add(record.append("  ").append(entry.getKey()).toString());
                }
                List<String> declared = new ArrayList<>(lines.subList(2, lines.size()));
                Collections.sort(declared);
                Collections.sort(records);
                if (!declared.equals(records)) throw new IOException("导出清单与存档内容不一致");
            }
        }
        return expected;
    }

    private static void collect(Path root, Path dir, Map<String, Path> files,
                                Source kind) throws IOException {
        try (java.nio.file.DirectoryStream<Path> children = Files.newDirectoryStream(dir)) {
            for (Path path : children) {
                String name = path.getFileName().toString();
                if (name.equals("README.txt")) continue;
                if (kind != Source.EXPORT && path.getParent().equals(root)
                        && (name.equals("meta.txt") || name.equals("thumb.png"))) continue;
                if (kind == Source.LIVE && (name.endsWith(".tmp") || name.endsWith(".bak"))) continue;
                if (Files.isDirectory(path, NO_LINKS)) {
                    collect(root, path, files, kind);
                }
                else if (Files.isRegularFile(path, NO_LINKS)) {
                    files.put(root.relativize(path).toString(), path);
                } else {
                    throw new IOException("备份范围包含非普通文件");
                }
            }
        }
    }

    private static byte[] sha256(Path file) throws IOException, NoSuchAlgorithmException {
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        byte[] buffer = new byte[65536];
        try (InputStream in = Files.newInputStream(file, NO_LINKS)) {
            for (int n; (n = in.read(buffer)) != -1; ) digest.update(buffer, 0, n);
        }
        return digest.digest();
    }
}
