package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;

/** Opt-in preflight for code caches. The native host authenticates its own snapshot again. */
final class Arm32Package {
    private Arm32Package() {}

    private static final int HEADER = 68, LIMIT = 384 << 20;
    private static final byte[] MAGIC = {'P', 'N', 'A', '3', '2', 'P', 'K', 0};

    // The caller supplies the selected build's pin from trusted preparation.
    // Never infer it from the cache, an intent, or files alongside the cache.
    static File verify(File dir, byte[] pin) throws IOException {
        if (pin == null || pin.length != 76) throw new IOException("missing or malformed ARM32 pin");
        byte[] expected = pin.clone();
        Path root = dir.toPath();
        Path pack = root.resolve("arm32.pack");
        if (!Files.isDirectory(root, LinkOption.NOFOLLOW_LINKS) ||
                !Files.isRegularFile(pack, LinkOption.NOFOLLOW_LINKS))
            throw new IOException("expected a dedicated ARM32 package directory");
        if (!Files.notExists(root.resolve("pack.tsv"), LinkOption.NOFOLLOW_LINKS))
            throw new IOException("mixed ARM32 and ARM64 packs");

        MessageDigest hash;
        try {
            hash = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException("SHA-256 unavailable", e);
        }
        try (FileChannel file = FileChannel.open(pack, StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS)) {
            long length = file.size();
            if (length < HEADER + 64 || length > LIMIT) throw new IOException("invalid ARM32 package size");
            ByteBuffer header = ByteBuffer.allocate(HEADER).order(ByteOrder.LITTLE_ENDIAN);
            while (header.hasRemaining())
                if (file.read(header) <= 0) throw new IOException("truncated ARM32 header");
            ByteBuffer identity = ByteBuffer.wrap(expected).order(ByteOrder.LITTLE_ENDIAN);
            int count = header.getInt(16), meta = header.getInt(32);
            if (!Arrays.equals(MAGIC, Arrays.copyOf(header.array(), MAGIC.length)) ||
                    header.getInt(8) != 1 || header.getInt(12) != 1 || count < 2 || count > 12 ||
                    meta < 128 || meta > (1 << 20) || HEADER + 64L + meta + 60L * count > length)
                throw new IOException("invalid ARM32 format or ABI");
            if (header.getLong(24) != identity.getLong(0) || header.getInt(20) != identity.getInt(8) ||
                    !Arrays.equals(Arrays.copyOfRange(header.array(), 36, 68), Arrays.copyOfRange(expected, 12, 44)))
                throw new IOException("wrong ARM32 title, update or encoder");
            hash.update(header.array());
            ByteBuffer buf = ByteBuffer.allocate(65536);
            for (long left = length - HEADER; left > 0;) {
                buf.clear();
                buf.limit((int)Math.min(left, buf.capacity()));
                int n = file.read(buf);
                if (n <= 0) throw new IOException("truncated ARM32 package");
                hash.update(buf.array(), 0, n);
                left -= n;
            }
            if (file.size() != length || !MessageDigest.isEqual(hash.digest(), Arrays.copyOfRange(expected, 44, 76)))
                throw new IOException("untrusted ARM32 package");
        }
        return pack.toFile();
    }
}
