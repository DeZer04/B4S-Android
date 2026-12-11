// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Random;
import java.util.TreeMap;
import java.util.zip.CRC32;
import java.util.zip.Deflater;
import java.util.zip.Inflater;

import javax.crypto.Cipher;
import javax.crypto.spec.SecretKeySpec;

/**
 * PC checks of the native reader's index ({@link PkgIndex}, runtime/b4s/pkgfs.c), same package for access:
 * <ul>
 * <li>{@link Reader}: a Java copy of pkgfs.c's decoding, from the index alone. On the real packages its
 *     reads must equal {@link PkgFileSystem}'s (the index holds the right keys, tables and blocks).</li>
 * <li>{@link #synthetic}: a made-up package pair (random keys and data, no game data) with every block kind
 *     (raw, zlib, raw and zlib before an alignment gap, a short last block, an unencrypted image, PKG entry
 *     files), its index, and the expected CRC-32 of each file: what pkgfs_test.c on Linux must print.</li>
 * </ul>
 * B4S, 2026-12-11 (mixed source): the Reader also reads an index's folder layers (version 2), and each made-up package is
 * also a file system of its own ({@link SynPkg}) for MixedTest to lay folders with.
 */
public final class IndexCheck {
    private IndexCheck() {}

    // =====================================================================================
    // the index, read back as pkgfs.c reads it

    public static final class Reader implements AutoCloseable {
        final List<PkgIndex.Layer> layers = new ArrayList<>();
        final List<FileChannel> channels = new ArrayList<>();
        /** B4S, 2026-12-11: a folder layer's folder (null for a package). */
        final List<File> folders = new ArrayList<>();
        public final List<String> paths = new ArrayList<>();
        public int version;
        final List<long[]> nodes = new ArrayList<>(); // {parent, type, layer, size, firstBlock, entryOffset}
        public final List<long[]> checks = new ArrayList<>(); // {node, crc}

        public Reader(File index, List<File> packages) throws IOException {
            final ByteBuffer b = ByteBuffer.wrap(Files.readAllBytes(index.toPath())).order(ByteOrder.LITTLE_ENDIAN);
            final byte[] magic = new byte[8];
            b.get(magic);
            version = b.getInt();
            if (!PkgIndex.MAGIC.equals(new String(magic, StandardCharsets.US_ASCII))
                    || version != PkgIndex.VERSION && version != PkgIndex.VERSION_FOLDERS) {
                throw new IOException("not an index");
            }
            final int nl = b.getInt(), nn = b.getInt(), nc = b.getInt();
            final long names = b.getLong();
            for (int i = 0; i < nl; i++) {
                final long pkgSize = b.getLong(), pfsOff = b.getLong(), pfscOff = b.getLong(), image = b.getLong();
                final int bs = b.getInt(), blocks = b.getInt(), enc = b.getInt(), kind = b.getInt();
                final byte[] dk = new byte[16], tk = new byte[16];
                b.get(dk);
                b.get(tk);
                final long[] map = new long[blocks + 1];
                for (int k = 0; k <= blocks; k++) map[k] = b.getLong();
                if (kind == 1 && version == PkgIndex.VERSION_FOLDERS) {
                    layers.add(PkgIndex.Layer.folder());
                } else if (kind == 0) {
                    layers.add(new PkgIndex.Layer(pkgSize, pfsOff, pfscOff, image, bs, enc != 0, dk, tk, map));
                } else {
                    throw new IOException("layer kind " + kind + " in an index of version " + version);
                }
            }
            final int[] off = new int[nn], len = new int[nn];
            for (int i = 0; i < nn; i++) {
                off[i] = b.getInt();
                len[i] = b.getInt();
                final long parent = b.getInt() & 0xFFFFFFFFL;
                final int type = b.get() & 0xFF, layer = b.get() & 0xFF;
                b.getShort();
                nodes.add(new long[] {parent, type, layer, b.getLong(), b.getLong(), b.getLong()});
                b.getLong();
            }
            for (int i = 0; i < nc; i++) checks.add(new long[] {b.getInt(), b.getInt() & 0xFFFFFFFFL});
            final byte[] strings = new byte[(int) names];
            b.get(strings);
            for (int i = 0; i < nn; i++) paths.add(new String(strings, off[i], len[i], StandardCharsets.UTF_8));
            if (packages.size() != nl) throw new IOException(nl + " packages in the index, " + packages.size() + " given");
            for (int i = 0; i < nl; i++) {
                if (layers.get(i).folder) {
                    if (!packages.get(i).isDirectory()) throw new IOException(packages.get(i) + ": a folder layer needs a folder");
                    channels.add(null);
                    folders.add(packages.get(i));
                    continue;
                }
                final FileChannel ch = new RandomAccessFile(packages.get(i), "r").getChannel();
                channels.add(ch);
                folders.add(null);
                if (ch.size() != layers.get(i).pkgSize) throw new IOException(packages.get(i) + ": size differs from the index");
            }
        }

