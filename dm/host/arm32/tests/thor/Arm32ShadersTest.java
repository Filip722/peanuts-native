package dev.nxnative.android;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

public final class Arm32ShadersTest {
    private static final String CHAIN = "111111111111", VK = "222222222222", ABI = "333333333333";
    private static final long TITLE = 0x0100000000010000L;
    private static final byte[] TOKEN = new byte[32];

    private static void check(Path base, boolean expected) {
        if ((Arm32Shaders.library(base, TITLE, TOKEN, CHAIN, VK, ABI) != null) != expected)
            throw new AssertionError("unexpected ARM32 library selection");
    }

    public static void main(String[] args) throws Exception {
        Path base = Files.createTempDirectory("arm32-shaders");
        try {
            Path dir = Files.createDirectories(base.resolve("shaders/v-" + VK + "/1"));
            Path lib = dir.resolve("dmsh_vk.lib"), marker = dir.getParent().resolve("current");
            Path rom = Files.createDirectories(base.resolve("romfs")).resolve("arm32.romfs");
            Files.write(rom, new byte[300]);
            byte[] inputs = "444444444444".getBytes(StandardCharsets.US_ASCII);
            ByteBuffer header = ByteBuffer.allocate(160).order(ByteOrder.LITTLE_ENDIAN);
            header.putInt(ShaderLibs.MAGIC).putInt(ShaderLibs.VERSION);
            header.position(8).put(CHAIN.getBytes(StandardCharsets.US_ASCII));
            header.position(24).put(VK.getBytes(StandardCharsets.US_ASCII));
            header.position(40).put("0100000000010000".getBytes(StandardCharsets.US_ASCII)).put(inputs);
            header.position(116).put(ABI.getBytes(StandardCharsets.US_ASCII));
            Files.write(lib, header.array());
            check(base, false);
            ByteBuffer record = ByteBuffer.allocate(69).order(ByteOrder.LITTLE_ENDIAN);
            record.put(TOKEN).put((byte)1).putLong(160).put(inputs);
            record.putLong(Files.size(rom)).putLong(Files.getLastModifiedTime(rom).toMillis());
            Files.write(marker, record.array());
            check(base, true);
            for (int offset : new int[]{0, 32, 33, 41, 53, 61}) {
                byte[] bad = record.array().clone();
                bad[offset] ^= 2;
                Files.write(marker, bad);
                check(base, false);
            }
            Files.write(marker, Arrays.copyOf(record.array(), 68));
            check(base, false);
            Files.write(marker, record.array());
            for (int offset : new int[]{0, 4, 8, 24, 40, 56, 116}) {
                byte[] bad = header.array().clone();
                bad[offset] ^= 1;
                Files.write(lib, bad);
                check(base, false);
            }
            Files.write(lib, header.array());
            check(base, true);
            Files.delete(rom);
            check(base, false);
            System.out.println("PASS ARM32 shader selection, stale identities, headers and interrupted publication");
        } finally {
            Arm32StoreTest.clean(base);
        }
    }
}
