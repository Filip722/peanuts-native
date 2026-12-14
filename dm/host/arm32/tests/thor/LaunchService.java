package dev.nxnative.android;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import java.io.File;

// Mirror only the production JNI declaration. No launcher profile or game library.
final class Native {
    static native int start(String[] args, String[] env, String logPath, String cwd);
}

// nxlaunch exits its own process after nxhost_main returns. Keep the probe UI
// in the parent and accept only a private, single-use directory name.
public final class LaunchService extends Service {
    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        try {
            String name = intent.getStringExtra("run");
            if (name == null || !name.matches("launch-[0-9]+")) throw new IllegalArgumentException();
            File dir = new File(getCacheDir(), name);
            System.loadLibrary("nxhost");
            System.loadLibrary("nxlaunch");
            String[] args = {"nxhost", "--arm32-fixture", "code.pack"};
            String[] env = {"NX_BUILD_TAG=Probe13", "NX_EXIT_RECORD=" + new File(dir, "exit")};
            int rc = Native.start(args, env, new File(dir, "host.log").getPath(), dir.getPath());
            if (rc != 0) throw new IllegalStateException("Native.start returned " + rc);
        } catch (Throwable e) {
            Log.e("A32Proof", "Launcher process failed", e);
            stopSelf(id);
        }
        return START_NOT_STICKY;
    }
}
