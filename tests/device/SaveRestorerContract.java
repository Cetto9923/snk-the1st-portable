package org.snk.the1st;

import android.content.Context;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;

public final class SaveRestorerContract {
    private static void write(File root, String name, String text) throws Exception {
        File file = new File(root, name);
        File parent = file.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs())
            throw new AssertionError("mkdirs: " + parent);
        Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
    }

    private static String read(File root, String name) throws Exception {
        return new String(Files.readAllBytes(new File(root, name).toPath()),
                StandardCharsets.UTF_8);
    }

    private static void expect(String actual, String expected, String message) {
        if (expected == null ? actual != null : !expected.equals(actual)) {
            throw new AssertionError(message + ": expected=" + expected + " actual=" + actual);
        }
    }

    public static void main(String[] args) throws Exception {
        File temp = Files.createTempDirectory("save-restorer-contract").toFile();
        try {
            File backup = new File(temp, "SNK-save-backup");
            File target = new File(temp, "saves");
            if (!backup.mkdirs() || !target.mkdirs()) throw new AssertionError("mkdirs");
            write(backup, "save000.dat", "new-slot-0");
            write(backup, "nested/save001.dat", "new-slot-1");
            write(backup, "README.txt", "manifest metadata");
            write(target, "save000.dat", "old-slot-0");
            write(target, "keep.dat", "old-only-file");

            SaveRestorer.Result restored = SaveRestorer.restoreFiles(backup, target);
            expect(restored.error, null, "normal restore failed: " + restored.error);
            if (restored.fileCount != 2) throw new AssertionError("file count");
            expect(read(target, "save000.dat"), "new-slot-0", "slot0");
            expect(read(target, "nested/save001.dat"), "new-slot-1", "slot1");
            if (new File(target, "keep.dat").exists())
                throw new AssertionError("old file survived directory replacement");
            if (new File(target, "README.txt").exists())
                throw new AssertionError("manifest was restored as save data");

            write(backup, "nested/save001.dat", "replacement");
            SaveRestorer.Result snapshot = SaveRestorer.restoreSnapshotFiles(backup, target);
            expect(snapshot.error, null, "snapshot restore failed: " + snapshot.error);
            expect(read(target, "nested/save001.dat"), "replacement", "snapshot bytes");

            File live = new File(temp, "codex-local-save");
            File quickSlot = new File(temp, "slot-00");
            write(live, "savedata/save000/data.dat", "first");
            write(live, "savedata/save000/data.dat.tmp", "in-flight");
            write(live, "savedata/save000/data.dat.bak", "previous");
            SaveRestorer.Result captured = SaveRestorer.snapshotFiles(live, quickSlot);
            expect(captured.error, null, "capture nested snapshot");
            if (captured.fileCount != 1) throw new AssertionError("transient files captured");
            expect(read(quickSlot, "savedata/save000/data.dat"), "first", "nested snapshot");
            write(live, "savedata/save000/data.dat", "second");
            expect(SaveRestorer.snapshotFiles(live, quickSlot).error, null, "overwrite snapshot");
            expect(read(quickSlot, "savedata/save000/data.dat"), "second", "overwritten bytes");
            expect(SaveRestorer.snapshotFiles(new File(temp, "missing"), quickSlot).ok() ? "ok" : null,
                    null, "missing source accepted");
            expect(read(quickSlot, "savedata/save000/data.dat"), "second", "failed snapshot lost slot");

            File rollback = new File(temp, ".snk-previous-" + target.getName());
            Files.move(target.toPath(), rollback.toPath());
            SaveRestorer.recoverInterrupted(target);
            expect(read(target, "nested/save001.dat"), "replacement", "interrupted rename recovery");
            write(backup, "README.txt", "SNK the 1st save export\nSHA-256\n");
            if (SaveRestorer.restoreFiles(backup, target).error == null)
                throw new AssertionError("corrupt export manifest accepted");
            expect(read(target, "nested/save001.dat"), "replacement", "manifest rejection");
            write(backup, "README.txt", "legacy metadata");

            File invalid = new File(backup, "broken");
            if (!invalid.mkdirs()) throw new AssertionError("mkdirs invalid");
            Files.createSymbolicLink(new File(invalid, "link").toPath(),
                    new File(target, "save000.dat").toPath());
            SaveRestorer.Result rejected = SaveRestorer.restoreFiles(backup, target);
            if (rejected.error == null) throw new AssertionError("symlink backup was accepted");
            expect(read(target, "save000.dat"), "new-slot-0", "failed restore replaced target");
            expect(read(target, "nested/save001.dat"), "replacement", "failed restore changed target");
        } finally {
            SaveExporter.cleanup(temp.toPath());
        }
        System.out.println("SAVE_RESTORER_CONTRACT_OK");
    }
}
