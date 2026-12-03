package org.snk.the1st;

import java.io.*;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;

/** Install only the APK's optional warm recipe; never modify learned history. */
final class BundledWarmSeed {
    static final String NAME = "vk-pipeline-list.bundled";
    static final long MAX_BYTES = 8L * 1024 * 1024;

    static boolean matchesGame(InputStream expectedInput, File image) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        byte[] buf = new byte[64 * 1024];
        int n;
        while ((n = expectedInput.read(buf, 0, 128 - bytes.size())) != -1) {
            if (n == 0) throw new IOException("Invalid warm seed game identity");
            bytes.write(buf, 0, n);
            if (bytes.size() == 128) throw new IOException("Oversized warm seed game identity");
        }
        String expected = new String(bytes.toByteArray(), StandardCharsets.US_ASCII).trim();
        if (!expected.matches("[0-9a-f]{64}")) throw new IOException("Invalid warm seed game identity");
        MessageDigest digest;
        try { digest = MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException impossible) { throw new IOException(impossible); }
        try (InputStream in = new FileInputStream(image)) {
            while ((n = in.read(buf)) != -1) if (n > 0) digest.update(buf, 0, n);
        }
        StringBuilder actual = new StringBuilder(64);
        for (byte b : digest.digest()) actual.append(String.format(java.util.Locale.ROOT, "%02x", b & 255));
        return expected.equals(actual.toString());
    }

    static void stage(InputStream input, File runtime) throws IOException {
        if (input == null || runtime == null) throw new IOException("Missing warm seed input");
        File shaders = new File(runtime, "shaders");
        if (Files.isSymbolicLink(shaders.toPath()) || (!shaders.isDirectory() && !shaders.mkdir()))
            throw new IOException("Shader runtime directory unavailable");
        File seed = new File(shaders, NAME);
        if (Files.isSymbolicLink(seed.toPath())) throw new IOException("Linked warm seed refused");
        File temp = File.createTempFile(".bundled-warm-", ".tmp", shaders);
        try {
            long total = 0;
            try (FileOutputStream out = new FileOutputStream(temp)) {
                byte[] buffer = new byte[64 * 1024];
                int n;
                while ((n = input.read(buffer)) != -1) {
                    if (n == 0) continue;
                    total += n;
                    if (total > MAX_BYTES) throw new IOException("Bundled warm seed too large");
                    out.write(buffer, 0, n);
                }
                if (total == 0) throw new IOException("Empty bundled warm seed");
                out.getFD().sync();
            }
            Files.move(temp.toPath(), seed.toPath(), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
        } finally { Files.deleteIfExists(temp.toPath()); }
    }
}
