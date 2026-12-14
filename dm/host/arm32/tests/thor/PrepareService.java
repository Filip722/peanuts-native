package dev.nxnative.android;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import java.io.File;
import java.io.InputStream;
import java.nio.file.Files;
import java.security.MessageDigest;

// Only original synthetic inputs are prepared. The signed reference checks
// the result on this device. It is never handed to the store or launcher.
public final class PrepareService extends Service {
    static final long TITLE = 0x0100000000010000L;

    @Override public IBinder onBind(Intent i) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        String name = intent.getStringExtra("run");
        if (name == null || !name.matches("launch-[0-9]+")) throw new IllegalArgumentException();
        new Thread(() -> {
            File run = new File(getCacheDir(), name);
            File dump = new File(run, "dump"), log = new File(run, "prepare.log");
            try {
                File exe = new File(dump, "base/exefs");
                Files.createDirectories(exe.toPath());
                Files.createDirectories(new File(dump, "base/romfs").toPath());
                for (String file : new String[]{"main.npdm", "main", "sdk"}) {
                    try (InputStream in = getAssets().open("inputs/" + file)) {
                        Files.copy(in, new File(exe, file).toPath());
                    }
                }
                Arm32Workflow.prepare(this, dump, TITLE, 0, log);
                Arm32Store.Selection s = new Arm32Store(getNoBackupFilesDir()).resolve(TITLE, 0);
                try (InputStream in = getAssets().open("fixture.pin")) {
                    byte[] expected = new byte[76];
                    new java.io.DataInputStream(in).readFully(expected);
                    if (in.read() != -1 || !MessageDigest.isEqual(s.pin, expected))
                        throw new IllegalStateException("phone and reference pins differ");
                }
                Log.i("A32Proof", "Probe15 PackEngine translated on device and matched the independent reference");
                Files.createFile(new File(run, "ready").toPath());
            } catch (Throwable e) {
                Log.e("A32Proof", "Probe15 preparation failed", e);
                try {
                    if (log.isFile() && log.length() < 8192)
                        Log.e("A32Proof", new String(Files.readAllBytes(log.toPath()), java.nio.charset.StandardCharsets.UTF_8));
                    Files.createFile(new File(run, "failed").toPath());
                } catch (Exception ignored) {}
            } finally {
                Job.deleteTree(dump);
                log.delete();
                stopSelf(id);
            }
        }, "probe-prepare").start();
        return START_NOT_STICKY;
    }
}
