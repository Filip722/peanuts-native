package dev.nxnative.android;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

public final class LaunchService extends Service {
    private static void reject(File dir, byte[] pin) throws IOException {
        try {
            Arm32Package.verify(dir, pin);
        } catch (IOException expected) {
            return;
        }
        throw new IllegalStateException("unsafe package accepted");
    }

    private byte[] checkPackage() throws IOException {
        Arm32Store store = new Arm32Store(getNoBackupFilesDir());
        Arm32Store.Selection s = store.resolve(PrepareService.TITLE, 0);
        reject(s.dir, null);
        byte[] wrong = s.pin.clone();
        wrong[75] ^= 1;
        reject(s.dir, wrong);
        File manifest = new File(s.dir, "pack.tsv");
        Files.createFile(manifest.toPath());
        try {
            reject(s.dir, s.pin);
        } finally {
            Files.delete(manifest.toPath());
        }
        Log.i("A32Proof", "Probe15 reopened private pin and rejected missing pin, wrong digest and mixed packs");
        return s.token();
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        try {
            String name = intent.getStringExtra("run");
            if (name == null || !name.matches("launch-[0-9]+")) throw new IllegalArgumentException();
            File dir = new File(getCacheDir(), name);
            byte[] checked = checkPackage();
            Arm32Workflow.start(this, PrepareService.TITLE, 0, new File(dir, "host.log"),
                                new File(dir, "exit"), "Probe15", checked, java.util.Collections.emptyList());
        } catch (Throwable e) {
            Log.e("A32Proof", "Launcher process failed", e);
            stopSelf(id);
        }
        return START_NOT_STICKY;
    }
}
