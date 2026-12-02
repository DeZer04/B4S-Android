// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.IOException;

/** A PKG could not be read, checked or installed. {@link #kind} says why, for the UI. */
public final class PkgException extends IOException {
    public enum Kind {
        /** Not a PS4 package (wrong magic, truncated header). */
        NOT_PKG,
        /** A PS4 package, but not fake-signed (retail/debug keys): the published fPKG keys do not open it. */
        NOT_FAKE,
        /** Something this reader does not implement (fragmented files, other block sizes, ...). */
        UNSUPPORTED,
        /** Inconsistent data: a damaged or truncated download. */
        CORRUPT,
        /** A different game than expected. */
        WRONG_TITLE,
        /** A base game was expected and an update was given, or the other way round. */
        WRONG_TYPE,
        /** Not enough free space at the destination. */
        DISK_FULL,
        /** The cancel flag was set. */
        CANCELLED,
        /** A plain I/O error (permission, removed SD card, ...). */
        IO
    }

    private static final long serialVersionUID = 1L;

    public final Kind kind;

    public PkgException(Kind kind, String message) {
        super(message);
        this.kind = kind;
    }

    public PkgException(Kind kind, String message, Throwable cause) {
        super(message, cause);
        this.kind = kind;
    }
}
