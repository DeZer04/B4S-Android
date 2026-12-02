// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Writes a {@link PkgFs} (one package, or an update over a base) to a folder, over whatever is there.
 * Files are read in package order, split into segments that worker threads decode and write with
 * positional writes; memory stays at a few MB per thread whatever the package size.
 */
public final class PkgExtractor {
    private PkgExtractor() {}

    /** Bytes per work unit; a file is split into units so big files use every thread. */
    static final long SEGMENT = 64L << 20;
    /** Bytes per read/write call. */
    static final int CHUNK = PkgFileSystem.MAX_BATCH * 0x10000;

    public static final class Options {
        /** Worker threads (decrypt, inflate, write). */
        public int threads = Math.max(1, Math.min(4, Runtime.getRuntime().availableProcessors()));
        /**
         * Skip files already written by an earlier, interrupted run: same size and the modification
         * time this extractor stamps on a finished file (the PFS inode time).
         */
        public boolean resume;
        /** Free space to leave on the destination. */
        public long reserveBytes = 64L << 20;
        /** Minimum interval between progress callbacks. */
        public long progressIntervalMs = 250;
    }

    /** Extracts one package (base game, or an update on its own) into {@code outDir}. */
    public static long extract(File pkg, File outDir, PkgProgress progress, AtomicBoolean cancel) throws IOException {
        try (PkgFileSystem fs = PkgFileSystem.open(pkg)) {
            return extract(fs, outDir, progress, cancel, new Options());
        }
    }

    /**
     * Writes every file of {@code fs} below {@code outDir} (created if needed); existing files are
     * overwritten, other files are left alone. Returns the bytes written.
     *
     * @throws PkgException DISK_FULL (checked before starting, and on write errors), CANCELLED, CORRUPT, IO
     */
    public static long extract(PkgFs fs, File outDir, PkgProgress progress, AtomicBoolean cancel, Options opt)
            throws IOException {
        final Options o = opt != null ? opt : new Options();
        final AtomicBoolean cancelFlag = cancel != null ? cancel : new AtomicBoolean();
        mkdirs(outDir);

        // folders first (also empty ones), then the plan
        final List<PkgNode> files = new ArrayList<>();
        final ArrayList<PkgNode> stack = new ArrayList<>();
        stack.add(fs.root());
        while (!stack.isEmpty()) {
            final PkgNode d = stack.remove(stack.size() - 1);
            mkdirs(d.path.isEmpty() ? outDir : new File(outDir, d.path));
            for (PkgNode c : d.children()) {
                if (c.dir) stack.add(c);
                else files.add(c);
            }
        }
        final Map<PkgFs, Integer> layer = new IdentityHashMap<>();
        for (PkgNode f : files) if (!layer.containsKey(f.owner)) layer.put(f.owner, layer.size());
        Collections.sort(files, (a, b) -> {
            final int la = layer.get(a.owner), lb = layer.get(b.owner);
            if (la != lb) return Integer.compare(la, lb);
            return Long.compare(a.physicalOrder(), b.physicalOrder());
        });

        long total = 0;
        long need = 0;
        final List<Target> targets = new ArrayList<>(files.size());
        for (PkgNode f : files) {
            final File out = new File(outDir, f.path);
            final long have = out.isFile() ? out.length() : 0;
            if (out.isDirectory()) throw new PkgException(PkgException.Kind.IO, out + " is a folder, a file is expected");
            if (o.resume && have == f.size && f.mtime > 0 && Math.abs(out.lastModified() - f.mtime * 1000) < 2000) {
                continue;
            }
            targets.add(new Target(f, out));
            total += f.size;
            need += Math.max(0, f.size - have);
        }
        final long free = outDir.getUsableSpace();
        if (need + o.reserveBytes > free) {
            throw new PkgException(PkgException.Kind.DISK_FULL, String.format(Locale.ROOT,
                    "not enough space in %s: %.2f GB needed, %.2f GB free", outDir, need / 1e9, free / 1e9));
        }

        final List<Unit> units = new ArrayList<>();
        for (Target t : targets) {
            final int n = (int) Math.max(1, (t.node.size + SEGMENT - 1) / SEGMENT);
            t.remaining.set(n);
            for (int i = 0; i < n; i++) units.add(new Unit(t, i * SEGMENT, Math.min(t.node.size, (i + 1) * SEGMENT)));
        }

        final Run run = new Run(fs, units, total, progress, cancelFlag, o, outDir);
        final int threads = Math.max(1, Math.min(o.threads, units.size()));
        final List<Thread> workers = new ArrayList<>();
        for (int i = 1; i < threads; i++) {
            final Thread t = new Thread(run::work, "pkg-extract-" + i);
            t.start();
            workers.add(t);
        }
        run.work();
        for (Thread t : workers) {
            try {
                t.join();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                cancelFlag.set(true);
            }
        }
        final Throwable err = run.error.get();
        if (err != null) {
            for (Target t : targets) t.closeQuietly();
            if (err instanceof PkgException) throw (PkgException) err;
            if (err instanceof IOException) throw (IOException) err;
            if (err instanceof RuntimeException) throw (RuntimeException) err;
            throw new PkgException(PkgException.Kind.IO, String.valueOf(err), err);
        }
        if (cancelFlag.get()) throw new PkgException(PkgException.Kind.CANCELLED, "cancelled");
        if (progress != null) progress.onProgress(total, total, null);
        return total;
    }

