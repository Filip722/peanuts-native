package dev.nxnative.android;

import java.io.*;
import java.nio.*;
import java.nio.file.*;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.Arrays;

public class Arm32StoreTest {
    interface Act { void run() throws IOException; }

    static void expectFail(Act a, String msg) {
        try { a.run(); throw new AssertionError(msg); } catch (IOException ignored) {}
    }

    static void clean(Path root) throws IOException {
        if (!Files.exists(root, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<>() {
            @Override public FileVisitResult visitFile(Path f, BasicFileAttributes a) throws IOException {
                Files.deleteIfExists(f); return FileVisitResult.CONTINUE;
            }
            @Override public FileVisitResult postVisitDirectory(Path d, IOException e) throws IOException {
                if (e != null) throw e;
                Files.deleteIfExists(d); return FileVisitResult.CONTINUE;
            }
        });
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 3) throw new IllegalArgumentException("Need bin, pin, altBin");
        byte[] bin = Files.readAllBytes(Path.of(args[0]));
        byte[] pin = Files.readAllBytes(Path.of(args[1]));
        byte[] alt = Files.readAllBytes(Path.of(args[2]));
        if (pin.length != 76) throw new AssertionError("Pin must be 76 bytes");
        ByteBuffer bb = ByteBuffer.wrap(pin).order(ByteOrder.LITTLE_ENDIAN);
        long title = bb.getLong(0), ver = Integer.toUnsignedLong(bb.getInt(8));
        Path root = Files.createTempDirectory("arm32test_");
        try {
            Arm32Store s = new Arm32Store(root.toFile());
            expectFail(() -> s.resolve(title, ver), "first use absent");
            expectFail(() -> s.prepare(title, ver, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), bin);
                Files.write(r.toPath(), Arrays.copyOf(pin, 10));
            }), "truncated receipt");
            expectFail(() -> s.prepare(title, ver, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), bin);
            }), "missing receipt");
            expectFail(() -> s.prepare(title, ver, (d, r) -> { throw new IOException("boom"); }), "gen exception");
            expectFail(() -> s.prepare(title, ver, (d, r) -> {
                Files.write(r.toPath(), pin);
            }), "malformed code");
            expectFail(() -> s.prepare(title, ver, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), alt);
                Files.write(r.toPath(), pin);
            }), "body mismatch");

            Arm32Store.Selection published = s.prepare(title, ver, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), bin);
                Files.write(r.toPath(), pin);
            });
            Arm32Store s2 = new Arm32Store(root.toFile());
            Arm32Store.Selection sel = s2.resolve(title, ver);
            if (!Arrays.equals(sel.pin, pin) || !Files.isRegularFile(sel.dir.toPath().resolve("arm32.pack")))
                throw new AssertionError("reopen mismatch");

            byte[] checked = published.token();
            sel.requireMatch(checked);
            expectFail(() -> sel.requireMatch(null), "missing check");
            expectFail(() -> sel.requireMatch(pin), "raw pin in place of check");
            byte[] different = pin.clone();
            different[different.length - 1] ^= 1;
            Arm32Store.Selection changed = new Arm32Store.Selection(sel.dir.toPath(), different);
            expectFail(() -> changed.requireMatch(checked), "changed code under same title and version");

            expectFail(() -> s2.resolve(title + 1, ver), "wrong title");
            expectFail(() -> s2.resolve(title, ver + 1), "wrong version");

            expectFail(() -> s2.prepare(title, ver + 1, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), alt);
                Files.write(r.toPath(), pin);
            }), "failed update");
            if (!Arrays.equals(s2.resolve(title, ver).pin, pin)) throw new AssertionError("lost prior state");

            long title2 = title ^ 0x55L;
            expectFail(() -> s2.prepare(title2, ver, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), bin);
                Files.write(r.toPath(), pin);
            }), "wrong selected title");
            expectFail(() -> s2.prepare(title, ver, (d, r) -> {
                Files.write(d.toPath().resolve("arm32.pack"), alt);
                Files.write(r.toPath(), pin);
            }), "failed replacement");
            if (!Arrays.equals(s2.resolve(title, ver).pin, pin)) throw new AssertionError("lost active build");
            s2.prepare(title, ver, (d, r) -> {
                expectFail(() -> s.prepare(title, ver, (x, y) -> {}), "concurrent writer");
                if (!s.resolve(title, ver).dir.equals(sel.dir)) throw new AssertionError("early publication");
                Files.write(d.toPath().resolve("arm32.pack"), bin);
                Files.write(r.toPath(), pin);
            });
            Arm32Store.Selection replacement = s.resolve(title, ver);
            replacement.requireMatch(checked); // same verified content in a different slot
            if (replacement.dir.equals(sel.dir)) throw new AssertionError("did not switch slots");
            Files.write(replacement.dir.toPath().resolve("arm32.pack"), alt);
            expectFail(() -> s2.resolve(title, ver), "tampering");
        } finally {
            clean(root);
        }
    }
}
