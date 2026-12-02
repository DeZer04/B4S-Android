/*
 * B4S-Android (GPL-2.0-or-later): the boot folder (/sdcard/B4S/boot) without a PC.
 */
package io.github.dezer04.b4s.boot;

import android.content.Context;
import android.content.res.AssetManager;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * What the runtime reads from the boot folder, and where each file comes from:
 * <pre>
 *   boot-linked.bin    made on the phone from the player's game folder (BootLinker.build; game-derived,
 *                      never in the APK); checked against BootLinker.EXPECTED_SHA256
 *   import_names.txt   bundled (assets/boot): "NID library symbol" for the imports the runtime names
 *                      (PS4 SDK function names and their NID hashes; no game code)
 *   content-nodlc.bin  bundled: the content profile without add-ons (BBCONT02, ours)
 *   patches-*.bin      bundled: the resolution/shadow patches (G3PATCH2, our replacement bytes only)
 * </pre>
 * See docs/research/boot-on-device.md.
 */
public final class BootFiles {
    /** The APK's asset folder with the bundled files. */
    public static final String ASSET_DIR = "boot";

    private BootFiles() {
    }

    /**
     * Copies the APK's bundled boot files (assets/boot/*) into {@code bootDir}, created when needed. A file
     * already there with the same size and SHA-256 is left alone; any other file of the same name is replaced
     * (also one pushed by hand, e.g. a test patch). Returns the names written. Small (~30 KB); still, run it
     * off the main thread (/sdcard I/O).
     */
    public static List<String> installBundled(Context context, File bootDir) throws IOException {
        final AssetManager assets = context.getAssets();
        final String[] names = assets.list(ASSET_DIR);
        final List<String> written = new ArrayList<>();
        if (names == null || names.length == 0) return written;
        Arrays.sort(names);
        if (!bootDir.isDirectory() && !bootDir.mkdirs()) throw new IOException("cannot create " + bootDir);
        for (String name : names) {
            final byte[] data;
            try (InputStream in = assets.open(ASSET_DIR + "/" + name)) {
                data = readAll(in);
            }
            final File out = new File(bootDir, name);
            if (out.isFile() && out.length() == data.length
                    && BootLinker.sha256(out).equals(BootLinker.hex(BootLinker.sha256().digest(data)))) {
                continue;
            }
            final File tmp = new File(bootDir, name + ".tmp");
            try (FileOutputStream o = new FileOutputStream(tmp)) {
                o.write(data);
                o.getFD().sync();
            }
            Files.move(tmp.toPath(), out.toPath(), StandardCopyOption.REPLACE_EXISTING);
            written.add(name);
        }
        return written;
    }

    /** What the game folder and the boot folder have, and what is missing ({@link BootStatus#describe()}). */
    public static BootStatus status(File gameDir, File bootDir) {
        return BootStatus.check(gameDir, bootDir);
    }

    /** {@link BootLinker#build} into bootDir/boot-linked.bin. */
    public static BootLinker.Result generate(File gameDir, File bootDir, BootLinker.Progress progress) throws BootException {
        return BootLinker.build(gameDir, new File(bootDir, BootLinker.OUTPUT_NAME), progress);
    }

    private static byte[] readAll(InputStream in) throws IOException {
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        final byte[] buf = new byte[1 << 16];
        int n;
        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        return out.toByteArray();
    }
}
