package org.snk.the1st;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/** Read a verified export into a fresh directory. No live save paths are accepted or overwritten. */
final class VerifiedSaveRecovery {
    private static final LinkOption NO_LINKS = LinkOption.NOFOLLOW_LINKS;
    private VerifiedSaveRecovery() {}

    static File restoreNew(File backup, File workspace) throws Exception {
        if (backup == null || workspace == null ||
                !Files.isDirectory(backup.toPath(), NO_LINKS) ||
                !Files.isDirectory(workspace.toPath(), NO_LINKS)) throw new IOException("Missing directory");
        Path source = backup.toPath().toRealPath();
        Path output = workspace.toPath().toRealPath();
        if (output.startsWith(source) || source.startsWith(output))
            throw new IOException("Backup and recovery workspace must be separate");
        Path manifest = source.resolve("README.txt");
        if (!Files.isRegularFile(manifest, NO_LINKS) || Files.size(manifest) > 1048576)
            throw new IOException("Missing or unsupported manifest");
        List<String> lines = Files.readAllLines(manifest, StandardCharsets.UTF_8);
        if (lines.size() < 3 || !lines.get(0).equals("SNK the 1st save export") ||
                !lines.get(1).equals("SHA-256")) throw new IOException("Unsupported manifest");
        Map<String, String> expected = new TreeMap<>();
        for (String line : lines.subList(2, lines.size())) {
            if (line.length() <= 66 || !line.substring(0,66).matches("[a-f0-9]{64}  "))
                throw new IOException("Invalid manifest record");
            String path = line.substring(66);
            for (String part : path.split("/", -1)) {
                if (part.isEmpty() || part.equals(".") || part.equals("..") || part.contains("\\"))
                    throw new IOException("Invalid backup path");
            }
            if (path.equals("README.txt") || expected.put(path, line.substring(0,64)) != null)
                throw new IOException("Duplicate or reserved path");
        }
        Map<String, Path> actual = new TreeMap<>();
        scan(source, source, actual);
        if (!expected.keySet().equals(actual.keySet())) throw new IOException("Backup file set differs from manifest");
        Path run = Files.createTempDirectory(output, "snk-isolated-restore-");
        boolean verified = false;
        try {
            Path result = Files.createDirectory(run.resolve("payload"));
            for (Map.Entry<String, Path> e : actual.entrySet()) {
                Path dest = result.resolve(e.getKey());
                Files.createDirectories(dest.getParent());
                Files.copy(e.getValue(), dest, NO_LINKS);
                if (!Files.isRegularFile(dest, NO_LINKS) || !hex(SaveExporter.sha256(dest)).equals(expected.get(e.getKey())))
                    throw new IOException("Content hash mismatch: " + e.getKey());
            }
            verified = true;
            return result.toFile();
        } finally {
            if (!verified) SaveExporter.cleanup(run);
        }
    }

    private static void scan(Path root, Path dir, Map<String, Path> out) throws IOException {
        try (DirectoryStream<Path> entries = Files.newDirectoryStream(dir)) {
            for (Path p : entries) {
                if (p.equals(root.resolve("README.txt"))) continue;
                if (Files.isDirectory(p, NO_LINKS)) scan(root, p, out);
                else if (Files.isRegularFile(p, NO_LINKS)) out.put(root.relativize(p).toString(), p);
                else throw new IOException("Not a regular backup entry");
            }
        }
    }

    private static String hex(byte[] bytes) {
        StringBuilder h = new StringBuilder(64);
        for (byte b : bytes) h.append(String.format(Locale.ROOT, "%02x", b & 255));
        return h.toString();
    }
}
