// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.zip.CRC32;

/**
 * The game folder of one or more packages (a base game with its update laid over it, {@link OverlayFs}) as
 * an index file for the native reader (runtime/b4s/pkgfs.c), so the game plays straight from the .pkg
 * files: everything the reader needs to find and decode a file without parsing a package itself (the keys,
 * the PFSC block table of each package, and the merged tree). The launcher writes it once when the game is
 * prepared (it holds keys derived from the player's own packages, so it stays in the app's private files).
 *
 * <p>Format "B4SPKIX1", little-endian (docs/research/launcher-pkg.md):
 * <pre>
 *   header   magic[8], u32 version (1), u32 layers, u32 nodes, u32 checks, u64 string bytes
 *   layer    u64 pkg size, u64 PFS image offset (in the .pkg), u64 PFSC offset (in the PFS image),
 *            u64 inner image size, u32 block size, u32 blocks, u32 encrypted (XTS), u32 0,
 *            data key[16], tweak key[16], u64 map[blocks + 1] (each block's start in the PFSC data)
 *   node     u32 path offset, u32 path length, u32 parent (root: 0xFFFFFFFF), u8 type (1 file, 2 folder),
 *            u8 layer (0xFF for folders), u16 0, u64 size, i64 first block (-1: none), i64 entry offset
 *            (a PKG entry file, absolute in its .pkg; -1: none), u64 mtime          (48 bytes)
 *   check    u32 node, u32 CRC-32 of the whole file      (files the reader verifies when it starts)
 *   strings  the paths, UTF-8, relative to the game folder ("" for the root, node 0)
 * </pre>
 * A file's block i is inner block first + i of its layer; the block is stored at PFSC offset + map[b] for
 * map[b + 1] - map[b] bytes: exactly the block size is raw, less is zlib, more is raw or zlib followed by an
 * alignment gap (the same rules as {@link PkgFileSystem}).
 */
public final class PkgIndex {
    public static final String MAGIC = "B4SPKIX1";
    public static final int VERSION = 1;
    static final int NODE_SIZE = 48;
    static final int LAYER_HEAD = 8 * 4 + 4 * 4 + 32;

    private PkgIndex() {}

    /** One package's decoding parameters ({@link PkgFileSystem#indexLayer()}). */
    public static final class Layer {
        final long pkgSize;
        final long pfsOffset;
        final long pfscOffset;
        final long imageSize;
        final int blockSize;
        final boolean encrypted;
        final byte[] dataKey;
        final byte[] tweakKey;
        final long[] map;

        Layer(long pkgSize, long pfsOffset, long pfscOffset, long imageSize, int blockSize, boolean encrypted,
              byte[] dataKey, byte[] tweakKey, long[] map) {
            this.pkgSize = pkgSize;
            this.pfsOffset = pfsOffset;
            this.pfscOffset = pfscOffset;
            this.imageSize = imageSize;
            this.blockSize = blockSize;
            this.encrypted = encrypted;
            this.dataKey = dataKey != null ? dataKey : new byte[16];
            this.tweakKey = tweakKey != null ? tweakKey : new byte[16];
            this.map = map;
        }

        int blocks() {
            return map.length - 1;
        }
    }

    /** What was written: sizes, for the log. */
    public static final class Summary {
        public final int layers, nodes, files, checks;
        public final long bytes, fileBytes;

        Summary(int layers, int nodes, int files, int checks, long bytes, long fileBytes) {
            this.layers = layers;
            this.nodes = nodes;
            this.files = files;
            this.checks = checks;
            this.bytes = bytes;
            this.fileBytes = fileBytes;
        }

        @Override
        public String toString() {
            return layers + " packages, " + files + " files (" + fileBytes + " bytes), " + nodes + " entries, "
                    + checks + " checked files; index " + bytes + " bytes";
        }
    }

