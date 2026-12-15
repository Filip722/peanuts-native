package dev.pnprobe.a32;

public final class LaunchResultTest {
    private static final String R = "state=host_exit\nrc=0\n";
    private static final String L1 = "[nxlaunch] build Probe15";
    private static final String L2 = "[nxlaunch] nxhost_main starts on its own thread (8 MiB stack)";
    private static final String ENTRY = "[a32] startup direct";
    private static final String L3 = "[a32] prepared package verified | guest exited";
    private static final String L4 = "[nxlaunch] nxhost_main returned 0: the game ended";
    private static final String OK = L1 + "\n" + L2 + "\n" + ENTRY + "\n" + L3 + "\n" + L4 + "\n";

    private static void ok(String name, String log, String rec) {
        String e = LaunchResult.check(log, rec);
        if (e != null) throw new AssertionError(name + " failed: " + e);
    }

    private static void bad(String name, String log, String rec) {
        if (LaunchResult.check(log, rec) == null) throw new AssertionError(name + " accepted");
    }

    public static void main(String[] args) {
        ok("exact", OK, R);
        ok("red_warn", L1 + "\n[RED] warn: audio\n" + L2 + "\ninfo\n" + ENTRY + "\n" + L3 + "\n" + L4 + "\n", R);
        bad("missing_entry", OK.replace(ENTRY + "\n", ""), R);
        bad("wrong_entry", OK.replace(ENTRY, "[a32] startup nnosInitialize"), R);
        bad("repeated_entry", OK.replace(ENTRY, ENTRY + "\n" + ENTRY), R);
        bad("null_log", null, R);
        bad("null_rec", OK, null);
        bad("rec_extra", OK, R + "x=1\n");
        bad("rec_rc1", OK, "state=host_exit\nrc=1\n");
        bad("rec_no_lf", OK, "state=host_exit\nrc=0");
        bad("truncated", L1 + "\n" + L2 + "\n" + ENTRY + "\n" + L3 + "\n", R);
        bad("partial_line", "x" + OK, R);
        bad("crlf", OK.replace("\n", "\r\n"), R);
        bad("out_of_order", L1 + "\n" + L3 + "\n" + L2 + "\n" + L4 + "\n", R);
        bad("log_no_lf", OK.substring(0, OK.length() - 1), R);
        bad("duplicate", OK + L4 + "\n", R);
        bad("fatal", OK + "FATAL: abort\n", R);
        bad("crash", OK + "CRASH at 0x0\n", R);
        bad("a32_fail", OK + "[a32] FAIL bad\n", R);
        bad("conflict_rc", OK + "[nxlaunch] nxhost_main returned 1: err\n", R);
        bad("conflict_build", "[nxlaunch] build Probe12\n" + OK, R);
    }
}
