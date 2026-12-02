// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;

/**
 * A read-only file system over one fake-signed PS4 package, read in place: nothing is extracted.
 *
 * <p>Layout (psdevwiki "PKG files" and "PFS"; shadPS4 src/core/file_format/pkg.cpp, pfs.h; checked
 * against this game's packages):
 * <ol>
 * <li>PKG header (big-endian) and entry table. The entries hold the sce_sys files (param.sfo, icons,
 *     trophies, ...) and the keys, see {@link PkgHeader}.</li>
 * <li>The outer PFS image at pfs_image_offset: header in the clear (seed at +0x370), everything after
 *     the first 64 KiB block AES-XTS encrypted in 0x1000-byte sectors with
 *     HMAC-SHA256(EKPFS, LE32(1) ‖ seed) = tweak key ‖ data key. A signed image (32-byte signature
 *     before every block pointer) holding one file, uroot/pfs_image.dat, flagged compressed: a PFSC
 *     container.</li>
 * <li>PFSC: header, then a table of (blocks + 1) start offsets; each 64 KiB block of the inner image is
 *     stored raw (stored length == block size) or zlib-compressed (shorter). The builder sometimes
 *     aligns the next block's start (this game: to 64 MiB at the 2 GiB mark), so a stored length can
 *     exceed the block size: then the block is whichever of zlib/raw decodes to exactly one block.</li>
 * <li>The inner PFS image (plain, unsigned): header, inode table from block 1, directories of dirents;
 *     the game folder is superroot/uroot. Files are contiguous runs of blocks (the builder writes
 *     db[0] and fills the other pointers with all-ones).</li>
 * </ol>
 *
 * <p>A read decrypts only the sectors and inflates only the blocks it needs. Thread-safe: positional
 * reads on one {@link FileChannel}, a pool of per-thread scratch state (cipher, inflater, buffers) and a
 * small LRU of decoded blocks (for reads that do not cover whole blocks; whole blocks go straight to
 * the caller's buffer).
 */
public final class PkgFileSystem implements PkgFs {
    static final int PKG_MAGIC = 0x7F434E54; // "\x7FCNT"
    static final long PFS_MAGIC = 20130315L;
    static final int PFSC_MAGIC = 0x43534650; // "PFSC" little-endian
    /** Most whole blocks decoded per batch (one positional read, one XTS pass). */
    static final int MAX_BATCH = 32;
    /** Default size of the decoded-block LRU (blocks of 64 KiB). */
    public static final int DEFAULT_CACHE_BLOCKS = 32;

    private static final int DT_FILE = 2;
    private static final int DT_DIR = 3;

    private final FileChannel ch;
    private final boolean ownsChannel;
    private final String displayName;
    private final long fileSize;

    // outer PFS
    private final long pfsOff;
    private final long pfsSize;
    private final boolean encrypted;
    private final byte[] dataKey;
    private final byte[] tweakKey;
    // PFSC container (pfscOff relative to pfsOff)
    private final long pfscOff;
    private final long pfscLen;
    private final int bs;
    private final long[] map;
    private final int numBlocks;
    private final long imageSize;

    private final PkgNode root;
    private final PkgInfo info;
    private final List<String> notes = new ArrayList<>();

    private final ConcurrentLinkedQueue<Scratch> pool = new ConcurrentLinkedQueue<>();
    private final int cacheCap;
    private final LinkedHashMap<Long, byte[]> cache = new LinkedHashMap<>(64, 0.75f, true);
    private final ArrayDeque<byte[]> spare = new ArrayDeque<>();
    private volatile boolean closed;

    /** Per-thread working state, pooled. */
    private final class Scratch {
        final Xts xts = encrypted ? new Xts(dataKey, tweakKey) : null;
        final Inflater inf = new Inflater();
        final byte[] enc = new byte[MAX_BATCH * 0x10000 + 2 * Xts.SECTOR];
        final byte[] tmp = new byte[0x10000];
    }

    public static PkgFileSystem open(File pkg) throws IOException {
        return open(pkg, DEFAULT_CACHE_BLOCKS);
    }

    public static PkgFileSystem open(File pkg, int cacheBlocks) throws IOException {
        final RandomAccessFile raf;
        try {
            raf = new RandomAccessFile(pkg, "r");
        } catch (IOException e) {
            throw new PkgException(PkgException.Kind.IO, "cannot open " + pkg + ": " + e.getMessage(), e);
        }
        try {
            return new PkgFileSystem(raf.getChannel(), pkg.getName(), true, cacheBlocks);
        } catch (IOException | RuntimeException e) {
            raf.close();
            throw e;
        }
    }