    /**
     * Writes the index of {@code game} (a {@link PkgFileSystem}, or an {@link OverlayFs} of them) to {@code out}
     * (via out.tmp and a rename). {@code layers} are the packages in the order the native reader gets their
     * file descriptors (B4S_PKG_FDS): base first, then the update.
     */
    public static Summary write(PkgFs game, List<PkgFileSystem> layers, File out) throws IOException {
        final File tmp = new File(out.getPath() + ".tmp");
        final Summary s;
        try (OutputStream o = new BufferedOutputStream(new FileOutputStream(tmp), 1 << 16)) {
            s = write(game, layers, o);
        }
        if (out.exists() && !out.delete()) throw new PkgException(PkgException.Kind.IO, "cannot replace " + out);
        if (!tmp.renameTo(out)) throw new PkgException(PkgException.Kind.IO, "cannot rename " + tmp + " to " + out);
        return s;
    }

    public static Summary write(PkgFs game, List<PkgFileSystem> layers, OutputStream o) throws IOException {
        final List<Layer> ls = new ArrayList<>();
        final Map<PkgFs, Integer> layerOf = new IdentityHashMap<>();
        for (PkgFileSystem fs : layers) {
            layerOf.put(fs, ls.size());
            ls.add(fs.indexLayer());
        }
        // Breadth-first: a folder's entry comes before its children; each folder's children by name.
        final List<PkgNode> nodes = new ArrayList<>();
        final List<Integer> parents = new ArrayList<>();
        nodes.add(game.root());
        parents.add(-1);
        for (int i = 0; i < nodes.size(); i++) {
            for (PkgNode c : nodes.get(i).children()) {
                nodes.add(c);
                parents.add(i);
            }
        }
        final List<int[]> checks = new ArrayList<>();
        for (int layer = 0; layer < layers.size(); layer++) {
            for (int node : pickChecks(nodes, layers.get(layer))) {
                final PkgNode n = nodes.get(node);
                checks.add(new int[] {node, (int) crc32(game, n)});
            }
        }
        return write(o, ls, nodes, parents, layerOf, checks);
    }

    /** Also for the PC test's synthetic packages (tools/app/pkgtest). */
    static Summary write(OutputStream o, List<Layer> ls, List<PkgNode> nodes, List<Integer> parents,
                         Map<PkgFs, Integer> layerOf, List<int[]> checks) throws IOException {
        final ByteArrayCollector names = new ByteArrayCollector();
        final int[] pathOff = new int[nodes.size()], pathLen = new int[nodes.size()];
        for (int i = 0; i < nodes.size(); i++) {
            final byte[] p = nodes.get(i).path.getBytes(StandardCharsets.UTF_8);
            pathOff[i] = names.size();
            pathLen[i] = p.length;
            names.add(p);
        }
        long written = 0;
        final ByteBuffer h = le(32);
        h.put(MAGIC.getBytes(StandardCharsets.US_ASCII)).putInt(VERSION).putInt(ls.size()).putInt(nodes.size())
                .putInt(checks.size()).putLong(names.size());
        written += put(o, h);
        for (Layer l : ls) {
            final ByteBuffer b = le(LAYER_HEAD);
            b.putLong(l.pkgSize).putLong(l.pfsOffset).putLong(l.pfscOffset).putLong(l.imageSize)
                    .putInt(l.blockSize).putInt(l.blocks()).putInt(l.encrypted ? 1 : 0).putInt(0)
                    .put(l.dataKey, 0, 16).put(l.tweakKey, 0, 16);
            written += put(o, b);
            final ByteBuffer m = le(8 * 8192);
            for (int i = 0; i < l.map.length; i++) {
                m.putLong(l.map[i]);
                if (!m.hasRemaining()) written += put(o, m);
            }
            written += put(o, m);
        }
        int files = 0;
        long fileBytes = 0;
        final ByteBuffer nb = le(NODE_SIZE * 1024);
        for (int i = 0; i < nodes.size(); i++) {
            final PkgNode n = nodes.get(i);
            int layer = 0xFF;
            if (!n.dir) {
                final Integer l = layerOf.get(n.owner);
                if (l == null) throw new PkgException(PkgException.Kind.UNSUPPORTED, n.path + ": not from one of the packages");
                layer = l;
                if (n.blockList != null) throw new PkgException(PkgException.Kind.UNSUPPORTED, n.path + " is fragmented");
                files++;
                fileBytes += n.size;
            }
            nb.putInt(pathOff[i]).putInt(pathLen[i]).putInt(parents.get(i) < 0 ? -1 : parents.get(i))
                    .put((byte) (n.dir ? 2 : 1)).put((byte) layer).putShort((short) 0)
                    .putLong(n.dir ? 0 : n.size).putLong(n.dir ? -1 : n.firstBlock).putLong(n.dir ? -1 : n.entryOffset)
                    .putLong(n.mtime);
            if (!nb.hasRemaining()) written += put(o, nb);
        }
        written += put(o, nb);
        final ByteBuffer cb = le(8 * Math.max(1, checks.size()));
        for (int[] c : checks) cb.putInt(c[0]).putInt(c[1]);
        written += put(o, cb);
        o.write(names.bytes(), 0, names.size());
        written += names.size();
        return new Summary(ls.size(), nodes.size(), files, checks.size(), written, fileBytes);
    }

