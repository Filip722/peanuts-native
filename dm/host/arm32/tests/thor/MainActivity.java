package dev.pnprobe.a32;

import android.app.Activity;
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
        line(box, "A32 PROBE   /   10     •     " + Build.MODEL + "   /   ANDROID " + Build.VERSION.RELEASE,
             13, 0xffa1b9cf);
        TextView title = line(box, "Testing the PN host…", 26, 0xfff7fafc);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        TextView details = line(box, "", 16, 0xffe2ebf5);
        line(box, "Synthetic modules only. No games, keys or PN app data used.", 13, 0xffa1b9cf);
        String result;
        try {
            result = runProbe();
        } catch (Throwable e) {
            result = "FAIL Probe10 " + e;
        }
        Log.i("A32Proof", result);
        boolean passed = result.startsWith("PASS Probe10 ");
        title.setText(passed ? "Synchronization tests passed" : "Host test failed");
        title.setTextColor(passed ? 0xff73e2bf : 0xffffa688);
        details.setText(result.replace(" | ", "\n"));
    }
}
