package dev.peanuts.app;

/**
 * LowRamNotice on the JVM, driven by packer/tests/test_android_low_ram_notice.py.
 * Prints "ok" or throws AssertionError.
 */
public final class LowRamNoticeJvmTest {
    private static void check(boolean cond, String what) {
        if (!cond) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        check(LowRamNotice.THRESHOLD_MB == 3072L, "threshold is 3 GiB");
        check("Low memory".equals(LowRamNotice.TITLE), "title");

        // availableMb: valid MemAvailable wins over fallback bytes
        String meminfo = "MemTotal:       7800000 kB\nMemFree:         512000 kB\nMemAvailable:   2097152 kB\n";
        check(LowRamNotice.availableMb(meminfo, 5L * 1024L * 1024L * 1024L) == 2048L, "valid MemAvailable");
        check(LowRamNotice.availableMb("MemAvailable: 1572864 kB\r\n", 0L) == 1536L, "CRLF MemAvailable");

        // availableMb: missing or invalid MemAvailable falls back to availMemBytes
        long twoHalfGb = 2560L * 1024L * 1024L;
        check(LowRamNotice.availableMb("MemTotal: 7800000 kB\n", twoHalfGb) == 2560L, "missing MemAvailable fallback");
        check(LowRamNotice.availableMb(null, twoHalfGb) == 2560L, "null meminfo fallback");
        check(LowRamNotice.availableMb("", twoHalfGb) == 2560L, "empty meminfo fallback");
        check(LowRamNotice.availableMb("MemAvailable: 0 kB\n", twoHalfGb) == 2560L, "zero MemAvailable fallback");
        check(LowRamNotice.availableMb("MemAvailable: 500 kB\n", twoHalfGb) == 2560L, "sub-1 MiB MemAvailable fallback");
        check(LowRamNotice.availableMb("MemAvailable: 500 kB\n", 0L) == 0L, "sub-1 MiB MemAvailable with zero bytes");
        check(LowRamNotice.availableMb("MemAvailable: -4096 kB\n", twoHalfGb) == 2560L, "negative MemAvailable fallback");
        check(LowRamNotice.availableMb("MemAvailable: abc kB\n", twoHalfGb) == 2560L, "malformed MemAvailable fallback");
        check(LowRamNotice.availableMb("MemAvailable:\n", twoHalfGb) == 2560L, "empty value MemAvailable fallback");

        // availableMb: both missing, zero, or negative
        check(LowRamNotice.availableMb(null, 0L) == 0L, "null and zero");
        check(LowRamNotice.availableMb("", 0L) == 0L, "empty and zero");
        check(LowRamNotice.availableMb(null, -1048576L) == 0L, "null and negative bytes");
        check(LowRamNotice.availableMb("MemAvailable: 0 kB\n", 0L) == 0L, "zero meminfo and zero bytes");
        check(LowRamNotice.availableMb("MemAvailable: -2048 kB\n", -1L) == 0L, "negative both");
        check(LowRamNotice.availableMb("MemAvailable: notanumber kB\n", 0L) == 0L, "malformed and zero");
        check(LowRamNotice.availableMb("MemAvailable:\n", 0L) == 0L, "blank value and zero");

        // hasFilebackOverride
        check(LowRamNotice.hasFilebackOverride("DM_MEM_FILEBACK=1"), "override =1");
        check(LowRamNotice.hasFilebackOverride("DM_MEM_FILEBACK=0"), "override =0");
        check(LowRamNotice.hasFilebackOverride("  DM_MEM_FILEBACK = 0  "), "override with whitespace");
        check(LowRamNotice.hasFilebackOverride("DM_FOO=1\n\tDM_MEM_FILEBACK=1\r\nDM_BAR=2"), "override multiline");
        check(!LowRamNotice.hasFilebackOverride("# DM_MEM_FILEBACK=1"), "commented override");
        check(!LowRamNotice.hasFilebackOverride("   #DM_MEM_FILEBACK=0"), "indented commented override");
        check(LowRamNotice.hasFilebackOverride("DM_MEM_FILEBACK_KINDS=shader"), "kinds key matches");
        check(LowRamNotice.hasFilebackOverride("DM_MEM_FILEBACK_KINDS=shader,texture"), "kinds multi matches");
        check(!LowRamNotice.hasFilebackOverride("DM_MEM_FILEBACK"), "key without equals");
        check(!LowRamNotice.hasFilebackOverride("=1"), "empty key");
        check(!LowRamNotice.hasFilebackOverride((String) null), "null gameEnv");
        check(!LowRamNotice.hasFilebackOverride(""), "empty gameEnv");
        check(!LowRamNotice.hasFilebackOverride("   \n# comment\nDM_OTHER=1"), "unrelated lines");
        check(!LowRamNotice.hasFilebackOverride((String[]) null), "null envSources array");
        check(!LowRamNotice.hasFilebackOverride(), "empty envSources varargs");
        check(LowRamNotice.hasFilebackOverride("DM_MEM_FILEBACK=0", "", ""), "override in env.txt");
        check(LowRamNotice.hasFilebackOverride("", "", "DM_MEM_FILEBACK=1"), "override in env-<id>.txt");
        check(LowRamNotice.hasFilebackOverride("# DM_MEM_FILEBACK=1", "DM_MEM_FILEBACK_KINDS=shader", ""), "kinds override across sources");

        // shouldOffer boundaries
        check(LowRamNotice.shouldOffer(3071L, false, false, false, ""), "3071 offers");
        check(!LowRamNotice.shouldOffer(3072L, false, false, false, ""), "3072 does not offer");
        check(!LowRamNotice.shouldOffer(4096L, false, false, false, ""), "4096 does not offer");
        check(!LowRamNotice.shouldOffer(0L, false, false, false, ""), "0 does not offer");
        check(!LowRamNotice.shouldOffer(-1L, false, false, false, ""), "-1 does not offer");
        check(!LowRamNotice.shouldOffer(2048L, true, false, false, ""), "ramSaverOn suppresses");
        check(!LowRamNotice.shouldOffer(2048L, false, true, false, ""), "dismissed suppresses");
        check(!LowRamNotice.shouldOffer(2048L, false, false, true, ""), "automatedLaunch suppresses");
        check(!LowRamNotice.shouldOffer(2048L, false, false, false, "DM_MEM_FILEBACK=0"), "DM_MEM_FILEBACK=0 suppresses");
        check(!LowRamNotice.shouldOffer(2048L, false, false, false, "DM_MEM_FILEBACK_KINDS=shader"), "DM_MEM_FILEBACK_KINDS suppresses");
        check(LowRamNotice.shouldOffer(2048L, false, false, false, (String) null), "null gameEnv offers");
        check(!LowRamNotice.shouldOffer(2048L, false, false, false, "DM_MEM_FILEBACK=0", "", ""), "env.txt override suppresses");
        check(!LowRamNotice.shouldOffer(2048L, false, false, false, "", "", "DM_MEM_FILEBACK=1"), "env-<id>.txt override suppresses");
        check(!LowRamNotice.shouldOffer(2048L, false, false, false, "DM_OTHER=1", "", "DM_MEM_FILEBACK_KINDS=shader"), "kinds override in env-<id>.txt suppresses");
        check(LowRamNotice.shouldOffer(2048L, false, false, false, 4L << 30, ""), "4 GiB free cache offers");
        check(!LowRamNotice.shouldOffer(2048L, false, false, false, (4L << 30) - 1L, ""), "below 4 GiB free cache suppresses");

        // message copy
        String normal = LowRamNotice.message("Super Mario Odyssey", 2048L);
        check(normal.contains("2.0 GB"), "formatted GB: " + normal);
        check(normal.contains("Super Mario Odyssey"), "game name: " + normal);
        check(normal.contains("RAM saver"), "mentions RAM saver: " + normal);
        check(normal.contains("Game settings › Advanced › RAM saver"), "settings path: " + normal);
        check(normal.indexOf('\u2014') < 0 && normal.indexOf('\u2013') < 0, "no em/en dashes: " + normal);

        String nullName = LowRamNotice.message(null, 1536L);
        check(nullName.contains("1.5 GB"), "1.5 GB: " + nullName);
        check(nullName.contains("this game"), "null gameName fallback: " + nullName);
        check(!nullName.contains("null"), "no literal null: " + nullName);
        check(nullName.indexOf('\u2014') < 0 && nullName.indexOf('\u2013') < 0, "no dashes in fallback: " + nullName);

        String blankName = LowRamNotice.message("   ", 1024L);
        check(blankName.contains("1.0 GB"), "1.0 GB: " + blankName);
        check(blankName.contains("this game"), "blank gameName fallback: " + blankName);

        String justBelow = LowRamNotice.message("Zelda", 3071L);
        check(justBelow.contains("2.9 GB") && !justBelow.contains("3.0 GB"), "3071 MiB floors to 2.9 GB: " + justBelow);

        System.out.println("ok");
    }
}
