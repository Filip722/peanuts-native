package dev.peanuts.app;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;

/** Experimental ARM32 preparation and process start. Call from separate worker processes. */
final class Arm32Workflow {
    private Arm32Workflow() {}

    private static PackEngine engine(Context context) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED) throw new IOException("ARM32 preparation disabled");
        PackEngine engine = PackEngine.create(context);
        if (engine.simulated()) throw new IOException("ARM32 needs the native packer");
        return engine;
    }

    // A matching title and update alone cannot identify a dump. The existing
    // --keep-code path checks the selected inputs and current encoder without
    // translating, publishing a slot or issuing a new pin.
    static byte[] reuse(Context context, File dump, long title, long version, File log) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED) throw new IOException("ARM32 preparation disabled");
        Arm32Store.Selection selected = new Arm32Store(context.getNoBackupFilesDir()).resolve(title, version);
        String[] args = {dump.getAbsolutePath(), "--version", Long.toString(version),
                "--out", selected.dir.getPath(), "--experimental-arm32", "--keep-code", "--in-process"};
        int rc = engine(context).run("scripts/pack_android.py", args, log.getPath());
        if (rc != 0) throw new IOException("No matching ARM32 code");
        return selected.token();
    }

    static byte[] prepare(Context context, File dump, long title, long version, File log) throws IOException {
        PackEngine engine = engine(context);
        Arm32Store store = new Arm32Store(context.getNoBackupFilesDir());
        return store.prepare(title, version, (dir, receipt) -> {
            String[] args = {dump.getAbsolutePath(), Long.toString(version), dir.getPath(), receipt.getPath()};
            int rc = engine.run("scripts/prepare_arm32.py", args, log.getPath());
            if (rc != 0) throw new IOException("ARM32 preparation stopped (code " + rc + ")");
        }).token();
    }

    // Android 13 can truncate Files.getLastModifiedTime to whole seconds.
    // Compare the same milliseconds the packer records from st_mtime_ns.
    private static long modifiedMillis(Path image) {
        try {
            android.system.StructTimespec time = android.system.Os.lstat(image.toString()).st_mtim;
            return time.tv_sec * 1000L + time.tv_nsec / 1_000_000L;
        } catch (android.system.ErrnoException invalid) {
            return -1;
        }
    }

    private static File library(Path base, long title, byte[] token) {
        return Arm32Shaders.library(base, title, token, BuildConfig.NX_DMSH_CHAIN,
                BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, Arm32Workflow::modifiedMillis);
    }

    static boolean shadersReady(Context context, long title, long version, byte[] token) {
        try {
            Path base = new Arm32Store(context.getNoBackupFilesDir()).build(title, version);
            return library(base, title, token) != null;
        } catch (IOException invalid) {
            return false;
        }
    }

    static void prepareShaders(Context context, File dump, long title, long version, byte[] checked) throws IOException {
        Arm32Store store = new Arm32Store(context.getNoBackupFilesDir());
        Path base = store.build(title, version);
        PackEngine packer = engine(context);
        try (FileChannel guard = FileChannel.open(base.resolve("lock"), StandardOpenOption.CREATE,
                StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS);
             FileLock lock = guard.tryLock()) {
            if (lock == null) throw new IOException("ARM32 preparation in progress");
            Arm32Store.Selection selected = store.resolve(title, version);
            selected.requireMatch(checked);
            String[] args = {dump.getAbsolutePath(), selected.dir.getAbsolutePath(), BuildConfig.NX_DMSH_CHAIN,
                    BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI};
            File log = new File(context.getFilesDir(), "arm32-shaders.log");
            int rc = packer.run("scripts/prepare_arm32_shaders.py", args, log.getPath());
            if (rc != 0 || library(base, title, checked) == null)
                throw new IOException("Shader preparation failed. See arm32-shaders.log.");
        } catch (OverlappingFileLockException busy) {
            throw new IOException("ARM32 preparation in progress", busy);
        }
    }

    private static native boolean bind(String directory, byte[] pin);

    static void start(Context context, long title, long version, File log, File exit, String tag,
                      byte[] checked, List<String> driver) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED) throw new IOException("ARM32 launch disabled");
        Arm32Store.Selection selected = new Arm32Store(context.getNoBackupFilesDir()).resolve(title, version);
        selected.requireMatch(checked);
        System.loadLibrary("nxhost");
        System.loadLibrary("nxlaunch");
        if (!bind(selected.dir.getAbsolutePath(), selected.pin)) throw new IOException("ARM32 launch already bound");
        String[] args = {"nxhost", "--arm32-prepared"};
        ArrayList<String> env = new ArrayList<>(driver);
        File shaders = library(selected.dir.toPath().getParent(), title, selected.token());
        if (shaders != null) env.add("DM_VK_SHLIB=" + shaders.getAbsolutePath());
        File saveDir = new File(new File(context.getFilesDir(), "saves"),
                String.format(java.util.Locale.US, "%016x", title));
        File tempDir = new File(context.getCacheDir(), "temp");
        saveDir.mkdirs();
        tempDir.mkdirs();
        // A private smoke route for this title only. Never read inputs from the game dump.
        File keys = new File(context.getFilesDir(), "arm32-keys-" + saveDir.getName() + ".txt");
        if (keys.isFile()) env.add("DM_KEYS=@" + keys.getAbsolutePath());
        env.add("DM_SAVE=" + saveDir.getAbsolutePath());
        env.add("DM_TEMP=" + tempDir.getAbsolutePath());
        env.add("HOME=" + context.getFilesDir().getAbsolutePath());
        env.add("NX_BUILD_TAG=" + tag);
        env.add("NX_EXIT_RECORD=" + exit.getAbsolutePath());
        int rc = Native.start(args, env.toArray(new String[0]), log.getAbsolutePath(),
                              context.getFilesDir().getAbsolutePath());
        if (rc != 0) throw new IOException("Native.start returned " + rc);
    }
}
