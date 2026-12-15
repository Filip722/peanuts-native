package dev.pnprobe.a32;

// Native.start returning zero means only that the host thread was started.
// Require its ordered transcript and the separate exit record.
final class LaunchResult {
    private static final String[] EXPECTED = {
        "[nxlaunch] build Probe15",
        "[nxlaunch] nxhost_main starts on its own thread (8 MiB stack)",
        "[a32] startup direct",
        "[a32] prepared package verified | guest exited",
        "[nxlaunch] nxhost_main returned 0: the game ended"
    };

    static String check(String log, String record) {
        if (!"state=host_exit\nrc=0\n".equals(record)) return "abnormal host exit";
        if (log == null || !log.endsWith("\n")) return "incomplete host log";
        int step = 0;
        for (String line : log.split("\n")) {
            if (line.contains("FATAL") || line.contains("CRASH") || line.contains("[a32] FAIL"))
                return "native failure";
            if (step < EXPECTED.length && line.equals(EXPECTED[step])) {
                ++step;
            } else if (line.startsWith("[nxlaunch] build") || line.startsWith("[nxlaunch] nxhost_main")
                    || line.startsWith("[a32] ")) {
                return "conflicting host log";
            }
        }
        return step == EXPECTED.length ? null : "missing launcher step " + (step + 1);
    }
}
