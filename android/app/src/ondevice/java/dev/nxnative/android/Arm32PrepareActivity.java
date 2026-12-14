package dev.nxnative.android;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.Locale;

/** Explicit code-only experiment. Never add an incomplete ARM64 pack to the library. */
public final class Arm32PrepareActivity extends Activity {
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
        status.setText("Prepare code only from a trusted local folder. Graphics and gameplay are untested.");
        Button prepare = new Button(this), launch = new Button(this);
        prepare.setText("Prepare ARM32 code");
        launch.setText("Test startup");
        launch.setEnabled(false);
        box.addView(heading);
        box.addView(status);
        box.addView(prepare);
        box.addView(launch);
        setContentView(box);
        prepare.setOnClickListener(v -> {
            prepare.setEnabled(false);
            launch.setEnabled(false);
            status.setText("Preparing and verifying code…");
            new Thread(() -> {
                try {
                    Arm32Workflow.prepare(this, dump, title, version, new File(getFilesDir(), "arm32-prepare.log"));
                    runOnUiThread(() -> {
                        status.setText("Code verified. Startup may stop at an unsupported service.");
                        launch.setEnabled(true);
                        prepare.setEnabled(true);
                    });
                } catch (IOException | RuntimeException e) {
                    runOnUiThread(() -> { status.setText(e.toString()); prepare.setEnabled(true); });
                }
            }, "arm32-prepare").start();
        });
        launch.setOnClickListener(v -> startActivity(new Intent(this, Arm32StartActivity.class)
                .putExtra("title", title).putExtra("version", version)));
    }
}
