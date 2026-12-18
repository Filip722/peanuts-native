package dev.peanuts.app;

import android.content.Context;

import java.io.File;
import java.io.IOException;

/**
 * The library's build of an ARM32 game (dev.peanuts.build.Prepare: Home's Build, the game page's Build and the build queue): the ARM32 job of Add game
 * (Ondevice.checkedArm32), without its questions. The game is one whose profile says arch 32 (Arm32Card.listed); its files must hold 32-bit code. A job of the
 * same game files and version that has not finished is resumed; else a new job (Job.createArm32) whose check step keeps code that still fits (Arm32Workflow.reuse)
 * and whose shaders step skips a library already made. The caller starts PackService with the job file and follows job.json, as for any job
 */
public final class Arm32Jobs {
    private Arm32Jobs() {}

    /** The job to run for this game: its job.json, saved and remembered. Throws with the player's words when the game files cannot be built */
    public static File job(Context c, File dump, String titleId) throws IOException {
        if (Arm32Detect.of(dump) != Arm32Detect.Kind.ARM32)
            throw new IOException("This game's profile is for its ARM32 code, but these game files do not hold 32-bit code. Check that they are the right game.\n" + dump);
        Job old = null;
        File jf = Job.fileOf(DumpCheck.workOf(dump, titleId));
        try { if (jf.isFile()) old = Job.read(jf); } catch (IOException e) { /* another format: a new job replaces it */ }
        DumpCheck.Result r = DumpCheck.checkArm32(dump, old == null);
        if (!r.ok()) throw new IOException(r.error + (r.detail.isEmpty() ? "" : "\n" + r.detail));
        if (old != null && old.arm32() && old.dump().getPath().equals(r.dump.getPath()) && old.version() == r.version) {
            String s = old.state();
            if (s.equals("running") || s.equals("paused") || s.equals("failed") || s.equals("pending")) {
                Job.remember(c, old.file);
                return old.file;
            }
        }
        File build;
        try {
            build = new Arm32Store(c.getNoBackupFilesDir()).buildDir(Long.parseUnsignedLong(r.titleId, 16), r.version);
        } catch (NumberFormatException e) {
            throw new IOException("The game files have no title ID this app can build.\n" + r.titleId);
        }
        Job j;
        try {
            j = Job.createArm32(r, build, name(dump, r.titleId));
        } catch (org.json.JSONException e) {
            throw new IOException("The build could not start: " + e.getMessage());
        }
        j.save();
        Job.remember(c, j.file);
        return j.file;
    }

    /** The game's title from its control data (a folder's control.nacp, a .nup's meta block), else its title ID */
    static String name(File dump, String id) {
        try {
            String t;
            if (Nup.isNup(dump) || Nup.picked(dump)) t = Nup.peek(dump).gameMeta().title;
            else {
                File c = DumpLayout.controlDir(dump);
                Nacp.Control n = c == null ? null : Nacp.read(c, Nacp.phoneLanguage());
                t = n == null ? null : n.title;
            }
            if (t != null && !t.trim().isEmpty()) return t.trim();
        } catch (Exception e) {
            android.util.Log.w("Arm32Jobs", "ARM32 game name: " + e.getMessage());
        }
        return id;
    }
}
