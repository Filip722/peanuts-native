package dev.nxnative.android;

import android.content.Context;
import java.io.File;
import java.io.IOException;

/** Experimental code-only preparation and process start. Call from separate worker processes. */
final class Arm32Workflow {
    private Arm32Workflow() {}

    static void prepare(Context context, File dump, long title, long version, File log) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED) throw new IOException("ARM32 preparation disabled");
        PackEngine engine = PackEngine.create(context);
        if (engine.simulated()) throw new IOException("ARM32 needs the native packer");
        Arm32Store store = new Arm32Store(context.getNoBackupFilesDir());
        store.prepare(title, version, (dir, receipt) -> {
            String[] args = {dump.getAbsolutePath(), Long.toString(version), dir.getPath(), receipt.getPath()};
            int rc = engine.run("scripts/prepare_arm32.py", args, log.getPath());
            if (rc != 0) throw new IOException("ARM32 preparation stopped (code " + rc + ")");
        });
    }

    private static native boolean bind(String directory, byte[] pin);

    static void start(Context context, long title, long version, File log, File exit, String tag) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED) throw new IOException("ARM32 launch disabled");
        Arm32Store.Selection selected = new Arm32Store(context.getNoBackupFilesDir()).resolve(title, version);
        System.loadLibrary("nxhost");
        System.loadLibrary("nxlaunch");
        if (!bind(selected.dir.getAbsolutePath(), selected.pin)) throw new IOException("ARM32 launch already bound");
        String[] args = {"nxhost", "--arm32-prepared"};
        String[] env = {"NX_BUILD_TAG=" + tag, "NX_EXIT_RECORD=" + exit.getAbsolutePath()};
        int rc = Native.start(args, env, log.getAbsolutePath(), context.getFilesDir().getAbsolutePath());
        if (rc != 0) throw new IOException("Native.start returned " + rc);
    }
}
