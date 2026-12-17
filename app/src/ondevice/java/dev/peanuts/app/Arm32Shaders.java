package dev.peanuts.app;

import java.io.DataInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.Locale;

/** Optional shader slots beside the authenticated ARM32 code, private to this build. */
final class Arm32Shaders {
    private Arm32Shaders() {}

    // prepare_arm32_shaders.py RECORD. Only the packer publishes this marker.
    static File library(Path base, long title, byte[] token, String chain, String vk, String abi,
                        java.util.function.ToLongFunction<Path> modifiedMillis) {
        Path shaders = base.resolve("shaders"), root = shaders.resolve("v-" + vk);
        Path marker = root.resolve("current");
        LinkOption noLinks = LinkOption.NOFOLLOW_LINKS;
        if (!Files.isDirectory(shaders, noLinks) || !Files.isDirectory(root, noLinks)
                || !Files.isRegularFile(marker, noLinks)) return null;
        try (DataInputStream stream = new DataInputStream(Files.newInputStream(marker, noLinks))) {
            byte[] record = new byte[69], expected = new byte[32], inputs = new byte[12];
            stream.readFully(record);
            if (stream.read() != -1) return null;
            ByteBuffer buf = ByteBuffer.wrap(record).order(ByteOrder.LITTLE_ENDIAN);
            buf.get(expected);
            int slot = buf.get();
            long size = buf.getLong();
            buf.get(inputs);
            long romSize = buf.getLong(), modified = buf.getLong();
            if (!MessageDigest.isEqual(expected, token) || (slot != 0 && slot != 1) || size <= 128) return null;
            Path image = base.resolve("romfs/arm32.romfs");
            if (romSize != 0) {
                if (!Files.isDirectory(image.getParent(), noLinks) || !Files.isRegularFile(image, noLinks)
                        || Files.size(image) != romSize || modifiedMillis.applyAsLong(image) != modified)
                    return null;
            } else if (!Files.notExists(image, noLinks)) return null;
            Path dir = root.resolve(Integer.toString(slot)), lib = dir.resolve("dmsh_vk.lib");
            if (!Files.isDirectory(dir, noLinks) || !Files.isRegularFile(lib, noLinks)
                    || Files.size(lib) != size) return null;
            ShaderLibs.Header header = ShaderLibs.header(lib.toFile());
            if (header == null || !String.format(Locale.ROOT, "%016X", title).equals(header.game)
                    || !chain.equals(header.chain) || !vk.equals(header.vkChain) || !abi.equals(header.abi)
                    || !new String(inputs, StandardCharsets.US_ASCII).equals(header.inputs)) return null;
            return lib.toFile();
        } catch (IOException invalid) {
            return null; // A stale or interrupted optional build cannot invalidate verified code.
        }
    }
}
