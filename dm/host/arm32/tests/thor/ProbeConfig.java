package dev.nxnative.android;

import java.io.File;
import java.nio.file.Files;

// Only the small probe uses these stand-ins for app plumbing. PackEngine,
// PackNative, the Python runtime, the packer and the store are the app's.
final class BuildConfig {
    static final boolean NX_ARM32_PREPARED = true;
    static final String NX_DMSH_CHAIN = "", NX_DMSH_VK_CHAIN = "", NX_DMSH_VK_ABI = "";
    static final String NX_PACK_ENGINE = "native";
}

final class FakeEngine implements PackEngine {
    public int run(String tool, String[] args, String log) { throw new AssertionError(); }
    public void interrupt() {}
    public boolean simulated() { return true; }
}

final class Job {
    static void deleteTree(File f) {
        File[] files = Files.isSymbolicLink(f.toPath()) ? null : f.listFiles();
        if (files != null) for (File item : files) deleteTree(item);
        f.delete();
    }
}

final class Native {
    static native int start(String[] args, String[] env, String logPath, String cwd);
}
