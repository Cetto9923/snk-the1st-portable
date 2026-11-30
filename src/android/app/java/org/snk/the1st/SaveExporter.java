package org.snk.the1st;

import android.content.Context;
import android.os.Environment;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.UUID;
import java.io.InputStream;

/** Publishes an export only after all source bytes match the private staging copy. */
final class SaveExporter {
    private static final String TAG = "SNK-SaveExport";
    private static final LinkOption NO_LINKS = LinkOption.NOFOLLOW_LINKS;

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
            return ok() ? "已导出 " + fileCount + " 个文件，共 " + totalBytes + " 字节至 " + directory
                    : "导出失败：" + error;
        }
    }

    private SaveExporter() {}

    static File runtimeRoot(boolean managed, File internalFiles, File guestFiles) {
        File parent = managed ? internalFiles : guestFiles;
        return parent == null ? null : new File(parent, managed ? "saves" : "codex-local-save");
    }

    static Result export(Context context, File saveRoot) {
        if (context == null) return new Result(null, 0, 0, "缺少 context");
        return exportTo(saveRoot, Environment.getExternalStoragePublicDirectory(
                Environment.DIRECTORY_DOWNLOADS));
    }

    static Result exportTo(File source, File download) {
        Path staging = null;
        try {
            if (source == null || !Files.isDirectory(source.toPath(), NO_LINKS))
                throw new IOException("存档目录不存在");
            if (download == null) throw new IOException("无法访问 Download 目录");
            Path root = source.toPath().toRealPath();
            Path dest = download.toPath().toRealPath();
            if (dest.startsWith(root)) throw new IOException("备份目标不能位于原存档内");
            String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
            Path target = dest.resolve("SNK-save-" + stamp + "-" + UUID.randomUUID());
            staging = Files.createTempDirectory(dest, ".snk-export-");
            Map<String, Path> original = new TreeMap<>();
            collect(root, root, original);
            if (original.isEmpty()) throw new IOException("存档目录中未发现文件");
            if (original.containsKey("README.txt")) throw new IOException("源目录与备份清单同名");

            Map<String, byte[]> hashes = new TreeMap<>();
            long total = 0;
            for (Map.Entry<String, Path> entry : original.entrySet()) {
                Path copy = staging.resolve(entry.getKey());
                Files.createDirectories(copy.getParent());
                Files.copy(entry.getValue(), copy, NO_LINKS);
                if (!Files.isRegularFile(copy, NO_LINKS)) throw new IOException("存档类型发生变化");
                hashes.put(entry.getKey(), sha256(copy));
                total += Files.size(copy);
            }

            Map<String, Path> current = new TreeMap<>();
            collect(root, root, current);
            if (!hashes.keySet().equals(current.keySet()))
                throw new IOException("存档文件列表在导出期间发生变化，请在标题画面重试");
            StringBuilder manifest = new StringBuilder("SNK the 1st save export\nSHA-256\n");
            for (Map.Entry<String, Path> entry : current.entrySet()) {
                byte[] expected = hashes.get(entry.getKey());
                if (!Arrays.equals(expected, sha256(entry.getValue())))
                    throw new IOException("存档在导出期间发生变化，请在标题画面重试");
                for (byte b : expected) manifest.append(String.format(Locale.ROOT, "%02x", b & 255));
                manifest.append("  ").append(entry.getKey()).append('\n');
            }
            Files.write(staging.resolve("README.txt"), manifest.toString().getBytes(StandardCharsets.UTF_8));
            Files.move(staging, target, StandardCopyOption.ATOMIC_MOVE);
            staging = null;
            return new Result(target.toFile(), original.size(), total, null);
        } catch (IOException | SecurityException | NoSuchAlgorithmException e) {
            return new Result(null, 0, 0, String.valueOf(e.getMessage()));
        } finally {
            if (staging != null) cleanup(staging);
        }
    }

    private static void collect(Path root, Path dir, Map<String, Path> files) throws IOException {
        try (java.nio.file.DirectoryStream<Path> children = Files.newDirectoryStream(dir)) {
            for (Path path : children) {
                if (Files.isDirectory(path, NO_LINKS)) collect(root, path, files);
                else if (Files.isRegularFile(path, NO_LINKS)) files.put(root.relativize(path).toString(), path);
                else throw new IOException("备份范围包含非普通文件");
            }
        }
    }

    static byte[] sha256(Path file) throws IOException, NoSuchAlgorithmException {
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        byte[] buffer = new byte[65536];
        try (InputStream in = Files.newInputStream(file, NO_LINKS)) {
            for (int n; (n = in.read(buffer)) != -1; ) digest.update(buffer, 0, n);
        }
        return digest.digest();
    }

    static void cleanup(Path path) {
        try {
            if (Files.isDirectory(path, NO_LINKS)) {
                try (java.nio.file.DirectoryStream<Path> children = Files.newDirectoryStream(path)) {
                    for (Path child : children) cleanup(child);
                }
            }
            Files.deleteIfExists(path);
        } catch (IOException | SecurityException e) {
            Log.w(TAG, "Could not remove unpublished save staging directory", e);
        }
    }
}
