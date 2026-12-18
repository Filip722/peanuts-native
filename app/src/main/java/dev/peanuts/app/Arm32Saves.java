package dev.peanuts.app;

import java.io.File;
import java.io.IOException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.Locale;
import java.util.stream.Stream;

/**
 * An ARM32 game's save from the experimental test screen (files/saves/&lt;title id&gt;) carried into the normal save folder the first time the game is played
 * from the library. Copied only into a missing or empty folder, so a save the player already has is never overwritten; the old folder is never changed or
 * deleted, so the copy can be checked against it.
 */
final class Arm32Saves {
    private Arm32Saves() {}

    /** The test screen's save folder of a title: &lt;internal files&gt;/saves/&lt;title id, lower case&gt; */
    static File oldDir(File internalFiles, long title) {
        return new File(new File(internalFiles, "saves"), String.format(Locale.ROOT, "%016x", title));
    }

    /** Copies oldDir's tree into target when target is missing or empty and oldDir holds a file; true when it copied */
    static boolean migrate(File oldDir, File target) throws IOException {
        Path from = oldDir.toPath(), to = target.toPath();
        if (!Files.isDirectory(from, LinkOption.NOFOLLOW_LINKS) || !hasFile(from)) return false;
        if (Files.exists(to, LinkOption.NOFOLLOW_LINKS)) {
            if (!Files.isDirectory(to, LinkOption.NOFOLLOW_LINKS)) return false;
            try (Stream<Path> l = Files.list(to)) { if (l.findAny().isPresent()) return false; }
        }
        Files.walkFileTree(from, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult preVisitDirectory(Path d, BasicFileAttributes a) throws IOException {
                Files.createDirectories(to.resolve(from.relativize(d).toString()));
                return FileVisitResult.CONTINUE;
            }

            @Override public FileVisitResult visitFile(Path f, BasicFileAttributes a) throws IOException {
                if (a.isRegularFile()) Files.copy(f, to.resolve(from.relativize(f).toString()));   // links and other kinds are not a save's
                return FileVisitResult.CONTINUE;
            }
        });
        return true;
    }

    private static boolean hasFile(Path dir) throws IOException {
        try (Stream<Path> w = Files.walk(dir)) { return w.anyMatch(p -> Files.isRegularFile(p, LinkOption.NOFOLLOW_LINKS)); }
    }
}
