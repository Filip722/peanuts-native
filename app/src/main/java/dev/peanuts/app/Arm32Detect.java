package dev.peanuts.app;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * Whether a game's code is ARM32 (AArch32), by its main.npdm: the meta header's flags (byte 12) carry the 64-bit instruction bit (bit 0) and the address
 * space type (bits 1 and 3); all of them zero is a 32-bit program. A game is judged by its newest version's NPDM (an update can change it), the same version
 * Prepare builds. Every input the library takes: a game folder (base/, updates/&lt;v&gt;/, or exefs/ at its top), a direct NSP/XCI folder (the same layout
 * beside nsp-direct.tsv), a .nup or a .nsp. UNKNOWN when nothing can be read: the caller then takes the normal ARM64 path, which says what is wrong.
 */
public final class Arm32Detect {
    public enum Kind { ARM32, ARM64, UNKNOWN }

    private Arm32Detect() {}

    static Kind ofNpdm(byte[] npdm) {
        if (npdm == null || npdm.length < 0x80 || npdm[0] != 'M' || npdm[1] != 'E' || npdm[2] != 'T' || npdm[3] != 'A') return Kind.UNKNOWN;
        return (npdm[12] & 0x0b) == 0 ? Kind.ARM32 : Kind.ARM64;
    }

    /** The newest version a game holds (DumpLayout.newest), -1 when none */
    static long newestVersion(File game) {
        return DumpLayout.newest(game);
    }

    public static Kind of(File game) {
        try {
            return ofNpdm(npdm(game));
        } catch (IOException | RuntimeException e) {
            return Kind.UNKNOWN;
        }
    }

    /** The newest version's main.npdm bytes, null when the game has none */
    private static byte[] npdm(File game) throws IOException {
        long v = DumpLayout.newest(game);
        if (Nup.isNup(game)) {
            if (v < 0) return null;   // a picked .nup's path is a stand-in (Nup.picked): Nup.open reads it through the app's opener
            List<Nup> all = new ArrayList<>();
            all.add(Nup.open(game));
            all.addAll(Nup.companions(game));   // the other versions of an NSP game, each an NSP of its own
            for (Nup n : all)
                for (Nup.Pkg p : n.packages) {
                    boolean code = p.kind == Nup.BASE || p.kind == Nup.UPDATE;
                    long pv = p.kind == Nup.BASE ? 0L : p.version;
                    if (!code || p.program() != 0 || pv != v) continue;
                    Nup.Node f = n.lookup(p, "exefs/main.npdm");
                    if (f != null && !f.dir) return n.read(f, -1);
                }
            return null;
        }
        File f = v >= 0 ? new File(DumpLayout.path(game, v, "exefs/main.npdm")) : Pack.npdmOf(game);
        return f != null && f.isFile() ? Files.readAllBytes(f.toPath()) : null;
    }
}