        public int nodeCount() {
            return nodes.size();
        }

        public boolean isFile(int i) {
            return nodes.get(i).length > 0 && nodes.get(i)[1] == 1;
        }

        /** B4S, 2026-12-11: the node's parent (-1 for the root). */
        public int parent(int i) {
            return (int) nodes.get(i)[0];
        }

        /** B4S, 2026-12-11: the file's layer is a folder. */
        public boolean inFolder(int i) {
            return isFile(i) && layers.get((int) nodes.get(i)[2]).folder;
        }

        /** B4S, 2026-12-11: the file's layer number. */
        public int layer(int i) {
            return (int) nodes.get(i)[2];
        }

        public long size(int i) {
            return nodes.get(i)[3];
        }

        /** Like b4s_pkgfs_read: whole runs of blocks straight, partial blocks one at a time. */
        public int read(int i, long pos, byte[] dst, int dstOff, int len) throws IOException {
            final long[] n = nodes.get(i);
            final long size = n[3];
            if (pos >= size || len == 0) return 0;
            final int total = (int) Math.min(len, size - pos);
            final PkgIndex.Layer l = layers.get((int) n[2]);
            final FileChannel ch = channels.get((int) n[2]);
            if (l.folder) {
                // B4S, 2026-12-11: "<folder>/<path>", as pkgfs.c reads a folder layer's file
                if (n[4] >= 0 || n[5] >= 0) throw new IOException(paths.get(i) + ": a folder's file with a block or an entry");
                try (RandomAccessFile f = new RandomAccessFile(new File(folders.get((int) n[2]), paths.get(i)), "r")) {
                    f.seek(pos);
                    f.readFully(dst, dstOff, total);
                }
                return total;
            }
            if (n[5] >= 0) {
                readFully(ch, n[5] + pos, dst, dstOff, total);
                return total;
            }
            final int bs = l.blockSize;
            final byte[] one = new byte[bs];
            int done = 0;
            while (done < total) {
                final long p = pos + done, block = n[4] + p / bs;
                final int in = (int) (p % bs), want = total - done;
                if (in == 0 && want >= bs) {
                    final int run = Math.min(PkgFileSystem.MAX_BATCH, want / bs);
                    for (int k = 0; k < run; k++) decodeBlock(l, ch, block + k, dst, dstOff + done + k * bs);
                    done += run * bs;
                } else {
                    final int k = Math.min(bs - in, want);
                    decodeBlock(l, ch, block, one, 0);
                    System.arraycopy(one, in, dst, dstOff + done, k);
                    done += k;
                }
            }
            return total;
        }

