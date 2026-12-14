package dev.pnprobe.a32;

import android.app.Activity;
import android.content.Intent;
import android.os.SystemClock;
import dev.nxnative.android.LaunchService;
import dev.nxnative.android.PrepareService;
import java.nio.charset.StandardCharsets;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

public final class MainActivity extends Activity {
    private static native String test(String code, String compact);

    private void copy(String asset, File dest) throws Exception {
        try (InputStream in = getAssets().open(asset)) {
            Files.copy(in, dest.toPath(), StandardCopyOption.REPLACE_EXISTING);
        }
    }

    private String runProbe() throws Exception {
        System.loadLibrary("probe");
        File code = File.createTempFile("code-", ".pack", getCacheDir());
        File compact = File.createTempFile("small-", ".pack", getCacheDir());
        try {
            copy("code.pack", code);
            copy("compact.pack", compact);
            return test(code.getAbsolutePath(), compact.getAbsolutePath());
        } finally {
            code.delete();
            compact.delete();
        }
    }

    private static String read(File f) throws Exception {
        if (f.length() > 65536) throw new IllegalStateException("oversize launcher output");
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
    }

    private String launch() throws Exception {
        File dir = Files.createTempDirectory(getCacheDir().toPath(), "launch-").toFile();
        File ready = new File(dir, "ready"), failed = new File(dir, "failed");
        File log = new File(dir, "host.log");
        File record = new File(dir, "exit");
        try {
            Intent prepare = new Intent(this, PrepareService.class).putExtra("run", dir.getName());
            if (startService(prepare) == null) return "packer unavailable";
            long deadline = SystemClock.elapsedRealtime() + 30000;
            while (!ready.exists()) {
                if (failed.exists()) return "on-device preparation failed";
                if (SystemClock.elapsedRealtime() >= deadline) return "on-device preparation timed out";
                SystemClock.sleep(50);
            }
            Files.createFile(record.toPath());  // nxlaunch appends to the existing record
            Intent intent = new Intent(this, LaunchService.class).putExtra("run", dir.getName());
            if (startService(intent) == null) return "launcher unavailable";
            long until = SystemClock.elapsedRealtime() + 6000;
            while (SystemClock.elapsedRealtime() < until) {
                if (record.length() != 0) {
                    SystemClock.sleep(500);  // nxlaunch gives its log thread 300 ms before exit
                    return LaunchResult.check(read(log), read(record));
                }
                SystemClock.sleep(50);
            }
            return "no launcher exit record";
        } finally {
            ready.delete();
            failed.delete();
            log.delete();
            record.delete();
            dir.delete();
        }
    }

    private TextView line(LinearLayout box, String s, int size, int color) {
        TextView v = new TextView(this);
        v.setText(s);
        v.setTextColor(color);
        v.setTextSize(size);
        v.setLineSpacing(0, 1.12f);
        v.setPadding(0, 0, 0, (int)(10 * getResources().getDisplayMetrics().density));
        box.addView(v);
        return v;
    }

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        ScrollView screen = new ScrollView(this);
        screen.setBackgroundColor(0xff0c1c2b);
        screen.setFillViewport(true);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_VERTICAL);
        int pad = (int)(32 * getResources().getDisplayMetrics().density);
        box.setPadding(pad, pad, pad, pad);
        screen.addView(box);
        setContentView(screen);
        line(box, "A32 PROBE   /   15     •     " + Build.MODEL + "   /   ANDROID " + Build.VERSION.RELEASE,
             13, 0xffa1b9cf);
        TextView title = line(box, "Testing the PN host…", 26, 0xfff7fafc);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        TextView details = line(box, "", 16, 0xffe2ebf5);
        line(box, "Synthetic modules only. No games, keys or PN app data used.", 13, 0xffa1b9cf);
        new Thread(() -> {
            String result;
            try {
                result = runProbe();
                if (result.startsWith("PASS Probe15 ")) {
                    String error = launch();
                    result = error == null ? result + " | PackEngine + private pin + mixed refusal + nxlaunch + guest exit + rc=0"
                                           : "FAIL Probe15 " + error;
                }
            } catch (Throwable e) {
                result = "FAIL Probe15 " + e;
            }
            final String output = result;
            Log.i("A32Proof", output);
            runOnUiThread(() -> {
                boolean passed = output.startsWith("PASS Probe15 ");
                title.setText(passed ? "Prepare and launch passed" : "Host test failed");
                title.setTextColor(passed ? 0xff73e2bf : 0xffffa688);
                details.setText(output.replace(" | ", "\n"));
            });
        }, "probe").start();
    }
}