    private static void mkdirs(File d) throws PkgException {
        if (d.isDirectory()) return;
        if (d.exists()) throw new PkgException(PkgException.Kind.IO, d + " is a file, a folder is expected");
        if (!d.mkdirs() && !d.isDirectory()) throw new PkgException(PkgException.Kind.IO, "cannot create " + d);
    }

    /** One output file; opened by the first unit, closed by the last. */
    private static final class Target {
        final PkgNode node;
        final File out;
        final AtomicInteger remaining = new AtomicInteger();
        private FileChannel ch;
        private RandomAccessFile raf;
        private boolean opened;

        Target(PkgNode node, File out) {
            this.node = node;
            this.out = out;
        }

        synchronized FileChannel channel() throws IOException {
            if (!opened) {
                opened = true;
                raf = new RandomAccessFile(out, "rw");
                raf.setLength(node.size);
                ch = raf.getChannel();
            }
            if (ch == null) throw new PkgException(PkgException.Kind.IO, out + " already closed");
            return ch;
        }

        synchronized void finish() throws IOException {
            if (ch != null) {
                raf.close();
                ch = null;
            } else if (!opened) {
                // an empty file: nothing was written
                try (RandomAccessFile r = new RandomAccessFile(out, "rw")) {
                    r.setLength(0);
                }
            }
            opened = true;
            if (node.mtime > 0) out.setLastModified(node.mtime * 1000);
        }

        synchronized void closeQuietly() {
            try {
                if (raf != null) raf.close();
            } catch (IOException ignored) {
                // best effort
            }
            ch = null;
        }
    }

    private static final class Unit {
        final Target target;
        final long from;
        final long to;

        Unit(Target target, long from, long to) {
            this.target = target;
            this.from = from;
            this.to = to;
        }
    }

    private static final class Run {
        final PkgFs fs;
        final List<Unit> units;
        final long total;
        final PkgProgress progress;
        final AtomicBoolean cancel;
        final Options o;
        final File outDir;
        final AtomicInteger next = new AtomicInteger();
        final AtomicLong done = new AtomicLong();
        final AtomicLong lastReport = new AtomicLong();
        final AtomicReference<Throwable> error = new AtomicReference<>();

        Run(PkgFs fs, List<Unit> units, long total, PkgProgress progress, AtomicBoolean cancel, Options o, File outDir) {
            this.fs = fs;
            this.units = units;
            this.total = total;
            this.progress = progress;
            this.cancel = cancel;
            this.o = o;
            this.outDir = outDir;
        }

        void work() {
            final byte[] buf = new byte[CHUNK];
            try {
                while (error.get() == null && !cancel.get()) {
                    final int i = next.getAndIncrement();
                    if (i >= units.size()) break;
                    final Unit u = units.get(i);
                    final Target t = u.target;
                    long pos = u.from;
                    while (pos < u.to) {
                        if (cancel.get() || error.get() != null) return;
                        final int n = (int) Math.min(CHUNK, u.to - pos);
                        final int got = fs.read(t.node, pos, buf, 0, n);
                        if (got != n) throw new PkgException(PkgException.Kind.CORRUPT, t.node.path + ": short read");
                        write(t, buf, n, pos);
                        pos += n;
                        report(done.addAndGet(n), t.node.path);
                    }
                    if (t.remaining.decrementAndGet() == 0) t.finish();
                }
            } catch (Throwable e) {
                error.compareAndSet(null, e);
            }
        }

        private void write(Target t, byte[] buf, int n, long pos) throws IOException {
            try {
                final FileChannel ch = t.channel();
                final ByteBuffer bb = ByteBuffer.wrap(buf, 0, n);
                long p = pos;
                while (bb.hasRemaining()) p += ch.write(bb, p);
            } catch (PkgException e) {
                throw e;
            } catch (IOException e) {
                final String m = String.valueOf(e.getMessage());
                if (m.contains("ENOSPC") || m.contains("No space") || m.contains("not enough space")
                        || outDir.getUsableSpace() < (4L << 20)) {
                    throw new PkgException(PkgException.Kind.DISK_FULL, "disk full while writing " + t.out, e);
                }
                throw new PkgException(PkgException.Kind.IO, "cannot write " + t.out + ": " + m, e);
            }
        }

        private void report(long d, String path) {
            if (progress == null) return;
            final long now = System.nanoTime() / 1_000_000;
            final long last = lastReport.get();
            if (now - last >= o.progressIntervalMs && lastReport.compareAndSet(last, now)) {
                progress.onProgress(d, total, path);
            }
        }
    }
}