        private static void decodeBlock(PkgIndex.Layer l, FileChannel ch, long b, byte[] dst, int o) throws IOException {
            final int bs = l.blockSize;
            final long start = l.map[(int) b], stored = l.map[(int) b + 1] - start, eff = Math.min(stored, bs);
            final long rel = l.pfscOffset + start;
            final long a = l.encrypted ? rel & ~0xFFFL : rel, e = l.encrypted ? (rel + eff + 0xFFF) & ~0xFFFL : rel + eff;
            final byte[] buf = new byte[(int) (e - a)];
            readFully(ch, l.pfsOffset + a, buf, 0, buf.length);
            if (l.encrypted) new Xts(l.dataKey, l.tweakKey).decrypt(buf, 0, buf.length, a >>> 12);
            final int at = (int) (rel - a);
            if (stored == bs) {
                System.arraycopy(buf, at, dst, o, bs);
                return;
            }
            final Inflater inf = new Inflater();
            try {
                if (stored > bs) {
                    final byte[] t = new byte[bs];
                    if (inflate(inf, buf, at, bs, t) == bs && inf.finished()) System.arraycopy(t, 0, dst, o, bs);
                    else System.arraycopy(buf, at, dst, o, bs);
                    return;
                }
                final byte[] t = new byte[bs];
                final int got = inflate(inf, buf, at, (int) stored, t);
                if (got == bs || (b == l.blocks() - 1 && got >= 0 && got == l.imageSize - (long) (l.blocks() - 1) * bs)) {
                    System.arraycopy(t, 0, dst, o, bs);
                    return;
                }
                throw new IOException("block " + b + " inflates to " + got);
            } finally {
                inf.end();
            }
        }

        private static int inflate(Inflater inf, byte[] src, int at, int len, byte[] out) {
            inf.setInput(src, at, len);
            int got = 0;
            try {
                while (got < out.length) {
                    final int k = inf.inflate(out, got, out.length - got);
                    if (k == 0 && (inf.finished() || inf.needsInput() || inf.needsDictionary())) break;
                    got += k;
                }
            } catch (java.util.zip.DataFormatException e) {
                return -1;
            }
            return got;
        }

        public long crc(int i) throws IOException {
            final CRC32 c = new CRC32();
            final byte[] buf = new byte[1 << 20];
            for (long at = 0; at < size(i);) {
                final int k = read(i, at, buf, 0, buf.length);
                c.update(buf, 0, k);
                at += k;
            }
            return c.getValue();
        }

        @Override
        public void close() throws IOException {
            for (FileChannel c : channels) if (c != null) c.close();
        }
    }

    static void readFully(FileChannel ch, long pos, byte[] b, int off, int len) throws IOException {
        final ByteBuffer bb = ByteBuffer.wrap(b, off, len);
        while (bb.hasRemaining()) {
            final int k = ch.read(bb, pos + bb.position() - off);
            if (k < 0) throw new IOException("end of file");
        }
    }

    // =====================================================================================
    // a synthetic package pair

