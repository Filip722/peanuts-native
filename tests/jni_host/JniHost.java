// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx
// JniHost (run by tests/test_pack_jni_host.py): the app's PnkNative against the host build of libpeanuts_pack, through real JNI calls. Strings go both ways with a
// character outside the BMP (a folder name in, the same path back in the JSON), byte arrays (null and bytes) and a null string.
import dev.peanuts.build.PnkNative;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

public final class JniHost {
    private static int fails;

    private static void check(boolean ok, String what) {
        if (!ok) {
            System.out.println("FAIL " + what);
            fails++;
        }
    }

    private static String json(String path) {
        return path.replace("\\", "\\\\");
    }

    public static void main(String[] args) throws Exception {
        System.load(args[0]);
        Path dir = Paths.get(args[1], "Pok\u00e9mon \ud83c\udf4c");
        Files.createDirectories(dir);
        Path out = dir.resolve("out \ud83c\udf4c");

        String v = PnkNative.nativeVersion();
        check(v != null && v.startsWith("peanuts-pack-rust/"), "nativeVersion: " + v);

        String split = PnkNative.nativeSplitShaders(dir.toString(), out.toString(), "dir");
        check(split != null && split.startsWith("{\"ok\":true"), "nativeSplitShaders: " + split);
        check(Files.isDirectory(out), "the output folder of a name outside the BMP");
        check(split != null && split.contains(json(out.resolve("shader_map.tsv").toString())), "the path back in the JSON: " + split);

        String none = PnkNative.nativeSetTrust(null, null, null, 0, 0);
        check(none != null && none.contains("\"ok\":true"), "nativeSetTrust without files: " + none);
        String junk = PnkNative.nativeSetTrust("not toml \u00e9".getBytes(StandardCharsets.UTF_8), null, null, 0, 0);
        check(junk != null && junk.contains("\"ok\":false") && junk.contains("not toml \u00e9"), "nativeSetTrust with bytes: " + junk);

        String install = PnkNative.nativeInstallKit(dir.resolve("none.pnk").toString(), dir.resolve("dest").toString(), true);
        check(install != null && install.contains("\"ok\":false") && install.contains(json(dir.resolve("none.pnk").toString())), "nativeInstallKit: " + install);

        String nul = PnkNative.nativeProbeKit(null);
        check(nul != null && nul.contains("\"code\":\"jni\""), "nativeProbeKit(null): " + nul);

        System.out.println(fails == 0 ? "jni host: ok" : "jni host: " + fails + " failed");
        System.exit(fails == 0 ? 0 : 1);
    }
}
