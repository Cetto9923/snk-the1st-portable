package org.snk.the1st;
import java.io.*;
import java.nio.file.*;
import java.util.Arrays;

public final class BundledWarmSeedContract {
    static void check(boolean v) { if (!v) throw new AssertionError(); }
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]); check(root.mkdir());
        File history = new File(root, "vk-pipeline-list.bin");
        byte[] user = {1,2,3}, first = {4,5,6}, second = {7,8,9};
        Files.write(history.toPath(), user);
        File image = new File(root, "image"); Files.write(image.toPath(), new byte[0]);
        String emptyHash = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
        check(BundledWarmSeed.matchesGame(new ByteArrayInputStream(emptyHash.getBytes("US-ASCII")), image));
        Files.write(image.toPath(), user);
        check(!BundledWarmSeed.matchesGame(new ByteArrayInputStream(emptyHash.getBytes("US-ASCII")), image));
        try { BundledWarmSeed.matchesGame(new ByteArrayInputStream(new byte[128]), image); throw new AssertionError(); }
        catch (IOException expected) { }
        BundledWarmSeed.stage(new ByteArrayInputStream(first), root);
        File shaders = new File(root, "shaders"), seed = new File(shaders, BundledWarmSeed.NAME);
        check(Arrays.equals(first, Files.readAllBytes(seed.toPath())));
        check(Arrays.equals(user, Files.readAllBytes(history.toPath())));
        try { BundledWarmSeed.stage(new ByteArrayInputStream(new byte[0]), root); throw new AssertionError(); }
        catch (IOException expected) { }
        check(Arrays.equals(first, Files.readAllBytes(seed.toPath())) && shaders.list().length == 1);
        try { BundledWarmSeed.stage(new InputStream() { public int read() throws IOException { throw new IOException("fault"); } }, root); throw new AssertionError(); }
        catch (IOException expected) { }
        check(Arrays.equals(first, Files.readAllBytes(seed.toPath())) && shaders.list().length == 1);
        try { BundledWarmSeed.stage(new ByteArrayInputStream(new byte[(int)BundledWarmSeed.MAX_BYTES + 1]), root); throw new AssertionError(); }
        catch (IOException expected) { }
        check(Arrays.equals(first, Files.readAllBytes(seed.toPath())) && shaders.list().length == 1);
        BundledWarmSeed.stage(new ByteArrayInputStream(second), root);
        check(Arrays.equals(second, Files.readAllBytes(seed.toPath())));
        File outside = new File(root, "outside"); Files.write(outside.toPath(), user);
        Files.delete(seed.toPath()); Files.createSymbolicLink(seed.toPath(), outside.toPath());
        try { BundledWarmSeed.stage(new ByteArrayInputStream(first), root); throw new AssertionError(); }
        catch (IOException expected) { }
        check(Arrays.equals(user, Files.readAllBytes(outside.toPath())));
        check(Arrays.equals(user, Files.readAllBytes(history.toPath())));
        System.out.println("bundled seed transaction checks passed; host fixture only");
    }
}