    /**
     * Writes base.pkg, update.pkg, game.idx and expected.txt ("crc32 path" per file) into {@code dir}. B4S, 2026-12-11: the
     * pair, each package a file system of its own (MixedTest).
     */
    public static SynPkg[] synthetic(File dir, long seed) throws Exception {
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        final Random r = new Random(seed);
        final SynPkg base = new SynPkg(new File(dir, "base.pkg")), update = new SynPkg(new File(dir, "update.pkg"));
        final Map<PkgFs, Integer> layerOf = new IdentityHashMap<>();
        layerOf.put(base, 0);
        layerOf.put(update, 1);
        final TreeMap<String, byte[]> content = new TreeMap<>();
        final TreeMap<String, long[]> placement = new TreeMap<>(); // {layer, firstBlock, entryOffset}

        final List<PkgIndex.Layer> layers = new ArrayList<>();
        // base: encrypted, 64 KiB blocks, every block kind
        final List<byte[]> baseFiles = new ArrayList<>();
        final String[] baseNames = {"eboot.bin", "nativePS4/rom/a.arc", "nativePS4/rom/B.ARC", "nativePS4/rom/sub/c.arc",
                "nativePS4/sound/se.stqr", "nativePS4/movie/m.mp4", "nativePS4/empty.bin", "Zeta/last.bin"};
        final int[] baseSizes = {3 * 65536 + 17, 65536, 200000, 5, 1234567, 600000, 0, 70000};
        final int[] baseKinds = {0, 1, 2, 0, 1, 0, 2, 0};
        for (int i = 0; i < baseNames.length; i++) baseFiles.add(data(r, baseSizes[i], baseKinds[i]));
        layers.add(base.layer = buildLayer(base.file, r, true, 0x10000, baseNames, baseFiles, 0, content, placement, base));
        // update: not encrypted, 32 KiB blocks, replaces two files and adds one
        final String[] updNames = {"eboot.bin", "nativePS4/rom/B.ARC", "nativePS4/patch/p.arc"};
        final List<byte[]> updFiles = new ArrayList<>();
        final int[] updSizes = {2 * 32768 + 100, 40000, 32768 * 5};
        for (int i = 0; i < updNames.length; i++) updFiles.add(data(r, updSizes[i], (i + 1) % 3));
        layers.add(update.layer = buildLayer(update.file, r, false, 0x8000, updNames, updFiles, 1, content, placement, update));

        // the merged tree, breadth-first as PkgIndex.write lays it out
        final PkgNode root = PkgNode.newDir(null, "", "", 0);
        final Map<String, PkgNode> dirs = new TreeMap<>();
        dirs.put("", root);
        for (Map.Entry<String, byte[]> e : content.entrySet()) {
            final String path = e.getKey();
            final long[] pl = placement.get(path);
            PkgNode parent = root;
            String at = "";
            final String[] parts = path.split("/");
            for (int k = 0; k < parts.length - 1; k++) {
                at = at.isEmpty() ? parts[k] : at + "/" + parts[k];
                PkgNode d = dirs.get(at);
                if (d == null) {
                    d = PkgNode.newDir(null, parts[k], at, 0);
                    dirs.put(at, d);
                    parent.put(d);
                }
                parent = d;
            }
            parent.put(new PkgNode(pl[0] == 0 ? base : update, parts[parts.length - 1], path, false, e.getValue().length,
                    1600000000L, pl[1], null, pl[2], pl[2] >= 0 ? 0x1000 : 0));
        }
        final List<PkgNode> nodes = new ArrayList<>();
        final List<Integer> parents = new ArrayList<>();
        nodes.add(root);
        parents.add(-1);
        for (int i = 0; i < nodes.size(); i++) {
            for (PkgNode c : nodes.get(i).children()) {
                nodes.add(c);
                parents.add(i);
            }
        }
        final List<int[]> checks = new ArrayList<>();
        try (PrintWriter w = new PrintWriter(new File(dir, "expected.txt"), "UTF-8")) {
            for (int i = 0; i < nodes.size(); i++) {
                final PkgNode n = nodes.get(i);
                if (n.dir) continue;
                final CRC32 c = new CRC32();
                c.update(content.get(n.path));
                w.printf(Locale.ROOT, "%08x %d %s%n", c.getValue(), n.size, n.path);
                if (n.path.endsWith(".stqr") || n.path.equals("eboot.bin") || n.path.startsWith("sce_sys")) {
                    checks.add(new int[] {i, (int) c.getValue()});
                }
            }
        }
        try (OutputStream o = new FileOutputStream(new File(dir, "game.idx"))) {
            System.out.println("index: " + PkgIndex.write(o, layers, nodes, parents, layerOf, checks));
        }
        return new SynPkg[] {base, update};
    }

