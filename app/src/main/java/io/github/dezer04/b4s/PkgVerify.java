package io.github.dezer04.b4s;

import java.io.IOException;
import java.nio.channels.FileChannel;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

import io.github.dezer04.b4s.pkg.PkgFileSystem;
import io.github.dezer04.b4s.pkg.PkgNode;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §3, owner's §9 decision 5): "Periksa
 * isi file .pkg", an optional pass that reads every file of a package through the launcher's own reader
 * (PkgFileSystem.read: every compressed block inflated, as the game's reader does), so a damaged block ("inflates to -1",
 * a copy or download that did not finish) is found before Main instead of as a black screen. It reads the whole
 * package (about 30 GB for the base game: minutes), so it is offered (the first-run flow's Siapkan step, Diagnostik, the
 * crash notice after a "rusak" verdict), never run on its own.
 */
final class PkgVerify {
    private PkgVerify() {}

    /** Bytes so far, bytes in all, the file being read. */
    interface Progress {
        void update(long done, long total, String file);
    }

    static final class Result {
        /** The file that failed and where (null: every file read), the reader's message. */
        String badPath, error;
        long badPos, bytes, files;
        boolean cancelled;
    }

    /** About how long the pass takes (seconds) at the phones' 60-120 MB/s: shown before it starts. */
    static long estimateSeconds(long bytes) {
        return Math.max(10, bytes / (80L << 20));
    }

    static Result run(FileChannel ch, String name, Progress p, AtomicBoolean cancel) throws IOException {
        final Result r = new Result();
        try (PkgFileSystem fs = PkgFileSystem.open(ch, name, 4)) {
            final List<PkgNode> files = new ArrayList<>();
            walk(fs.root(), files);
            long total = 0;
            for (PkgNode f : files) total += f.size();
            final byte[] buf = new byte[1 << 20];
            long done = 0, shown = 0;
            for (PkgNode f : files) {
                long pos = 0;
                try {
                    while (pos < f.size()) {
                        if (cancel.get()) {
                            r.cancelled = true;
                            return r;
                        }
                        final int n = fs.read(f, pos, buf, 0, (int) Math.min(buf.length, f.size() - pos));
                        if (n <= 0) throw new IOException("short read");
                        pos += n;
                        done += n;
                        if (done - shown >= (16L << 20)) {
                            shown = done;
                            p.update(done, total, f.path());
                        }
                    }
                } catch (IOException | RuntimeException e) {
                    r.badPath = f.path();
                    r.badPos = pos;
                    r.error = String.valueOf(e.getMessage());
                    r.bytes = done;
                    return r;
                }
                r.files++;
            }
            r.bytes = done;
            p.update(done, total, "");
            return r;
        }
    }

    private static void walk(PkgNode n, List<PkgNode> out) {
        if (n == null) return;
        if (!n.isDirectory()) {
            out.add(n);
            return;
        }
        for (PkgNode c : n.children()) walk(c, out);
    }
}