    /**
     * The files of one package the native reader checks as it starts (CRC-32): its smallest PFS file that has a
     * zlib block, its smallest raw file of several blocks, and its smallest PKG entry file; small, so the
     * check costs little at each start.
     */
    static List<Integer> pickChecks(List<PkgNode> nodes, PkgFileSystem layer) throws IOException {
        int zlib = -1, raw = -1, entry = -1;
        final long limit = 4L << 20;
        for (int i = 0; i < nodes.size(); i++) {
            final PkgNode n = nodes.get(i);
            if (n.dir || n.owner != layer || n.size == 0 || n.size > limit) continue;
            if (n.isPkgEntry()) {
                if (entry < 0 || n.size < nodes.get(entry).size) entry = i;
                continue;
            }
            final long[] st = layer.blockStats(n);
            if (st[1] > 0) {
                if (zlib < 0 || n.size < nodes.get(zlib).size) zlib = i;
            } else if (st[0] >= 2) {
                if (raw < 0 || n.size < nodes.get(raw).size) raw = i;
            }
        }
        final List<Integer> out = new ArrayList<>();
        for (int i : new int[] {zlib, raw, entry}) if (i >= 0) out.add(i);
        return out;
    }

    static long crc32(PkgFs fs, PkgNode n) throws IOException {
        final CRC32 crc = new CRC32();
        final byte[] buf = new byte[1 << 16];
        long pos = 0;
        while (pos < n.size) {
            final int k = fs.read(n, pos, buf, 0, (int) Math.min(buf.length, n.size - pos));
            if (k <= 0) throw new PkgException(PkgException.Kind.CORRUPT, n.path + ": short read");
            crc.update(buf, 0, k);
            pos += k;
        }
        return crc.getValue();
    }

    private static ByteBuffer le(int n) {
        return ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
    }

    private static int put(OutputStream o, ByteBuffer b) throws IOException {
        final int n = b.position();
        o.write(b.array(), 0, n);
        b.clear();
        return n;
    }

    /** A growing byte array (the string table). */
    private static final class ByteArrayCollector {
        private byte[] data = new byte[1 << 16];
        private int size;

        void add(byte[] b) {
            if (size + b.length > data.length) data = java.util.Arrays.copyOf(data, Math.max(data.length * 2, size + b.length));
            System.arraycopy(b, 0, data, size, b.length);
            size += b.length;
        }

        int size() {
            return size;
        }

        byte[] bytes() {
            return data;
        }
    }
}