    /**
     * B4S, 2026-12-11 (mixed source): one made-up package as a file system: its own files (at their blocks, its param.sfo
     * at its entry offset), read from the bytes it was made of; its index layer.
     */
    public static final class SynPkg implements PkgFs {
        public final File file;
        PkgIndex.Layer layer;
        final TreeMap<String, byte[]> content = new TreeMap<>();
        final TreeMap<String, long[]> placement = new TreeMap<>();
        private PkgNode root;

        SynPkg(File file) {
            this.file = file;
        }

        @Override
        public synchronized PkgNode root() {
            if (root != null) return root;
            root = PkgNode.newDir(this, "", "", 0);
            final Map<String, PkgNode> dirs = new TreeMap<>();
            dirs.put("", root);
            for (Map.Entry<String, byte[]> e : content.entrySet()) {
                final String path = e.getKey();
                final long[] pl = placement.get(path);
                PkgNode parent = root;
                String at = "";
                final String[] parts = path.split("/");
                for (int k = 0; k < parts.length - 1; k++) {
                    at = at.isEmpty() ? parts[k] : at + "/" + parts[k];
                    PkgNode d = dirs.get(at);
                    if (d == null) {
                        d = PkgNode.newDir(this, parts[k], at, 0);
                        dirs.put(at, d);
                        parent.put(d);
                    }
                    parent = d;
                }
                parent.put(new PkgNode(this, parts[parts.length - 1], path, false, e.getValue().length, 1600000000L, pl[1], null,
                        pl[2], pl[2] >= 0 ? 0x1000 : 0));
            }
            return root;
        }

        @Override
        public int read(PkgNode f, long pos, byte[] buf, int off, int len) {
            byte[] d = content.get(f.path);
            if (d == null && f.entryOffset >= 0) {
                // an entry under another name (an overlay's param.base.sfo): by its offset
                for (Map.Entry<String, long[]> e : placement.entrySet()) if (e.getValue()[2] == f.entryOffset) d = content.get(e.getKey());
            }
            if (len == 0) return 0;
            if (pos >= d.length) return -1;
            final int n = (int) Math.min(len, d.length - pos);
            System.arraycopy(d, (int) pos, buf, off, n);
            return n;
        }

        /** The bytes of one of its files (null if it has none at that path). */
        public byte[] bytes(String path) {
            return content.get(path);
        }

        @Override
        public void close() {
        }
    }

    /** Random data: kind 0 incompressible, 1 compressible text, 2 runs and zeros. */
    private static byte[] data(Random r, int size, int kind) {
        final byte[] d = new byte[size];
        if (kind == 0) {
            r.nextBytes(d);
        } else if (kind == 1) {
            final byte[] words = "basara sumeragi date masamune sanada yukimura oda nobunaga ".getBytes(StandardCharsets.US_ASCII);
            for (int i = 0; i < size; i++) d[i] = words[(i * 7 + r.nextInt(3)) % words.length];
        } else {
            for (int i = 0; i < size; i++) d[i] = (byte) ((i / 4096) % 3 == 0 ? 0 : r.nextInt(4));
        }
        return d;
    }

