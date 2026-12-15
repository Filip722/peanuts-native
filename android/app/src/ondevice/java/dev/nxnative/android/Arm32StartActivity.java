package dev.nxnative.android;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Locale;

/** The launcher exits this process when its native thread ends. */
public final class Arm32StartActivity extends Activity {
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (!BuildConfig.NX_ARM32_PREPARED) { finish(); return; }
        TextView status = new TextView(this);
        status.setText("Verifying ARM32 startup…");
        setContentView(status);
        long title = getIntent().getLongExtra("title", 0), version = getIntent().getLongExtra("version", -1);
        new Thread(() -> {
            try {
                File exit = new File(getFilesDir(), "arm32-exit");
                Files.write(exit.toPath(), new byte[0]);
                // Match GameActivity's per-title choice before PN can initialize Vulkan.
                ArrayList<String> driver = new ArrayList<>();
                GpuDriver.env(this, String.format(Locale.ROOT, "%016X", title), driver);
                Arm32Workflow.start(this, title, version, new File(getFilesDir(), "arm32-start.log"),
                                    exit, BuildConfig.VERSION_NAME, getIntent().getByteArrayExtra("checked"), driver);
                runOnUiThread(() -> status.setText("ARM32 startup test running"));
            } catch (IOException | RuntimeException | UnsatisfiedLinkError e) {
                runOnUiThread(() -> status.setText(e.toString()));
            }
        }, "arm32-entry").start();
    }
}
