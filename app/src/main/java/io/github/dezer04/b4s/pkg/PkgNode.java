// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * A file or folder of a {@link PkgFs}. Immutable once the file system is open; safe to share between
 * threads. Paths are relative to the game folder, '/'-separated, without a leading slash ("" is the
 * root), e.g. {@code "sce_module/libc.prx"}.
 */
public final class PkgNode {
    /** The file system that serves {@link PkgFs#read} for this node (an overlay hands out its layers' nodes). */
    final PkgFs owner;
    final String name;
    final String path;
    final boolean dir;
    final long size;
    /** Modification time from the PFS inode, seconds since 1970 (0 if unknown). */
    final long mtime;

    /** PFS data: first block of the inner image, or -1 (no data, or an entry). */
    final long firstBlock;
    /** PFS data: one block number per data block when the file is not contiguous, else null. */
    final long[] blockList;
    /** PKG entry data: absolute offset in the .pkg, or -1. */
    final long entryOffset;
    /** PKG entry id, or 0. */
    final int entryId;

    private final TreeMap<String, PkgNode> kids;
    private List<PkgNode> kidList;

    PkgNode(PkgFs owner, String name, String path, boolean dir, long size, long mtime, long firstBlock,
            long[] blockList, long entryOffset, int entryId) {
        this.owner = owner;
        this.name = name;
        this.path = path;
        this.dir = dir;
        this.size = size;
        this.mtime = mtime;
        this.firstBlock = firstBlock;
        this.blockList = blockList;
        this.entryOffset = entryOffset;
        this.entryId = entryId;
        this.kids = dir ? new TreeMap<String, PkgNode>() : null;
    }

    static PkgNode newDir(PkgFs owner, String name, String path, long mtime) {
        return new PkgNode(owner, name, path, true, 0, mtime, -1, null, -1, 0);
    }

    /** The same data under another name (for param.base.sfo in an overlay). */
    PkgNode renamed(String newName, String newPath) {
        return new PkgNode(owner, newName, newPath, dir, size, mtime, firstBlock, blockList, entryOffset, entryId);
    }

    /** Builder use only (before the file system is published). */
    void put(PkgNode child) {
        kids.put(child.name, child);
        kidList = null;
    }

    PkgNode remove(String childName) {
        kidList = null;
        return kids.remove(childName);
    }

    Map<String, PkgNode> kidMap() {
        return kids;
    }

    public String name() {
        return name;
    }

    public String path() {
        return path;
    }

    public boolean isDirectory() {
        return dir;
    }

    /** File size in bytes (0 for folders). */
    public long size() {
        return dir ? 0 : size;
    }

    /** Modification time in seconds since 1970, 0 if unknown. */
    public long mtime() {
        return mtime;
    }

    /** True if the data comes from the PKG entry table (sce_sys files outside the PFS image). */
    public boolean isPkgEntry() {
        return entryOffset >= 0;
    }

    /** The children of a folder, sorted by name; empty for a file. */
    public List<PkgNode> children() {
        if (kids == null) return Collections.emptyList();
        List<PkgNode> l = kidList;
        if (l == null) {
            l = Collections.unmodifiableList(new ArrayList<>(kids.values()));
            kidList = l;
        }
        return l;
    }

    /** A direct child by name: exact match first, then ignoring case. Null if missing. */
    public PkgNode child(String childName) {
        if (kids == null) return null;
        final PkgNode n = kids.get(childName);
        if (n != null) return n;
        for (PkgNode k : kids.values()) {
            if (k.name.equalsIgnoreCase(childName)) return k;
        }
        return null;
    }

    /** Position of the data in its package (inner block or entry offset), to read files in disk order. */
    public long physicalOrder() {
        if (entryOffset >= 0) return entryOffset;
        return firstBlock >= 0 ? firstBlock : (blockList != null && blockList.length > 0 ? blockList[0] : -1);
    }

    @Override
    public String toString() {
        return (dir ? "dir " : "file ") + path + (dir ? "" : " (" + size + " bytes)");
    }
}
