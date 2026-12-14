package dev.nxnative.android;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import java.io.DataInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

// Mirror only the production JNI declaration. No launcher profile or game library.
final class Native {
    static native int start(String[] args, String[] env, String logPath, String cwd);
}

// nxlaunch exits its own process after nxhost_main returns. Keep the probe UI
// in the parent and accept only a private, single-use directory name.
public final class LaunchService extends Service {
    private static void reject(File dir, byte[] pin) throws IOException {
        try {
            Arm32Package.verify(dir, pin);
        } catch (IOException expected) {
            return;
        }
        throw new IllegalStateException("unsafe package accepted");
    }

    private void checkPackage(File dir) throws IOException {
        // This pin comes from the signed APK, never the extracted code directory.
        byte[] pin = new byte[76];
        try (DataInputStream in = new DataInputStream(getAssets().open("fixture.pin"))) {
            in.readFully(pin);
            if (in.read() != -1) throw new IOException("bad pin size");
        }
        reject(dir, null);
        byte[] wrong = pin.clone();
        wrong[75] ^= 1;
        reject(dir, wrong);
        File manifest = new File(dir, "pack.tsv");
        Files.createFile(manifest.toPath());
        try {
            reject(dir, pin);
        } finally {
            Files.delete(manifest.toPath());
        }
        Arm32Package.verify(dir, pin);
        Log.i("A32Proof", "Probe14 verified package and rejected missing pin, wrong digest and mixed packs");
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        try {
            String name = intent.getStringExtra("run");
            if (name == null || !name.matches("launch-[0-9]+")) throw new IllegalArgumentException();
            File dir = new File(getCacheDir(), name);
            checkPackage(dir);
            System.loadLibrary("nxhost");
            System.loadLibrary("nxlaunch");
            String[] args = {"nxhost", "--arm32-fixture", dir.getAbsolutePath()};
            String[] env = {"NX_BUILD_TAG=Probe14", "NX_EXIT_RECORD=" + new File(dir, "exit")};
            int rc = Native.start(args, env, new File(dir, "host.log").getPath(), dir.getPath());
            if (rc != 0) throw new IllegalStateException("Native.start returned " + rc);
        } catch (Throwable e) {
            Log.e("A32Proof", "Launcher process failed", e);
            stopSelf(id);
        }
        return START_NOT_STICKY;
    }
}
