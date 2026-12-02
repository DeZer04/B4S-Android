// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

/**
 * Progress of a long operation. Called from worker threads (post to the UI thread yourself), at most
 * a few times per second, and once at the end with {@code done == total}.
 */
public interface PkgProgress {
    /**
     * @param done        bytes written so far
     * @param total       bytes to write in all
     * @param currentFile path (inside the game folder) of a file being written, may be null
     */
    void onProgress(long done, long total, String currentFile);
}
