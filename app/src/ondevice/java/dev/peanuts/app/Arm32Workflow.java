package dev.peanuts.app;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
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

    /** Whether the build's RomFS image (romfs/arm32.romfs, which the ARM32 host serves to the game) is there for this code: its prefix names the code's pin
     *  and its length is the file's (scripts/prepare_arm32_romfs.py ready; the host checks it again at the start) */
    static boolean romfsReady(Context context, long title, long version) {
        try {
            Arm32Store.Selection selected = new Arm32Store(context.getNoBackupFilesDir()).resolve(title, version);
            Path image = selected.dir.toPath().getParent().resolve("romfs/arm32.romfs");
            if (!Files.isRegularFile(image, LinkOption.NOFOLLOW_LINKS)) return false;
            byte[] head = new byte[96];
            try (java.io.InputStream in = Files.newInputStream(image, LinkOption.NOFOLLOW_LINKS)) {
                if (Streams.readInto(in, head, 0, head.length) != head.length) return false;   // readNBytes is API 33
            }
            ByteBuffer buf = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN);
            return Arrays.equals(Arrays.copyOfRange(head, 0, 8), "PNROMFS1".getBytes(StandardCharsets.US_ASCII))
                    && Arrays.equals(Arrays.copyOfRange(head, 8, 84), selected.pin) && buf.getInt(84) == 0 && buf.getLong(88) == Files.size(image) - head.length;
        } catch (IOException invalid) {
            return false;
        }
    }

    /** Writes the build's RomFS image from the game files (scripts/prepare_arm32_romfs.py, log arm32-romfs.log): a standard RomFS of the selected version's
     *  RomFS behind the prefix that binds it to this code. A shader library made before it no longer matches (Arm32Shaders.library), so the shader step makes it again */
    static void prepareRomfs(Context context, File dump, long title, long version, byte[] checked) throws IOException {
        Arm32Store store = new Arm32Store(context.getNoBackupFilesDir());
        Path base = store.build(title, version);
        PackEngine packer = engine(context);
        try (FileChannel guard = FileChannel.open(base.resolve("lock"), StandardOpenOption.CREATE,
                StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS);
             FileLock lock = guard.tryLock()) {
            if (lock == null) throw new IOException("ARM32 preparation in progress");
            Arm32Store.Selection selected = store.resolve(title, version);
            selected.requireMatch(checked);
            File log = new File(context.getFilesDir(), "arm32-romfs.log");
            int rc = packer.run("scripts/prepare_arm32_romfs.py", new String[] {dump.getAbsolutePath(), selected.dir.getAbsolutePath()}, log.getPath());
            if (rc != 0 || !romfsReady(context, title, version))
                throw new IOException("The game data for the ARM32 build could not be written. See arm32-romfs.log.");
        } catch (OverlappingFileLockException busy) {
            throw new IOException("ARM32 preparation in progress", busy);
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

    /**
     * The library's start of an ARM32 game (GameActivity.startArm32, process :game): the build's selected code verified and bound, its shader library, then the
     * host with env (the start's normal lines: save, temp, home, log, control file, driver, the player's). Returns the shader library's path, null without one
     */
    static String startInGame(Context context, long title, long version, List<String> env, File log, File files) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED) throw new IOException("ARM32 launch disabled");
        Arm32Store.Selection selected = new Arm32Store(context.getNoBackupFilesDir()).resolve(title, version);
        System.loadLibrary("nxhost");
        System.loadLibrary("nxlaunch");
        if (!bind(selected.dir.getAbsolutePath(), selected.pin)) throw new IOException("ARM32 launch already bound");
        ArrayList<String> all = new ArrayList<>(env);
        File shaders = library(selected.dir.toPath().getParent(), title, selected.token());
        if (shaders != null) all.add("DM_VK_SHLIB=" + shaders.getAbsolutePath());
        // A private smoke route for this title only (the test screen's): kept where that tooling writes it
        File keys = new File(context.getFilesDir(), String.format(java.util.Locale.US, "arm32-keys-%016x.txt", title));
        if (keys.isFile()) all.add("DM_KEYS=@" + keys.getAbsolutePath());
        int rc = Native.start(new String[] {"nxhost", "--arm32-prepared"}, all.toArray(new String[0]), log.getAbsolutePath(), files.getAbsolutePath());
        if (rc != 0) throw new IOException("the host did not start (" + rc + (rc == -1 ? ": a start was already tried in this process" : "") + ")");
        return shaders != null ? shaders.getAbsolutePath() : null;
    }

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
