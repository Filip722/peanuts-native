package dev.peanuts.app;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * ARM32 games in the normal library, on the JVM (no Android): the one detection rule (Arm32Detect: a main.npdm's flags, a folder, a direct folder or a .nup
 * judged by its newest version). Compiled with Arm32Detect, DumpLayout, Nup, Nsp, Zstd, Pack, Profile, ShaderLibs and a stub BuildConfig by
 * packer/tests/test_android_arm32library.py.
 * <ul>
 * <li>{@code detect <repo> <scratch folder> <python>}: every detection case; prints "ok &lt;n&gt;" and exits 0, or the first failure and exits 1</li>
 * <li>{@code saves <scratch folder>}: the one-time copy of the ARM32 test folder's save into an empty normal save folder (Arm32Saves)</li>
 * <li>{@code steps}: the ARM32 job's steps (Arm32Steps)</li>
 * <li>{@code card}: an ARM32 card's marker (Arm32Card: its pack folder is the game's Arm32Store build folder)</li>
 * <li>{@code encoder <scratch folder>}: code prepared by another ARM32 translator than this app's (BuildConfig.NX_ARM32_ENCODER) needs a new build</li>
 * </ul>
 */
public final class Arm32LibraryJvmTest {
    private static int n;
    static final String TID = "0100000000AB0000";

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static void write(File f, byte[] b) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), b);
    }

    /** An NPDM: META, flags byte 12, an ACI0 with the title ID */
    static byte[] npdm(String tid, int flags) {
        long id = Long.parseUnsignedLong(tid, 16);
        byte[] b = new byte[0x100];
        b[0] = 'M'; b[1] = 'E'; b[2] = 'T'; b[3] = 'A';
        b[12] = (byte) flags;
        b[0x70] = (byte) 0x80;
        b[0x80] = 'A'; b[0x81] = 'C'; b[0x82] = 'I'; b[0x83] = '0';
        for (int i = 0; i < 8; i++) b[0x90 + i] = (byte) (id >>> (8 * i));
        return b;
    }

    static byte[] nso(int seed) {
        byte[] b = new byte[4096];
        b[0] = 'N'; b[1] = 'S'; b[2] = 'O'; b[3] = '0';
        for (int i = 0; i < 32; i++) b[0x40 + i] = (byte) (seed * 31 + i);
        return b;
    }

    /** One version's exefs: main, and main.npdm with these flags */
    static void version(File dir, int flags) throws IOException {
        write(new File(dir, "exefs/main"), nso(flags + 1));
        write(new File(dir, "exefs/main.npdm"), npdm(TID, flags));
    }

    static File nup(File repo, File dump, File out, String python) throws IOException, InterruptedException {
        Process p = new ProcessBuilder(python, "-I", new File(repo, "packer/nup_pack.py").getPath(), dump.getPath(), out.getPath(), "--raw").redirectErrorStream(true).start();
        String o = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        if (p.waitFor() != 0 || !out.isFile()) throw new AssertionError("nup_pack.py failed: " + o);
        return out;
    }

    static void detect(File repo, File run, String python) throws Exception {
        check(Arm32Detect.ofNpdm(npdm(TID, 0x00)) == Arm32Detect.Kind.ARM32, "arm32_flag");
        check(Arm32Detect.ofNpdm(npdm(TID, 0x01)) == Arm32Detect.Kind.ARM64, "arm64_flag");
        check(Arm32Detect.ofNpdm(npdm(TID, 0x02)) == Arm32Detect.Kind.ARM64, "addr_bits");
        check(Arm32Detect.ofNpdm(new byte[16]) == Arm32Detect.Kind.UNKNOWN, "unknown_short");
        byte[] bad = npdm(TID, 0);
        bad[0] = 'X';
        check(Arm32Detect.ofNpdm(bad) == Arm32Detect.Kind.UNKNOWN, "unknown_magic");
        check(Arm32Detect.ofNpdm(null) == Arm32Detect.Kind.UNKNOWN, "unknown_null");

        File base = new File(run, "base-arm32");
        version(new File(base, "base"), 0x00);
        check(Arm32Detect.of(base) == Arm32Detect.Kind.ARM32, "folder_base: " + Arm32Detect.of(base));
        check(Arm32Detect.newestVersion(base) == 0, "folder_base version " + Arm32Detect.newestVersion(base));

        File base64 = new File(run, "base-arm64");
        version(new File(base64, "base"), 0x01);
        check(Arm32Detect.of(base64) == Arm32Detect.Kind.ARM64, "folder_base64");

        File mixed = new File(run, "mixed");
        version(new File(mixed, "base"), 0x01);
        version(new File(mixed, "updates/327680"), 0x00);
        check(Arm32Detect.of(mixed) == Arm32Detect.Kind.ARM32, "newest_update_decides: " + Arm32Detect.of(mixed));
        check(Arm32Detect.newestVersion(mixed) == 327680, "newest_update_decides version " + Arm32Detect.newestVersion(mixed));

        File updOnly = new File(run, "update-only");
        version(new File(updOnly, "updates/65536"), 0x00);
        check(Arm32Detect.of(updOnly) == Arm32Detect.Kind.ARM32, "update_only");
        check(Arm32Detect.newestVersion(updOnly) == 65536, "update_only version");

        File oneVersion = new File(run, "one-version");
        version(oneVersion, 0x00);
        check(Arm32Detect.of(oneVersion) == Arm32Detect.Kind.ARM32, "one_version_folder: " + Arm32Detect.of(oneVersion));

        File empty = new File(run, "empty");
        empty.mkdirs();
        check(Arm32Detect.of(empty) == Arm32Detect.Kind.UNKNOWN, "unknown_missing");
        check(Arm32Detect.newestVersion(empty) == -1, "unknown_missing version");
        check(Arm32Detect.of(new File(run, "nothing-here.nup")) == Arm32Detect.Kind.UNKNOWN, "unknown_missing_nup");

        File nup32 = nup(repo, mixed, new File(run, "mixed.nup"), python);
        check(Arm32Detect.of(nup32) == Arm32Detect.Kind.ARM32, "nup_arm32: " + Arm32Detect.of(nup32));
        check(Arm32Detect.newestVersion(nup32) == 327680, "nup_arm32 version " + Arm32Detect.newestVersion(nup32));
        File nup64 = nup(repo, base64, new File(run, "base64.nup"), python);
        check(Arm32Detect.of(nup64) == Arm32Detect.Kind.ARM64, "nup_arm64: " + Arm32Detect.of(nup64));
    }

    static void card() throws IOException {
        String store = "/data/user/0/dev.nxnative.android.arm32ag/no_backup/arm32-v1/0100F4C009322000-00050000";
        check(Arm32Card.isArm32(store), "arm32_store_dir");
        check(Arm32Card.title(store) == 0x0100F4C009322000L, "arm32_store_dir title");
        check(Arm32Card.version(store) == 327680, "arm32_store_dir version " + Arm32Card.version(store));
        check(!Arm32Card.isArm32("/sdcard/games/0100F4C009322000-work/android-pack"), "old_card_is_arm64");
        check(!Arm32Card.isArm32("/x/no_backup/arm32-v1/0100f4c009322000-00050000"), "lowercase_rejected");
        check(!Arm32Card.isArm32("/x/no_backup/other/0100F4C009322000-00050000"), "other_parent_rejected");
        check(!Arm32Card.isArm32("/x/arm32-v1/0100F4C009322000-0005000"), "short_version_rejected");
        check(!Arm32Card.isArm32(null) && !Arm32Card.isArm32(""), "null_is_arm64");
        String made = new Arm32Store(new File("/x/no_backup")).buildDir(0x0100F4C009322000L, 327680).getPath();
        check(Arm32Card.isArm32(made) && Arm32Card.title(made) == 0x0100F4C009322000L && Arm32Card.version(made) == 327680, "store_buildDir_is_card: " + made);
        check(Arm32Card.title("/x/pack") == 0 && Arm32Card.version("/x/pack") == -1, "not_arm32_values");
    }

    static void saves(File run) throws IOException {
        File files = new File(run, "files");
        File old = Arm32Saves.oldDir(files, 0x0100F4C009322000L);
        check(old.getPath().endsWith("files" + File.separator + "saves" + File.separator + "0100f4c009322000"), "old_dir_name: " + old);
        byte[] save = "story slot 1".getBytes(StandardCharsets.UTF_8);
        write(new File(old, "0/save/slot1.bin"), save);

        File empty = new File(run, "normal-empty");
        check(Arm32Saves.migrate(old, empty), "empty_target_copies");
        check(java.util.Arrays.equals(Files.readAllBytes(new File(empty, "0/save/slot1.bin").toPath()), save), "empty_target_copies bytes");
        check(new File(old, "0/save/slot1.bin").isFile(), "empty_target_copies keeps old");

        File made = new File(run, "normal-made-empty");
        made.mkdirs();
        check(Arm32Saves.migrate(old, made) && new File(made, "0/save/slot1.bin").isFile(), "existing_empty_target_copies");

        File full = new File(run, "normal-full");
        byte[] mine = "normal save".getBytes(StandardCharsets.UTF_8);
        write(new File(full, "a.bin"), mine);
        check(!Arm32Saves.migrate(old, full), "nonempty_target_untouched");
        check(java.util.Arrays.equals(Files.readAllBytes(new File(full, "a.bin").toPath()), mine) && !new File(full, "0").exists(), "nonempty_target_untouched contents");
        check(new File(old, "0/save/slot1.bin").isFile(), "nonempty_target_untouched keeps old");

        check(!Arm32Saves.migrate(new File(run, "no-old"), new File(run, "normal-2")), "missing_old_noop");
        check(!new File(run, "normal-2").exists(), "missing_old_noop makes nothing");
        File emptyOld = new File(run, "empty-old");
        new File(emptyOld, "0").mkdirs();
        check(!Arm32Saves.migrate(emptyOld, new File(run, "normal-3")), "old_without_files_noop");
    }

    /** The ARM32 job's steps among job.json's five (identify, rewrite, split, shaders, pack): check, code and shaders run; split and pack do not */
    static void steps() {
        check(Arm32Steps.COUNT == 3, "arm32_steps count");
        check(Arm32Steps.runs(0) && Arm32Steps.runs(1) && Arm32Steps.runs(3), "arm32_steps run");
        check(!Arm32Steps.runs(2) && !Arm32Steps.runs(4), "arm32_steps skipped");
        check(Arm32Steps.number(0) == 1 && Arm32Steps.number(1) == 2 && Arm32Steps.number(3) == 3, "arm32_steps numbers");
        check(Arm32Steps.number(2) == 2 && Arm32Steps.number(4) == 3, "arm32_steps skipped numbers");
        check(Arm32Steps.number(-1) == 1 && Arm32Steps.number(9) == 3, "arm32_steps out of range");
    }

    /** A build's record (Arm32Store's "current": title, version, the translator's stamp, the file digest, the slot) made by this translator, then by another */
    static void encoder(File run) throws IOException {
        long title = 0x0100F4C009322000L, version = 327680;
        Arm32Store store = new Arm32Store(new File(run, "no_backup"));
        File dir = store.buildDir(title, version);
        byte[] record = new byte[77];
        java.nio.ByteBuffer.wrap(record).order(java.nio.ByteOrder.LITTLE_ENDIAN).putLong(title).putInt((int) version);
        byte[] mine = new byte[32];
        for (int i = 0; i < 32; i++) mine[i] = (byte) Integer.parseInt(BuildConfig.NX_ARM32_ENCODER.substring(2 * i, 2 * i + 2), 16);
        System.arraycopy(mine, 0, record, 12, 32);
        write(new File(dir, "current"), record);
        check(!Arm32Card.outdated(dir.getPath()), "same_translator_current");
        String same = null;
        try { store.resolve(title, version); } catch (IOException e) { same = e.getMessage(); }
        check(same != null && !same.contains("translator"), "same_translator_reaches_the_pack: " + same);   // no pack here: the pack check answers

        record[20] ^= 1;   // another translator's stamp
        write(new File(dir, "current"), record);
        check(Arm32Card.outdated(dir.getPath()), "other_translator_outdated");
        String other = null;
        try { store.resolve(title, version); } catch (IOException e) { other = e.getMessage(); }
        check(other != null && other.contains("ARM32 translator"), "other_translator_refused: " + other);

        check(!Arm32Card.outdated(new File(run, "no_backup/arm32-v1/0100F4C009322000-00000000").getPath()), "no_record_is_not_outdated");
        check(!Arm32Card.outdated("/sdcard/games/x/android-pack"), "arm64_card_is_not_outdated");
    }

    public static void main(String[] a) throws Exception {
        try {
            switch (a[0]) {
                case "detect": detect(new File(a[1]), new File(a[2]), a[3]); break;
                case "card": card(); break;
                case "steps": steps(); break;
                case "saves": saves(new File(a[1])); break;
                case "encoder": encoder(new File(a[1])); break;
                default: throw new AssertionError("unknown mode " + a[0]);
            }
        } catch (AssertionError e) {
            System.out.println("FAIL " + e.getMessage());
            System.exit(1);
        }
        System.out.println("ok " + n);
    }
}
