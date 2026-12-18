package dev.peanuts.app;

import java.io.File;

/**
 * Whether a library card is an ARM32 game's: its pack folder is the game's Arm32Store build folder (no_backup/arm32-v1/&lt;TITLE&gt;-&lt;VERSION&gt;, as
 * Arm32Store.build names it), which no ARM64 pack can be. The marker is stored with the card (its pack field), so Home never reads the game's NPDM to draw
 * it, and every card written before ARM32 games came to the library reads as ARM64.
 */
public final class Arm32Card {
    static final String STORE = "arm32-v1";
    /** The card's state on Home and its game page */
    public static final String LABEL = "ARM32 (experimental)";
    private static final String NAME = "[0-9A-F]{16}-[0-9A-F]{8}";

    private Arm32Card() {}

    /** The notice before an ARM32 game's first Build (GameSheet.startBuild: once a game, remembered in the app's "arm32" preferences) */
    public static final String NOTICE = "Its code is 32-bit ARM. This test app runs such games on an experimental ARM32 path, which the release app does not carry.\n\n"
            + "The build converts the code, writes the game's data into the app's own storage (about the size of the game) and makes its shaders on this phone, "
            + "which can take a while.\n\n"
            + "The game may crash or draw parts wrongly, and not every Game setting takes effect yet. Your game files and saves stay as they are.";

    public static String noticeTitle(String name) { return name + " is an ARM32 game"; }

    /** An ARM32 card this app can play: the test app's ARM32 builds (BuildConfig.NX_ARM32_PREPARED); every other app shows it as a game it does not include */
    public static boolean playable(String packDir) { return BuildConfig.NX_ARM32_PREPARED && isArm32(packDir) && listed(String.format(java.util.Locale.ROOT, "%016X", title(packDir))); }

    /** A playable ARM32 card whose code another version of the ARM32 translator made: it needs a new build (Arm32Store.sameEncoder) */
    public static boolean outdated(String packDir) { return playable(packDir) && Arm32Store.outdated(new File(packDir)); }

    /** Whether this title is an ARM32 game of this app: its profile says arch 32 (BuildConfig.NX_ARM32_TITLES). An ARM32 game without one is a game this app does not include */
    public static boolean listed(String titleId) {
        if (!BuildConfig.NX_ARM32_PREPARED || titleId == null) return false;
        for (String t : BuildConfig.NX_ARM32_TITLES.split(" ")) if (t.equalsIgnoreCase(titleId)) return true;
        return false;
    }

    static boolean isArm32(String packDir) {
        if (packDir == null || packDir.isEmpty()) return false;
        File d = new File(packDir), parent = d.getParentFile();
        return d.getName().matches(NAME) && parent != null && parent.getName().equals(STORE);
    }

    /** The card's title ID, 0 when it is not an ARM32 card */
    static long title(String packDir) {
        return isArm32(packDir) ? Long.parseUnsignedLong(new File(packDir).getName().substring(0, 16), 16) : 0;
    }

    /** The version its code was prepared from, -1 when it is not an ARM32 card */
    static long version(String packDir) {
        return isArm32(packDir) ? Long.parseLong(new File(packDir).getName().substring(17), 16) : -1;
    }
}
