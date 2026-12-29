package dev.peanuts.build;

import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/** Words for the features the kit reader says are missing. The reader decides whether a version works. */
public final class KitNeeds {
    private KitNeeds() {}

    public static String words(String app, List<String> missing) {
        String release = app == null || app.isEmpty() ? "a newer app" : "app " + app + " or newer";
        Set<String> names = new LinkedHashSet<>();
        for (String key : missing) {
            switch (key) {
                case "nvn2.dlss":
                case "nvn2.mesh": names.add("Switch 2 graphics"); break;
                case "arch.arm32": names.add("32-bit game support"); break;
                case "kit.code_word": names.add("code patches"); break;
                case "kit.ram_saver": names.add("automatic RAM saver"); break;
                case "kit.guest_vulkan": names.add("Vulkan game profiles"); break;
                case "hid.vibration-session": names.add("controller vibration sessions"); break;
                case "friends.play-history-key": names.add("play history support"); break;
                case "rewriter.jump-masked-tbnz": names.add("jump table support"); break;
                case "movies.eos-last-time": names.add("the movie playback fix"); break;
                case "shader.ttdat-v13": names.add("TT Games archive support"); break;
                case "shader.nvn-copy-source": names.add("embedded shader scanning"); break;
                case "vk.b2t-volume": names.add("3D texture copies"); break;
                case "vk.b2t-gather": names.add("texture copies across buffers"); break;
                case "vk.b2t-grid": names.add("large texture copies"); break;
                case "vk.gw-upload": names.add("ordered texture uploads"); break;
                case "vk.hagi": names.add("Hagi graphics support"); break;
                case "rewriter.large-modules": names.add("large game modules"); break;
                case "vk.sdk-resolver": names.add("Vulkan function lookup"); break;
            }
        }
        if (names.isEmpty()) return release;
        StringBuilder text = new StringBuilder(release).append(" with ");
        int i = 0;
        for (String name : names) {
            if (i > 0) text.append(i == names.size() - 1 ? " and " : ", ");
            text.append(name);
            i++;
        }
        return text.toString();
    }
}
