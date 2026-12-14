package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Comparator;

public final class Arm32PackageTest {
    public static void main(String[] args) throws Exception {
        if (args.length < 2) throw new IllegalArgumentException("usage: <pack> <pin>");
        byte[] validPack = Files.readAllBytes(Path.of(args[0]));
        byte[] validPin = Files.readAllBytes(Path.of(args[1]));
        if (validPin.length != 76) throw new IllegalStateException("bad pin length");
        Path root = Files.createTempDirectory("arm32-test-");
        try {
            Path okDir = dirWith(root, "ok", validPack);
            File verified = Arm32Package.verify(okDir.toFile(), validPin.clone());
            if (!verified.toPath().toRealPath().equals(okDir.resolve("arm32.pack").toRealPath()))
                throw new IllegalStateException("unexpected verified path: " + verified);

            byte[] bodyTamper = validPack.clone();
            bodyTamper[bodyTamper.length - 33] ^= 1;
            System.arraycopy(sha256(Arrays.copyOf(bodyTamper, bodyTamper.length - 32)), 0,
                    bodyTamper, bodyTamper.length - 32, 32);
            expectFail("bodyTamper", dirWith(root, "body", bodyTamper), validPin);

            byte[] badMagic = xorAt(validPack, 0);
            expectFail("magic", dirWith(root, "h0", badMagic), rePin(validPin, badMagic));
            for (int[] hc : new int[][]{{8, 2}, {12, 2}, {16, 1}, {16, 13}, {32, 127}, {32, 1048577}}) {
                byte[] bad = putInt(validPack, hc[0], hc[1]);
                expectFail("hdr@" + hc[0] + "=" + hc[1], dirWith(root, "h" + hc[0] + "_" + hc[1], bad), rePin(validPin, bad));
            }

            for (int off : new int[]{0, 8, 12, 44})
                expectFail("pin@" + off, okDir, xorAt(validPin, off));

            expectFail("pinNull", okDir, null);
            for (int len : new int[]{0, 75, 77})
                expectFail("pinLen" + len, okDir, Arrays.copyOf(validPin, len));

            Path mixDir = dirWith(root, "mix", validPack);
            Files.writeString(mixDir.resolve("pack.tsv"), "arm32.pack\t0\n");
            expectFail("pack.tsv", mixDir, validPin);

            Files.delete(mixDir.resolve("pack.tsv"));
            Files.createSymbolicLink(mixDir.resolve("pack.tsv"), Path.of("missing"));
            expectFail("broken manifest", mixDir, validPin);
            Files.write(okDir.resolve("fixture.pin"), validPin);
            expectFail("untrusted sibling pin", okDir, null);
            expectFail("missing", Files.createDirectory(root.resolve("empty")), validPin);

            byte[] trunc = Arrays.copyOf(validPack, Math.min(32, validPack.length - 1));
            expectFail("trunc", dirWith(root, "trunc", trunc), rePin(validPin, trunc));

            Path symPackDir = Files.createDirectory(root.resolve("sympack"));
            Files.createSymbolicLink(symPackDir.resolve("arm32.pack"), okDir.resolve("arm32.pack"));
            expectFail("symPack", symPackDir, validPin);
            expectFail("symDir", Files.createSymbolicLink(root.resolve("symdir"), okDir), validPin);
        } finally {
            try (var s = Files.walk(root)) {
                s.sorted(Comparator.reverseOrder()).forEach(p -> {
                    try { Files.deleteIfExists(p); } catch (IOException e) { throw new java.io.UncheckedIOException(e); }
                });
            }
        }
    }

    private static Path dirWith(Path root, String name, byte[] pack) throws IOException {
        Path d = Files.createDirectory(root.resolve(name));
        Files.write(d.resolve("arm32.pack"), pack);
        return d;
    }

    private static void expectFail(String label, Path dir, byte[] pin) {
        try { Arm32Package.verify(dir.toFile(), pin == null ? null : pin.clone()); }
        catch (IOException expected) { return; }
        throw new IllegalStateException("expected IOException for " + label);
    }

    private static byte[] xorAt(byte[] src, int off) {
        byte[] out = src.clone(); out[off] ^= 1; return out;
    }

    private static byte[] putInt(byte[] src, int off, int val) {
        byte[] out = src.clone(); ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).putInt(off, val); return out;
    }

    private static byte[] rePin(byte[] pin, byte[] pack) throws Exception {
        byte[] out = pin.clone(); System.arraycopy(sha256(pack), 0, out, 44, 32); return out;
    }

    private static byte[] sha256(byte[] data) throws Exception {
        return MessageDigest.getInstance("SHA-256").digest(data);
    }
}
