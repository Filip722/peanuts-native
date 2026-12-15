package dev.nxnative.android;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Experimental code-only preparation and process start. Call from separate worker processes. */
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
        env.add("NX_BUILD_TAG=" + tag);
        env.add("NX_EXIT_RECORD=" + exit.getAbsolutePath());
        int rc = Native.start(args, env.toArray(new String[0]), log.getAbsolutePath(),
                              context.getFilesDir().getAbsolutePath());
        if (rc != 0) throw new IOException("Native.start returned " + rc);
    }
}
