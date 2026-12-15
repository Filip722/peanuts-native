package dev.nxnative.android;

import java.io.DataInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.channels.OverlappingFileLockException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;

/** Private per-build cache. Only the packer writes here. Publish the slot and pin together. */
final class Arm32Store {
    interface Writer { void write(File codeDir, File receipt) throws IOException; }

    static final class Selection {
        final File dir;
        final byte[] pin;
        Selection(Path dir, byte[] pin) { this.dir = dir.toFile(); this.pin = pin; }

        // A comparison token only. The launch process still obtains its pin
        // exclusively from the private record and verifies the entire file.
        byte[] token() throws IOException {
            try {
                return MessageDigest.getInstance("SHA-256").digest(pin);
            } catch (NoSuchAlgorithmException e) {
                throw new IOException("SHA-256 unavailable", e);
            }
        }

        void requireMatch(byte[] checked) throws IOException {
            if (checked == null || !MessageDigest.isEqual(token(), checked))
                throw new IOException("ARM32 code changed. Reopen the game to check it again.");
        }
    }

    private final Path root;

    Arm32Store(File noBackupDir) {
        root = noBackupDir.toPath().resolve("arm32-v1");
    }

    private Path build(long title, long version) throws IOException {
        if (title == 0 || version < 0 || version > 0xffffffffL) throw new IOException("Invalid ARM32 identity");
        return root.resolve(String.format(Locale.ROOT, "%016X-%08X", title, version));
    }

    private static void directory(Path dir, boolean create) throws IOException {
        if (create) Files.createDirectories(dir);
        if (!Files.isDirectory(dir, LinkOption.NOFOLLOW_LINKS)) throw new IOException("Invalid ARM32 storage");
    }

    private static byte[] read(Path file, int size) throws IOException {
        if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS)) throw new IOException("Missing ARM32 identity");
        byte[] record = new byte[size];
        try (DataInputStream in = new DataInputStream(Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS))) {
            in.readFully(record);
            if (in.read() != -1) throw new IOException("Oversize ARM32 identity");
        }
        return record;
    }

    private static void check(long title, long version, byte[] pin) throws IOException {
        ByteBuffer id = ByteBuffer.wrap(pin).order(ByteOrder.LITTLE_ENDIAN);
        if (id.getLong() != title || Integer.toUnsignedLong(id.getInt()) != version)
            throw new IOException("ARM32 package belongs to a different build");
    }

    private static int slot(byte[] record) throws IOException {
        if (record[76] != 0 && record[76] != 1) throw new IOException("Invalid ARM32 slot");
        return record[76];
    }

    Selection resolve(long title, long version) throws IOException {
        Path base = build(title, version);
        directory(root, false);
        directory(base, false);
        byte[] record = read(base.resolve("current"), 77);
        byte[] pin = java.util.Arrays.copyOf(record, 76);
        check(title, version, pin);
        Path code = base.resolve("code" + slot(record));
        Arm32Package.verify(code.toFile(), pin);
        return new Selection(code, pin);
    }

    Selection prepare(long title, long version, Writer writer) throws IOException {
        Path base = build(title, version);
        directory(root, true);
        directory(base, true);
        try (FileChannel guard = FileChannel.open(base.resolve("lock"), StandardOpenOption.CREATE,
                StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS);
             java.nio.channels.FileLock lock = guard.tryLock()) {
            if (lock == null) throw new IOException("ARM32 preparation in progress");
            Path active = base.resolve("current");
            int next = Files.notExists(active, LinkOption.NOFOLLOW_LINKS) ? 0 : 1 - slot(read(active, 77));
            Path code = base.resolve("code" + next);
            directory(code, true);
            Path receipt = base.resolve("receipt"), pending = base.resolve("pending");
            Files.deleteIfExists(receipt);
            Files.deleteIfExists(pending);
            Files.deleteIfExists(code.resolve("arm32.pack"));
            try {
                writer.write(code.toFile(), receipt.toFile());
                byte[] pin = read(receipt, 76);
                check(title, version, pin);
                Arm32Package.verify(code.toFile(), pin);
                byte[] record = java.util.Arrays.copyOf(pin, 77);
                record[76] = (byte)next;
                Files.write(pending, record, StandardOpenOption.CREATE_NEW, StandardOpenOption.SYNC);
                Files.move(pending, active, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
                return new Selection(code, pin);
            } finally {
                Files.deleteIfExists(receipt);
                Files.deleteIfExists(pending);
            }
        } catch (OverlappingFileLockException e) {
            throw new IOException("ARM32 preparation in progress", e);
        }
    }
}