    /**
     * One package: [header filler][entry file: sce_sys/param.sfo of this layer][PFS image: filler, then the
     * PFSC data at pfscOff], the image XTS-encrypted by sector when {@code encrypted}. Files are laid out
     * block after block in the inner image; each block is stored raw or zlib, some followed by a gap.
     */
    private static PkgIndex.Layer buildLayer(File out, Random r, boolean encrypted, int bs, String[] names, List<byte[]> files,
                                             int layer, Map<String, byte[]> content, Map<String, long[]> placement, SynPkg own)
            throws Exception {
        // the inner image: the files one after another, each from a block boundary
        final ByteArrayOutputStream inner = new ByteArrayOutputStream();
        final long[] first = new long[names.length];
        for (int i = 0; i < names.length; i++) {
            first[i] = files.get(i).length == 0 ? -1 : inner.size() / bs;
            inner.write(files.get(i));
            final int pad = (bs - inner.size() % bs) % bs;
            if (i < names.length - 1) inner.write(new byte[pad]); // the last block of the image stays short
        }
        final byte[] img = inner.toByteArray();
        final int blocks = (img.length + bs - 1) / bs;
        // PFSC data: each block raw or zlib; after some, an alignment gap
        final ByteArrayOutputStream pfsc = new ByteArrayOutputStream();
        final long[] map = new long[blocks + 1];
        final long dataStart = 0x400;
        pfsc.write(new byte[(int) dataStart]);
        int gaps = 0, zlibs = 0;
        for (int b = 0; b < blocks; b++) {
            map[b] = pfsc.size();
            final int len = Math.min(bs, img.length - b * bs);
            final byte[] blk = new byte[bs];
            System.arraycopy(img, b * bs, blk, 0, len);
            final Deflater def = new Deflater(Deflater.BEST_SPEED);
            def.setInput(blk, 0, b == blocks - 1 ? len : bs);
            def.finish();
            final byte[] z = new byte[bs + 1024];
            final int zn = def.deflate(z);
            final boolean fits = def.finished() && zn < bs;
            def.end();
            final boolean gapAfter = b > 0 && b % 5 == 0 && b < blocks - 1;
            if (fits) {
                pfsc.write(z, 0, zn);
                zlibs++;
                if (gapAfter) {
                    // zlib then padding: stored length > block size
                    pfsc.write(new byte[bs + 4096 - zn]);
                    gaps++;
                }
            } else {
                pfsc.write(blk, 0, bs); // raw blocks are always whole
                if (gapAfter) {
                    pfsc.write(new byte[8192]);
                    gaps++;
                }
            }
        }
        map[blocks] = pfsc.size();
        // the PFS image: filler, PFSC at pfscOff, padded to whole sectors
        final long pfscOff = 0x30000 + 0x1000L * r.nextInt(4) + (encrypted ? 0 : 0x123);
        final int imageLen = (int) ((pfscOff + pfsc.size() + 0xFFF) & ~0xFFFL);
        final byte[] image = new byte[imageLen];
        r.nextBytes(image);
        System.arraycopy(pfsc.toByteArray(), 0, image, (int) pfscOff, pfsc.size());
        final byte[] dk = new byte[16], tk = new byte[16];
        r.nextBytes(dk);
        r.nextBytes(tk);
        if (encrypted) xtsEncrypt(image, dk, tk);
        // the package: header filler, an entry file, the image
        final byte[] sfo = ("PARAM-" + layer + "-").repeat(37).getBytes(StandardCharsets.US_ASCII);
        final long entryOff = 0x2000 + 13 * layer;
        final long pfsOff = 0x8000;
        try (RandomAccessFile f = new RandomAccessFile(out, "rw")) {
            f.setLength(0);
            final byte[] head = new byte[(int) pfsOff];
            r.nextBytes(head);
            System.arraycopy(sfo, 0, head, (int) entryOff, sfo.length);
            f.write(head);
            f.write(image);
            f.write(new byte[777]); // trailing bytes after the image
        }
        for (int i = 0; i < names.length; i++) {
            content.put(names[i], files.get(i));
            placement.put(names[i], new long[] {layer, first[i], -1});
            own.content.put(names[i], files.get(i));
            own.placement.put(names[i], new long[] {layer, first[i], -1});
        }
        content.put("sce_sys/param.sfo", sfo);
        placement.put("sce_sys/param.sfo", new long[] {layer, -1, entryOff});
        own.content.put("sce_sys/param.sfo", sfo);
        own.placement.put("sce_sys/param.sfo", new long[] {layer, -1, entryOff});
        System.out.printf(Locale.ROOT, "%s: %d blocks of 0x%x (%d zlib, %d with a gap after), image %d bytes, %s%n",
                out.getName(), blocks, bs, zlibs, gaps, img.length, encrypted ? "encrypted" : "plain");
        return new PkgIndex.Layer(out.length(), pfsOff, pfscOff, img.length, bs, encrypted, dk, tk, map);
    }

