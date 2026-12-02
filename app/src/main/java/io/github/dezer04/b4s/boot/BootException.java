/*
 * B4S-Android (GPL-2.0-or-later): why the boot file could not be made, with a message for the player.
 */
package io.github.dezer04.b4s.boot;

/** A boot file could not be made from the game folder; {@link #getMessage()} says why, for the player. */
public final class BootException extends Exception {
    private static final long serialVersionUID = 1L;

    public enum Kind {
        /** eboot.bin, a module in sce_module or the game folder itself is not there. */
        MISSING_FILE,
        /** param.sfo names another game than CUSA01159. */
        WRONG_GAME,
        /** param.sfo says another version than 01.02 (the update is not merged). */
        WRONG_VERSION,
        /** A retail (encrypted) eboot or module: the player needs a decrypted (fake-signed) dump. */
        ENCRYPTED,
        /** The files are not what the generator understands (damaged, or another build). */
        MALFORMED,
        /** Reading the game or writing the boot file failed. */
        IO,
        /** Not enough memory (the generator holds ~80 MB at its peak). */
        OUT_OF_MEMORY,
    }

    public final Kind kind;

    public BootException(Kind kind, String message) {
        super(message);
        this.kind = kind;
    }

    public BootException(Kind kind, String message, Throwable cause) {
        super(message, cause);
        this.kind = kind;
    }

    static BootException malformed(String message) {
        return new BootException(Kind.MALFORMED, message);
    }
}
