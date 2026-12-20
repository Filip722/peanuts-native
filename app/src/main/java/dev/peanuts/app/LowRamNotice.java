package dev.peanuts.app;

import dev.peanuts.build.BuildMemory;

import java.util.Locale;

/**
 * Pure-Java decision and copy helper for the low-memory launch notice that offers RAM saver
 * when available memory is under 3 GiB.
 */
final class LowRamNotice {
    static final long THRESHOLD_MB = 3072L;
    static final long MIN_CACHE_FREE_BYTES = 4L << 30;
    static final String TITLE = "Low memory";

    private LowRamNotice() {}

    /** Available memory in MiB from /proc/meminfo MemAvailable, falling back to ActivityManager availMem bytes. */
    static long availableMb(String meminfo, long availMemBytes) {
        long mb = meminfo == null ? 0L : BuildMemory.meminfoMb(meminfo, "MemAvailable");
        if (mb > 0L) return mb;
        return availMemBytes > 0L ? availMemBytes / (1024L * 1024L) : 0L;
    }

    /** True when any environment source (e.g. env.txt, gameEnv, env-&lt;titleId&gt;.txt) explicitly sets DM_MEM_FILEBACK or DM_MEM_FILEBACK_KINDS. */
    static boolean hasFilebackOverride(String... envSources) {
        if (envSources == null) return false;
        for (String env : envSources) {
            if (env == null || env.isEmpty()) continue;
            for (String raw : env.split("\n")) {
                String line = raw.trim();
                if (line.isEmpty() || line.startsWith("#")) continue;
                int eq = line.indexOf('=');
                if (eq <= 0) continue;
                String key = line.substring(0, eq).trim();
                if (key.equals("DM_MEM_FILEBACK") || key.equals("DM_MEM_FILEBACK_KINDS")) return true;
            }
        }
        return false;
    }

    /** Whether to show the RAM saver launch prompt for the current available memory, cache free space, and environment override sources. */
    static boolean shouldOffer(long availMb, boolean ramSaverOn, boolean dismissed, boolean automatedLaunch, long cacheFreeBytes, String... envSources) {
        return cacheFreeBytes >= MIN_CACHE_FREE_BYTES
                && shouldOffer(availMb, ramSaverOn, dismissed, automatedLaunch, envSources);
    }

    /** Whether to show the RAM saver launch prompt for the current available memory and environment override sources. */
    static boolean shouldOffer(long availMb, boolean ramSaverOn, boolean dismissed, boolean automatedLaunch, String... envSources) {
        return !automatedLaunch
                && !ramSaverOn
                && !dismissed
                && !hasFilebackOverride(envSources)
                && availMb > 0L
                && availMb < THRESHOLD_MB;
    }

    /** Player-facing explanation shown in the low-memory launch sheet. */
    static String message(String gameName, long availMb) {
        String target = gameName == null || gameName.trim().isEmpty() ? "this game" : gameName.trim();
        double gb = Math.floor(Math.max(0L, availMb) * 10.0 / 1024.0) / 10.0;
        String free = String.format(Locale.US, "%.1f GB", gb);
        return "Only " + free + " of memory is available before starting " + target + ".\n\n"
                + "RAM saver keeps large texture pools in cache storage instead of RAM so Android is less likely to close the game. "
                + "You can change this anytime in Game settings › Advanced › RAM saver.";
    }
}