    /** XTS encryption of whole sectors from sector 0 (the inverse of {@link Xts#decrypt}). */
    static void xtsEncrypt(byte[] buf, byte[] dk, byte[] tk) throws Exception {
        final Cipher e = Cipher.getInstance("AES/ECB/NoPadding");
        e.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(tk, "AES"));
        final Cipher d = Cipher.getInstance("AES/ECB/NoPadding");
        d.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(dk, "AES"));
        for (int i = 0; i < buf.length; i += 4096) {
            final long sector = i / 4096;
            final byte[] t = new byte[16];
            for (int k = 0; k < 8; k++) t[k] = (byte) (sector >>> (8 * k));
            final byte[] et = e.doFinal(t);
            for (int p = 0; p < 4096; p += 16) {
                final byte[] x = new byte[16];
                for (int k = 0; k < 16; k++) x[k] = (byte) (buf[i + p + k] ^ et[k]);
                final byte[] y = d.doFinal(x);
                for (int k = 0; k < 16; k++) buf[i + p + k] = (byte) (y[k] ^ et[k]);
                int carry = 0;
                for (int k = 0; k < 16; k++) {
                    final int top = (et[k] >> 7) & 1;
                    et[k] = (byte) ((et[k] << 1) | carry);
                    carry = top;
                }
                if (carry != 0) et[0] ^= (byte) 0x87;
            }
        }
    }

    /** The synthetic package read back through {@link Reader}: every file's CRC equals expected.txt's. */
    public static boolean checkSynthetic(File dir) throws Exception {
        final List<File> pk = new ArrayList<>();
        pk.add(new File(dir, "base.pkg"));
        pk.add(new File(dir, "update.pkg"));
        final List<String> want = Files.readAllLines(new File(dir, "expected.txt").toPath());
        final TreeMap<String, String> got = new TreeMap<>();
        try (Reader rd = new Reader(new File(dir, "game.idx"), pk)) {
            final Random r = new Random(7);
            for (int i = 0; i < rd.nodeCount(); i++) {
                if (!rd.isFile(i)) continue;
                final long size = rd.size(i);
                final byte[] whole = new byte[(int) size];
                rd.read(i, 0, whole, 0, whole.length);
                // odd-sized reads at odd offsets give the same bytes
                for (int k = 0; k < 20 && size > 0; k++) {
                    final int at = r.nextInt((int) size), len = 1 + r.nextInt((int) Math.min(size - at, 300000));
                    final byte[] part = new byte[len];
                    rd.read(i, at, part, 0, len);
                    for (int q = 0; q < len; q++) {
                        if (part[q] != whole[at + q]) throw new IOException(rd.paths.get(i) + ": partial read differs at " + (at + q));
                    }
                }
                final CRC32 c = new CRC32();
                c.update(whole);
                got.put(rd.paths.get(i), String.format(Locale.ROOT, "%08x %d %s", c.getValue(), size, rd.paths.get(i)));
            }
        }
        final List<String> lines = new ArrayList<>(got.values());
        final List<String> sortedWant = new ArrayList<>(want);
        java.util.Collections.sort(sortedWant, (a, b) -> a.substring(a.indexOf(' ', 9) + 1).compareTo(b.substring(b.indexOf(' ', 9) + 1)));
        final boolean ok = lines.equals(sortedWant);
        System.out.println(ok ? "synthetic: Java index reader OK (" + lines.size() + " files)" : "synthetic: MISMATCH\n" + lines + "\n" + sortedWant);
        return ok;
    }

    static byte[] readAll(InputStream in) throws IOException {
        final ByteArrayOutputStream o = new ByteArrayOutputStream();
        final byte[] b = new byte[1 << 16];
        int n;
        while ((n = in.read(b)) > 0) o.write(b, 0, n);
        return o.toByteArray();
    }
}