    /**
     * Opens a package from a channel that supports positional reads (e.g. from a SAF
     * ParcelFileDescriptor: {@code new FileInputStream(pfd.getFileDescriptor()).getChannel()}).
     * The channel is not closed by {@link #close()}.
     */
    public static PkgFileSystem open(FileChannel channel, String displayName, int cacheBlocks) throws IOException {
        return new PkgFileSystem(channel, displayName, false, cacheBlocks);
    }

    private PkgFileSystem(FileChannel ch, String displayName, boolean owns, int cacheBlocks) throws IOException {
        this.ch = ch;
        this.ownsChannel = owns;
        this.displayName = displayName;
        this.cacheCap = Math.max(0, cacheBlocks);
        this.fileSize = ch.size();

        // ---- PKG header, entries, EKPFS
        final PkgHeader h = PkgHeader.read(this::readFully, displayName, fileSize, true);
        this.pfsOff = h.pfsImageOffset;
        this.pfsSize = h.pfsImageSize;
        if (pfsSize <= 0x10000 || pfsOff <= 0 || pfsOff + pfsSize > fileSize) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": PFS image outside the file (truncated download?)");
        }

        // ---- outer PFS header (in the clear)
        final ByteBuffer oh = ByteBuffer.wrap(readRaw(pfsOff, 0x400)).order(ByteOrder.LITTLE_ENDIAN);
        if (oh.getLong(8) != PFS_MAGIC) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": unknown PFS image (magic " + Long.toHexString(oh.getLong(8)) + ")");
        }
        final int outerMode = oh.getShort(0x1C) & 0xFFFF;
        final int obs = oh.getInt(0x20);
        if (obs < 0x1000 || obs > 0x100000 || Integer.bitCount(obs) != 1) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": PFS block size " + obs);
        }
        this.encrypted = (outerMode & 4) != 0;
        if (encrypted) {
            final byte[] msg = new byte[20];
            msg[0] = 1; // LE32(1) ‖ seed
            System.arraycopy(oh.array(), 0x370, msg, 4, 16);
            final byte[] k = PkgCrypto.hmacSha256(h.ekpfs, msg);
            this.tweakKey = Arrays.copyOfRange(k, 0, 16);
            this.dataKey = Arrays.copyOfRange(k, 16, 32);
        } else {
            this.tweakKey = null;
            this.dataKey = null;
        }

        // ---- outer inodes and folders → pfs_image.dat
        final Dinode img = findOuterImage(oh, outerMode, obs);
        this.pfscOff = img.db[0] * obs;
        this.pfscLen = img.size;

        // ---- PFSC header and block table
        final Scratch s0 = acquire();
        final ByteBuffer ph;
        try {
            final int at = readOuter(pfscOff, 0x30, s0);
            ph = ByteBuffer.wrap(Arrays.copyOfRange(s0.enc, at, at + 0x30)).order(ByteOrder.LITTLE_ENDIAN);
        } finally {
            release(s0);
        }
        if (ph.getInt(0) != PFSC_MAGIC) {
            throw new PkgException(PkgException.Kind.NOT_FAKE, displayName + ": no PFSC image where expected (wrong keys?)");
        }
        final int blockSz = ph.getInt(0x0C);
        final long blockSz2 = ph.getLong(0x10);
        final long tableOff = ph.getLong(0x18);
        final long dataStart = ph.getLong(0x20);
        final long dataLen = ph.getLong(0x28);
        if (blockSz != blockSz2 || blockSz < 0x1000 || blockSz > 0x10000 || Integer.bitCount(blockSz) != 1
                || dataLen <= 0 || tableOff < 0x30 || dataStart <= tableOff) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, String.format(Locale.ROOT,
                    "%s: unexpected PFSC header (block %d/%d, table %d, data %d, length %d)",
                    displayName, blockSz, blockSz2, tableOff, dataStart, dataLen));
        }
        this.bs = blockSz;
        this.imageSize = dataLen;
        final long nb = (dataLen + bs - 1) / bs;
        if (nb > Integer.MAX_VALUE - 8 || tableOff + (nb + 1) * 8 > dataStart) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": PFSC block table does not fit");
        }
        this.numBlocks = (int) nb;
        this.map = new long[numBlocks + 1];
        readOuterLongs(pfscOff + tableOff, map);
        if (map[0] != dataStart) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": PFSC block table does not start at the data");
        }
        int gaps = 0;
        for (int i = 0; i < numBlocks; i++) {
            final long d = map[i + 1] - map[i];
            if (d < 0) throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": PFSC block " + i + " has size " + d);
            if (d > bs) gaps++;
        }
        if (map[numBlocks] > pfscLen || pfscOff + pfscLen > pfsSize) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": PFSC data runs past pfs_image.dat");
        }

        // ---- inner PFS header
        final byte[] b0 = new byte[bs];
        decodeInto(0, 1, b0, 0);
        final ByteBuffer ih = ByteBuffer.wrap(b0).order(ByteOrder.LITTLE_ENDIAN);
        if (ih.getLong(8) != PFS_MAGIC) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": inner image is not a PFS");
        }
        final int innerMode = ih.getShort(0x1C) & 0xFFFF;
        if (ih.getInt(0x20) != bs) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": inner block size " + ih.getInt(0x20) + " != PFSC block " + bs);
        }
        if ((innerMode & 4) != 0) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": encrypted inner PFS");
        }
        final long inodeCount = ih.getLong(0x30);
        final long inodeBlocks = ih.getLong(0x40);
        final long superroot = ih.getLong(0x48);
        final boolean signed = (innerMode & 1) != 0;
        final boolean is64 = (innerMode & 2) != 0;
        final int isz = Dinode.size(signed, is64);
        final int perBlock = bs / isz;
        if (inodeCount <= 0 || inodeCount > 10_000_000L || inodeBlocks <= 0 || inodeBlocks * perBlock < inodeCount
                || 1 + inodeBlocks > numBlocks || superroot < 0 || superroot >= inodeCount) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad inode table (" + inodeCount + " in " + inodeBlocks + " blocks)");
        }

        // ---- inner inode table: blocks 1..inodeBlocks
        final Dinode[] in = new Dinode[(int) inodeCount];
        final byte[] buf = new byte[MAX_BATCH * bs];
        int ino = 0;
        for (long blk = 1; blk <= inodeBlocks && ino < inodeCount; blk += MAX_BATCH) {
            final int n = (int) Math.min(MAX_BATCH, inodeBlocks + 1 - blk);
            decodeInto(blk, n, buf, 0);
            final ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN);
            for (int k = 0; k < n && ino < inodeCount; k++) {
                for (int j = 0; j < perBlock && ino < inodeCount; j++, ino++) {
                    in[ino] = Dinode.parse(bb, k * bs + j * isz, signed, is64);
                }
            }
        }

        // ---- inner folders: superroot → uroot → ...
        final PkgNode superNode = innerNode(in, (int) superroot, "", "", true);
        PkgNode uroot = null;
        for (Dirent d : readDir(superNode)) {
            if (d.type == DT_DIR && d.name.equals("uroot")) uroot = innerNode(in, d.ino, "", "", true);
        }
        if (uroot == null) throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": no uroot folder");
        final boolean[] seen = new boolean[(int) inodeCount];
        buildTree(uroot, in, seen, 0);

        // ---- sce_sys files from the PKG entry table
        int added = 0;
        for (PkgHeader.Entry e : h.entries) {
            if (!PkgEntryNames.isPublic(e.id) || e.encrypted()) continue;
            final String rel = PkgEntryNames.name(e.id);
            PkgNode dir = uroot;
            String p = "";
            final String[] parts = ("sce_sys/" + rel).split("/");
            for (int i = 0; i < parts.length - 1; i++) {
                p = p.isEmpty() ? parts[i] : p + "/" + parts[i];
                PkgNode sub = dir.kidMap().get(parts[i]);
                if (sub == null) {
                    sub = PkgNode.newDir(this, parts[i], p, 0);
                    dir.put(sub);
                } else if (!sub.dir) {
                    throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": " + p + " is a file and a folder");
                }
                dir = sub;
            }
            final String nm = parts[parts.length - 1];
            if (dir.kidMap().containsKey(nm)) {
                notes.add("entry " + rel + " is also in the PFS; the PFS copy is used");
                continue;
            }
            dir.put(new PkgNode(this, nm, p + "/" + nm, false, e.size, 0, -1, null, e.offset, e.id));
            added++;
        }
        this.root = uroot;

        int files = 0;
        long bytes = 0;
        for (PkgNode f : allFiles()) {
            files++;
            bytes += f.size;
        }
        this.info = new PkgInfo(displayName, fileSize, h.contentId, h.contentType, h.contentFlags, h.sfo,
                pfsSize, files, bytes);
        final int[] kinds = countBlocks();
        notes.add(String.format(Locale.ROOT,
                "outer PFS mode 0x%x, block 0x%x; pfs_image.dat at block %d, %d bytes stored; PFSC: %d blocks of 0x%x "
                        + "(%d raw, %d zlib, %d with an alignment gap after them); inner PFS mode 0x%x, %d inodes of %d bytes; "
                        + "%d sce_sys files from PKG entries",
                outerMode, obs, img.db[0], pfscLen, numBlocks, bs, kinds[0], kinds[1], gaps, innerMode, inodeCount, isz, added));
    }

    // =====================================================================================
    // public API

    @Override
    public PkgNode root() {
        return root;
    }

    /** Header, param.sfo and file counts. */
    public PkgInfo info() {
        return info;
    }

    /** Diagnostics: layout facts found while opening. */
    public List<String> notes() {
        return notes;
    }

    /** The decoding parameters of this package for the native reader's index ({@link PkgIndex}). */
    PkgIndex.Layer indexLayer() {
        return new PkgIndex.Layer(fileSize, pfsOff, pfscOff, imageSize, bs, encrypted, dataKey, tweakKey, map);
    }

    /** Size of the decompressed inner PFS image. */
    public long imageSize() {
        return imageSize;
    }

    /**
     * How a file is stored: {blocks stored raw, blocks zlib-compressed, stored bytes}. Blocks followed by
     * an alignment gap count as raw. PKG-entry files count as one raw block.
     */
    public long[] blockStats(PkgNode f) throws PkgException {
        final long[] r = new long[3];
        if (f.dir) return r;
        if (f.entryOffset >= 0) {
            r[0] = 1;
            r[2] = f.size;
            return r;
        }
        final long nblk = (f.size + bs - 1) / bs;
        for (long i = 0; i < nblk; i++) {
            final int b = (int) blockOf(f, i);
            final long d = Math.min(bs, map[b + 1] - map[b]);
            r[d < bs ? 1 : 0]++;
            r[2] += d;
        }
        return r;
    }

    @Override
    public int read(PkgNode f, long pos, byte[] dst, int off, int len) throws IOException {
        if (f.owner != this) {
            if (f.owner == null) throw new IllegalArgumentException("node without owner");
            return f.owner.read(f, pos, dst, off, len);
        }
        if (closed) throw new PkgException(PkgException.Kind.IO, displayName + " is closed");
        if (f.dir) throw new PkgException(PkgException.Kind.IO, f.path + " is a folder");
        if (off < 0 || len < 0 || off + len > dst.length || pos < 0) throw new IndexOutOfBoundsException();
        if (len == 0) return 0;
        if (pos >= f.size) return -1;
        final int total = (int) Math.min(len, f.size - pos);
        if (f.entryOffset >= 0) {
            readFully(f.entryOffset + pos, dst, off, total);
            return total;
        }
        int done = 0;
        Scratch s = null;
        try {
            while (done < total) {
                final long p = pos + done;
                final long rel = p / bs;
                final int inBlk = (int) (p % bs);
                final int want = total - done;
                final long blk = blockOf(f, rel);
                if (inBlk == 0 && want >= bs) {
                    int run = 1;
                    final int maxRun = Math.min(MAX_BATCH, want / bs);
                    while (run < maxRun && blockOf(f, rel + run) == blk + run) run++;
                    if (s == null) s = acquire();
                    decode(blk, run, dst, off + done, s);
                    done += run * bs;
                } else {
                    final int n = Math.min(bs - inBlk, want);
                    if (!copyFromCache(blk, inBlk, dst, off + done, n)) {
                        if (s == null) s = acquire();
                        final byte[] b = takeSpare();
                        decode(blk, 1, b, 0, s);
                        System.arraycopy(b, inBlk, dst, off + done, n);
                        putCache(blk, b);
                    }
                    done += n;
                }
            }
        } finally {
            if (s != null) release(s);
        }
        return total;
    }

    @Override
    public void close() throws IOException {
        closed = true;
        Scratch s;
        while ((s = pool.poll()) != null) s.inf.end();
        synchronized (cache) {
            cache.clear();
            spare.clear();
        }
        if (ownsChannel) ch.close();
    }

    // =====================================================================================
    // outer image

    /** Finds uroot/pfs_image.dat in the outer PFS and checks that its blocks are one run. */
    private Dinode findOuterImage(ByteBuffer oh, int mode, int obs) throws IOException {
        final boolean signed = (mode & 1) != 0;
        final boolean is64 = (mode & 2) != 0;
        final long count = oh.getLong(0x30);
        final long iblocks = oh.getLong(0x40);
        final long superroot = oh.getLong(0x48);
        final int isz = Dinode.size(signed, is64);
        if (count <= 0 || count > 4096 || iblocks <= 0 || iblocks > 64 || iblocks * (obs / isz) < count
                || superroot < 0 || superroot >= count) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": unexpected outer PFS (" + count + " inodes)");
        }
        final Dinode[] in = new Dinode[(int) count];
        final byte[] b = new byte[obs];
        int ino = 0;
        for (long blk = 1; blk <= iblocks && ino < count; blk++) {
            readOuterBlock(blk, obs, b);
            final ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
            for (int j = 0; j + isz <= obs && ino < count; j += isz) in[ino++] = Dinode.parse(bb, j, signed, is64);
        }
        Dinode uroot = null;
        for (Dirent d : readOuterDir(in[(int) superroot], obs, b)) {
            if (d.type == DT_DIR && d.name.equals("uroot") && d.ino > 0 && d.ino < count) uroot = in[d.ino];
        }
        Dinode img = null;
        if (uroot != null) {
            for (Dirent d : readOuterDir(uroot, obs, b)) {
                if (d.type == DT_FILE && d.name.equals("pfs_image.dat") && d.ino > 0 && d.ino < count) img = in[d.ino];
            }
        }
        if (img == null) throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": no pfs_image.dat in the PFS");
        final long nblk = (img.size + obs - 1) / obs;
        if (img.size <= 0 || img.blocks < nblk || img.db[0] <= 0 || (img.db[0] + nblk) * obs > pfsSize) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad pfs_image.dat inode");
        }
        // Contiguity: the direct pointers, the single-indirect block, and the last data block through
        // the double-indirect chain. Builders lay the file out as one run; anything else is refused.
        final long first = img.db[0];
        final long none = is64 ? -1L : 0xFFFFFFFFL;
        for (int k = 1; k < Math.min(12, nblk); k++) {
            if (img.db[k] != first + k && img.db[k] != none) throw fragmented();
        }
        if (nblk > 12 && img.ib[0] != none && img.ib[0] != 0) {
            final int per = obs / Dinode.ptrSize(signed, is64);
            final long[] ptr = new long[per];
            readPointers(img.ib[0], obs, signed, is64, b, ptr);
            final long n1 = Math.min(per, nblk - 12);
            for (int k = 0; k < n1; k++) if (ptr[k] != first + 12 + k) throw fragmented();
            final long rest = nblk - 12 - per;
            if (rest > 0) {
                if (rest > (long) per * per || img.ib[1] == none || img.ib[1] == 0) throw fragmented();
                readPointers(img.ib[1], obs, signed, is64, b, ptr);
                final int lastInd = (int) ((rest - 1) / per);
                final long ind = ptr[lastInd];
                readPointers(ind, obs, signed, is64, b, ptr);
                if (ptr[(int) ((rest - 1) % per)] != first + nblk - 1) throw fragmented();
            }
        }
        return img;
    }

    private PkgException fragmented() {
        return new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": pfs_image.dat is not stored as one run");
    }

    private void readPointers(long blk, int obs, boolean signed, boolean is64, byte[] b, long[] out) throws IOException {
        readOuterBlock(blk, obs, b);
        final ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        final int stride = Dinode.ptrSize(signed, is64);
        final int sig = signed ? 32 : 0;
        for (int k = 0; k < out.length; k++) {
            final int q = k * stride + sig;
            out[k] = is64 ? bb.getLong(q) : bb.getInt(q) & 0xFFFFFFFFL;
        }
    }

    private void readOuterBlock(long blk, int obs, byte[] b) throws IOException {
        if (blk <= 0 || (blk + 1) * obs > pfsSize) throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": outer block " + blk + " out of range");
        final long rel = blk * obs;
        readFully(pfsOff + rel, b, 0, obs);
        if (encrypted) {
            final Scratch s = acquire();
            try {
                s.xts.decrypt(b, 0, obs, rel >>> 12);
            } finally {
                release(s);
            }
        }
    }

    private List<Dirent> readOuterDir(Dinode d, int obs, byte[] b) throws IOException {
        final List<Dirent> out = new ArrayList<>();
        final long n = (d.size + obs - 1) / obs;
        if (n > 12) throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": large outer folder");
        for (int i = 0; i < n; i++) {
            readOuterBlock(d.db[i] == (d.is64 ? -1L : 0xFFFFFFFFL) ? d.db[0] + i : d.db[i], obs, b);
            parseDirents(b, obs, "outer", out);
        }
        return out;
    }

    // =====================================================================================
    // block decoding

    private long blockOf(PkgNode f, long rel) throws PkgException {
        final long b = f.blockList != null ? (rel < f.blockList.length ? f.blockList[(int) rel] : -1)
                : f.firstBlock < 0 ? -1 : f.firstBlock + rel;
        if (b < 0 || b >= numBlocks) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": " + f.path + " block " + rel + " out of range");
        }
        return b;
    }

    /** {raw, zlib} block counts of the whole image (a gap block counts as raw). */
    private int[] countBlocks() {
        final int[] c = new int[2];
        for (int i = 0; i < numBlocks; i++) c[map[i + 1] - map[i] < bs ? 1 : 0]++;
        return c;
    }

    private void decodeInto(long first, int n, byte[] dst, int dstOff) throws IOException {
        final Scratch s = acquire();
        try {
            decode(first, n, dst, dstOff, s);
        } finally {
            release(s);
        }
    }

    /**
     * Decodes inner blocks [first, first+n) (n ≤ MAX_BATCH) into dst. Blocks whose stored bytes are
     * adjacent are read and decrypted in one go; an alignment gap starts a new read.
     */
    private void decode(long first, int n, byte[] dst, int dstOff, Scratch s) throws IOException {
        final int f = (int) first;
        final int cap = s.enc.length - 2 * Xts.SECTOR;
        int i = 0;
        while (i < n) {
            final long start = map[f + i];
            long end = start;
            int j = i;
            while (j < n) {
                final long stored = map[f + j + 1] - map[f + j];
                final long eff = Math.min(stored, bs);
                if (j > i && map[f + j] + eff - start > cap) break;
                end = map[f + j] + eff;
                j++;
                if (stored > bs) break; // gap after this block
            }
            final int base = readOuter(pfscOff + start, (int) (end - start), s);
            for (int k = i; k < j; k++) {
                final long stored = map[f + k + 1] - map[f + k];
                decodeOne(f + k, s.enc, base + (int) (map[f + k] - start), stored, dst, dstOff + k * bs, s);
            }
            i = j;
        }
    }

    private void decodeOne(int blk, byte[] src, int at, long stored, byte[] dst, int o, Scratch s) throws PkgException {
        if (stored == bs) {
            System.arraycopy(src, at, dst, o, bs);
            return;
        }
        if (stored > bs) {
            // Followed by an alignment gap: zlib if it inflates to exactly one block, else raw.
            if (inflate(src, at, bs, s.tmp, 0, s.inf) == bs && s.inf.finished()) {
                System.arraycopy(s.tmp, 0, dst, o, bs);
            } else {
                System.arraycopy(src, at, dst, o, bs);
            }
            return;
        }
        final int got = inflate(src, at, (int) stored, dst, o, s.inf);
        if (got == bs) return;
        // the image's last block may be short
        if (blk == numBlocks - 1 && got >= 0 && got == imageSize - (long) (numBlocks - 1) * bs) {
            Arrays.fill(dst, o + got, o + bs, (byte) 0);
            return;
        }
        throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": block " + blk + " inflates to " + got + " bytes");
    }

    /** Inflates one zlib stream into at most one block; returns the byte count, or -1 on bad data. */
    private int inflate(byte[] src, int at, int len, byte[] dst, int o, Inflater inf) {
        inf.reset();
        inf.setInput(src, at, len);
        int got = 0;
        try {
            while (got < bs) {
                final int k = inf.inflate(dst, o + got, bs - got);
                if (k == 0 && (inf.finished() || inf.needsInput() || inf.needsDictionary())) break;
                got += k;
            }
        } catch (DataFormatException e) {
            return -1;
        }
        return got;
    }

    /**
     * Reads (and decrypts) outer-image bytes [rel, rel+len) into s.enc; returns the index in s.enc
     * where byte {@code rel} is.
     */
    private int readOuter(long rel, int len, Scratch s) throws IOException {
        if (!encrypted) {
            readFully(pfsOff + rel, s.enc, 0, len);
            return 0;
        }
        final long a = rel & ~(long) (Xts.SECTOR - 1);
        final long e = (rel + len + Xts.SECTOR - 1) & ~(long) (Xts.SECTOR - 1);
        final int n = (int) (e - a);
        readFully(pfsOff + a, s.enc, 0, n);
        s.xts.decrypt(s.enc, 0, n, a >>> 12);
        return (int) (rel - a);
    }

    /** Reads little-endian longs from the outer image (decrypting), in chunks. */
    private void readOuterLongs(long rel, long[] out) throws IOException {
        final Scratch s = acquire();
        try {
            int i = 0;
            final int chunk = 0x100000;
            while (i < out.length) {
                final int cnt = Math.min(chunk / 8, out.length - i);
                final int base = readOuter(rel + (long) i * 8, cnt * 8, s);
                for (int k = 0; k < cnt; k++) out[i + k] = Xts.getLong(s.enc, base + k * 8);
                i += cnt;
            }
        } finally {
            release(s);
        }
    }

    void readFully(long pos, byte[] b, int off, int len) throws IOException {
        if (pos < 0 || pos + len > fileSize) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": read past the end of the file (truncated?)");
        }
        final ByteBuffer bb = ByteBuffer.wrap(b, off, len);
        long p = pos;
        while (bb.hasRemaining()) {
            final int k = ch.read(bb, p);
            if (k < 0) throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": unexpected end of file");
            p += k;
        }
    }

    byte[] readRaw(long pos, int len) throws IOException {
        final byte[] b = new byte[len];
        readFully(pos, b, 0, len);
        return b;
    }

    private Scratch acquire() {
        final Scratch s = pool.poll();
        return s != null ? s : new Scratch();
    }

    private void release(Scratch s) {
        if (closed || pool.size() >= 8) {
            s.inf.end();
        } else {
            pool.offer(s);
        }
    }

    private boolean copyFromCache(long blk, int inBlk, byte[] dst, int off, int n) {
        if (cacheCap == 0) return false;
        synchronized (cache) {
            final byte[] b = cache.get(blk);
            if (b == null) return false;
            System.arraycopy(b, inBlk, dst, off, n);
            return true;
        }
    }

    private byte[] takeSpare() {
        synchronized (cache) {
            final byte[] b = spare.poll();
            return b != null ? b : new byte[bs];
        }
    }

    /** Cached arrays are only read under the lock, so evicted ones can be reused. */
    private void putCache(long blk, byte[] b) {
        synchronized (cache) {
            if (cacheCap == 0 || closed) {
                if (spare.size() < 4) spare.push(b);
                return;
            }
            final byte[] old = cache.put(blk, b);
            if (old != null && old != b && spare.size() < 4) spare.push(old);
            final Iterator<byte[]> it = cache.values().iterator();
            while (cache.size() > cacheCap && it.hasNext()) {
                final byte[] e = it.next();
                it.remove();
                if (spare.size() < 4) spare.push(e);
            }
        }
    }

    // =====================================================================================
    // inodes, folders

    /**
     * A dinode (psdevwiki "PFS"): mode u16, nlink u16, flags u32, size u64, size_compressed u64, four
     * times u64 (atime, mtime, ctime, birth) and their nsec u32, uid, gid, two spare u64, blocks u32 at
     * 0x60, then 12 direct and 5 indirect block pointers (u32, or u64 in 64-bit images; in signed images
     * each preceded by a 32-byte signature).
     */
    static final class Dinode {
        int mode;
        int flags;
        long size;
        long mtime;
        long blocks;
        boolean is64;
        final long[] db = new long[12];
        final long[] ib = new long[5];

        static int ptrSize(boolean signed, boolean is64) {
            return (signed ? 32 : 0) + (is64 ? 8 : 4);
        }

        static int size(boolean signed, boolean is64) {
            return 0x64 + 17 * ptrSize(signed, is64);
        }

        static Dinode parse(ByteBuffer bb, int p, boolean signed, boolean is64) {
            final Dinode d = new Dinode();
            d.is64 = is64;
            d.mode = bb.getShort(p) & 0xFFFF;
            d.flags = bb.getInt(p + 4);
            d.size = bb.getLong(p + 8);
            d.mtime = bb.getLong(p + 0x20);
            d.blocks = bb.getInt(p + 0x60) & 0xFFFFFFFFL;
            final int stride = ptrSize(signed, is64);
            for (int k = 0; k < 17; k++) {
                final int q = p + 0x64 + k * stride + (signed ? 32 : 0);
                final long v = is64 ? bb.getLong(q) : bb.getInt(q) & 0xFFFFFFFFL;
                if (k < 12) d.db[k] = v;
                else d.ib[k - 12] = v;
            }
            return d;
        }
    }

    private static final class Dirent {
        final int ino;
        final int type;
        final String name;

        Dirent(int ino, int type, String name) {
            this.ino = ino;
            this.type = type;
            this.name = name;
        }
    }

    /** Dirents in one block: {ino, type, namelen, entsize, name}; ino 0 ends the block. Types 2 file, 3 dir, 4 ".", 5 "..". */
    private void parseDirents(byte[] b, int len, String where, List<Dirent> out) throws PkgException {
        final ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        int p = 0;
        while (p + 16 <= len) {
            final int ino = bb.getInt(p);
            final int type = bb.getInt(p + 4);
            final int nlen = bb.getInt(p + 8);
            final int esz = bb.getInt(p + 12);
            if (ino == 0 || esz <= 0) break;
            if (nlen < 0 || p + 16 + nlen > len || esz < 16 + nlen) {
                throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad folder entry in " + where);
            }
            out.add(new Dirent(ino, type, new String(b, p + 16, nlen, StandardCharsets.UTF_8)));
            p += esz;
        }
    }

    private List<Dirent> readDir(PkgNode dir) throws IOException {
        final List<Dirent> out = new ArrayList<>();
        final long nblk = (dir.size + bs - 1) / bs;
        final Scratch s = acquire();
        try {
            for (long i = 0; i < nblk; i++) {
                decode(blockOf(dir, i), 1, s.tmp, 0, s);
                parseDirents(s.tmp, bs, dir.path.isEmpty() ? "/" : dir.path, out);
            }
        } finally {
            release(s);
        }
        return out;
    }

    private void buildTree(PkgNode dir, Dinode[] in, boolean[] seen, int depth) throws IOException {
        if (depth > 64) throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": folders nested too deep");
        for (Dirent d : readDir(dir)) {
            if (d.type != DT_FILE && d.type != DT_DIR) continue; // "." and ".."
            if (d.name.isEmpty() || d.name.equals(".") || d.name.equals("..") || d.name.indexOf('/') >= 0
                    || d.name.indexOf('\\') >= 0 || d.name.indexOf('\0') >= 0) {
                throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad name in " + dir.path);
            }
            if (d.ino <= 0 || d.ino >= seen.length || seen[d.ino]) {
                throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad inode " + d.ino + " in " + dir.path);
            }
            seen[d.ino] = true;
            final String path = dir.path.isEmpty() ? d.name : dir.path + "/" + d.name;
            final PkgNode n = innerNode(in, d.ino, d.name, path, d.type == DT_DIR);
            dir.put(n);
            if (n.dir) buildTree(n, in, seen, depth + 1);
        }
    }

    /** A node for an inner inode: one contiguous run of blocks from db[0]. */
    private PkgNode innerNode(Dinode[] in, int i, String name, String path, boolean dir) throws PkgException {
        final String what = path.isEmpty() ? "/" : path;
        if (i < 0 || i >= in.length || in[i] == null || in[i].mode == 0) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad inode for " + what);
        }
        final Dinode d = in[i];
        if ((d.flags & 1) != 0) {
            throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": " + what + " is compressed inside the inner PFS");
        }
        final long need = (d.size + bs - 1) / bs;
        if (d.size < 0 || d.size > imageSize || need > d.blocks) {
            throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": bad size for " + what);
        }
        long first = -1;
        if (need > 0) {
            first = d.db[0];
            // Unsigned images from the fPKG builders store only db[0] and fill the other pointers with
            // all-ones: one contiguous run (shadPS4 reads files the same way).
            final long none = d.is64 ? -1L : 0xFFFFFFFFL;
            for (int k = 1; k < Math.min(12, need); k++) {
                if (d.db[k] != first + k && d.db[k] != none) {
                    throw new PkgException(PkgException.Kind.UNSUPPORTED, displayName + ": " + what + " is fragmented");
                }
            }
            if (first <= 0 || first + need > numBlocks) {
                throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": " + what + " lies outside the image");
            }
        }
        return new PkgNode(this, name, path, dir, d.size, d.mtime, first, null, -1, 0);
    }

    @Override
    public String toString() {
        return "PkgFileSystem(" + displayName + ")";
    }
}
