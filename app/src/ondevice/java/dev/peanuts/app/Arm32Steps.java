package dev.peanuts.app;

/**
 * An ARM32 job's steps among job.json's five (Job.STEPS: identify, rewrite, split, shaders, pack). It runs three: identify (checking the game files, and
 * whether matching prepared code is already there), rewrite (converting the game's code, scripts/prepare_arm32.py) and shaders (making shaders for this phone,
 * scripts/prepare_arm32_shaders.py); split and pack are not ARM32 steps and are done from the start. The slots stay the ARM64 job's, so every reader of
 * job.json (Home's card, the Builds page, Share log) reads an ARM32 job as it reads any other.
 */
final class Arm32Steps {
    /** The steps it runs, as Job.STEPS indexes */
    private static final int[] RUN = {0, 1, 3};
    static final int COUNT = RUN.length;

    private Arm32Steps() {}

    static boolean runs(int step) {
        for (int r : RUN) if (r == step) return true;
        return false;
    }

    /** "Step n of COUNT" for a step index: its place among the steps it runs (a step it does not run: the last one before it), 1..COUNT */
    static int number(int step) {
        int n = 1;
        for (int k = 0; k < RUN.length; k++) if (RUN[k] <= step) n = k + 1;
        return n;
    }
}
