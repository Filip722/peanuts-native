package dev.nxnative.android;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.Locale;

/** Explicit ARM32 preparation. Never add an incomplete ARM64 pack to the library. */
public final class Arm32PrepareActivity extends Activity {
    private TextView graphics;
    private Button shaders;
    private String titleId;
    private byte[] checked;

    @Override protected void onResume() {
        super.onResume();
        if (graphics == null) return;
        GpuDriver.Info driver = GpuDriver.selected(this, titleId);
        graphics.setText("Selected GPU driver · " + (driver == null ? "System" : driver.label()));
    }

    static Intent offer(MainActivity owner, File dump, String id) throws IOException {
        if (!BuildConfig.NX_ARM32_PREPARED || !dump.isDirectory()) return null;
        long version = DumpLayout.newest(dump);
        if (version < 0 || version > 0xffffffffL || !id.equals(DumpLayout.npdmTitle(dump, version))) return null;
        try (RandomAccessFile meta = new RandomAccessFile(DumpLayout.path(dump, version, "exefs/main.npdm"), "r")) {
            meta.seek(12);
            if ((meta.readUnsignedByte() & 0x0b) != 0) return null;
        }
        return new Intent(owner, Arm32PrepareActivity.class).putExtra("dump", dump.getAbsolutePath())
                .putExtra("title", Long.parseUnsignedLong(id, 16)).putExtra("version", version);
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (!BuildConfig.NX_ARM32_PREPARED) { finish(); return; }
        long title = getIntent().getLongExtra("title", 0), version = getIntent().getLongExtra("version", -1);
        File dump = new File(getIntent().getStringExtra("dump"));
        LinearLayout box = new LinearLayout(this);
        int pad = (int)(24 * getResources().getDisplayMetrics().density);
        box.setPadding(pad, pad, pad, pad);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView heading = new TextView(this), status = new TextView(this);
        heading.setTextSize(22);
        heading.setText(String.format(Locale.ROOT, "Experimental ARM32\n%016X · update %d", title, version));
        status.setText("Checking previously prepared ARM32 code…");
        Button prepare = new Button(this), launch = new Button(this);
        prepare.setText("Prepare ARM32 code");
        prepare.setEnabled(false);
        launch.setText("Test startup");
        launch.setEnabled(false);
        box.addView(heading);
        box.addView(status);
        box.addView(prepare);
        shaders = new Button(this);
        shaders.setText("Prepare ARM32 shaders");
        shaders.setEnabled(false);
        box.addView(shaders);

        // Use the normal per-title preference in this app's own storage.
        // A memory pool can trigger Vulkan setup before a game surface exists.
        titleId = String.format(Locale.ROOT, "%016X", title);
        graphics = new TextView(this);
        graphics.setPadding(0, pad / 2, 0, 0);
        box.addView(graphics);
        Button driver = new Button(this);
        driver.setText("Choose GPU driver for this game");
        driver.setOnClickListener(v -> dev.peanuts.ui.DriverActivity.openForGame(this, titleId, titleId));
        box.addView(driver);
        box.addView(launch);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(box);
        setContentView(scroll);
        File log = new File(getFilesDir(), "arm32-prepare.log");
        prepare.setOnClickListener(v -> {
            checked = null;
            shaders.setEnabled(false);
            prepare.setEnabled(false);
            launch.setEnabled(false);
            status.setText("Preparing and verifying code…");
            new Thread(() -> {
                try {
                    byte[] token = Arm32Workflow.prepare(this, dump, title, version, log);
                    runOnUiThread(() -> ready(token, status, prepare, launch, "Code verified."));
                } catch (IOException | RuntimeException e) {
                    runOnUiThread(() -> { status.setText(e.toString()); prepare.setEnabled(true); });
                }
            }, "arm32-prepare").start();
        });
        shaders.setOnClickListener(v -> {
            byte[] token = checked;
            if (token == null) return;
            prepare.setEnabled(false);
            shaders.setEnabled(false);
            launch.setEnabled(false);
            status.setKeepScreenOn(true);
            status.setText("Scanning and translating shaders on this device… This may take several minutes.");
            new Thread(() -> {
                try {
                    Arm32Workflow.prepareShaders(this, dump, title, version, token);
                    runOnUiThread(() -> ready(token, status, prepare, launch, "Shader build complete."));
                } catch (IOException | RuntimeException e) {
                    runOnUiThread(() -> ready(token, status, prepare, launch, e.getMessage()));
                }
            }, "arm32-shaders").start();
        });
        launch.setOnClickListener(v -> {
            if (checked == null) return;
            startActivity(new Intent(this, Arm32StartActivity.class)
                    .putExtra("title", title).putExtra("version", version).putExtra("checked", checked));
        });
        new Thread(() -> {
            try {
                byte[] token = Arm32Workflow.reuse(this, dump, title, version, log);
                runOnUiThread(() -> ready(token, status, prepare, launch, "Existing code verified."));
            } catch (IOException | RuntimeException e) {
                runOnUiThread(() -> {
                    status.setText("No verified match. Prepare ARM32 code from a trusted local folder.");
                    prepare.setEnabled(true);
                });
            }
        }, "arm32-check").start();
    }

    private void ready(byte[] token, TextView status, Button prepare, Button launch, String message) {
        if (isFinishing() || isDestroyed()) return;
        checked = token;
        status.setKeepScreenOn(false);
        boolean available = Arm32Workflow.shadersReady(this, getIntent().getLongExtra("title", 0),
                getIntent().getLongExtra("version", -1), token);
        status.setText(message + (available ? " Vulkan shaders ready." : " Startup without shaders may display a blank screen."));
        shaders.setText(available ? "Rebuild ARM32 shaders" : "Prepare ARM32 shaders");
        shaders.setEnabled(true);
        prepare.setText("Rebuild ARM32 code");
        prepare.setEnabled(true);
        launch.setEnabled(true);
    }
}
