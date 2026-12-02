/*
 * B4S-Android (GPL-2.0-or-later): runs the app's boot file generator (app/.../b4s/boot) on the PC, for
 * tools/app/boottest/boottest.sh. In the generator's package so it can also write the intermediate boot.bin.
 *
 *   BootTest build <game dir> <out boot-linked.bin> [repeat]   BootLinker.build (repeat: timing runs)
 *   BootTest bootbin <game dir> <out boot.bin>                 prepare.py's BBPROBE2, for comparison
 *   BootTest status <game dir> <boot dir>                      BootStatus.describe()
 *   BootTest expect-error <kind> <game dir> <out file>         build must fail with that BootException.Kind
 */
package io.github.dezer04.b4s.boot;

import java.io.File;
import java.io.FileOutputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.nio.file.Files;

public final class BootTest {
    public static void main(String[] args) throws Exception {
        switch (args.length > 0 ? args[0] : "") {
            case "build": {
                final int repeat = args.length > 3 ? Integer.parseInt(args[3]) : 1;
                BootLinker.Result r = null;
                for (int i = 0; i < repeat; ++i) {
                    r = BootLinker.build(new File(args[1]), new File(args[2]), i > 0 ? null : (step, percent) ->
                            System.out.printf("  [%3d%%] %s%n", percent, step));
                    System.out.printf("run %d: %d ms (%s)%n", i + 1, r.millis, r.timings);
                }
                System.out.printf("%s: %d bytes, sha256 %s, %s%n", r.file, r.size, r.sha256,
                        r.verified ? "VERIFIED (CUSA01159 v1.02)" : "NOT the known v1.02 file");
                System.out.printf("param.sfo %s %s; %d imports, %d native bindings, %d left to the runtime%n",
                        r.titleId, r.appVersion, r.imports, r.bindings, r.unresolvedImports.size());
                for (String n : r.notes) System.out.println("note: " + n);
                try (PrintWriter w = new PrintWriter(new File(args[2] + ".unresolved.txt"), "UTF-8")) {
                    for (String n : r.unresolvedImports) w.println(n);
                }
                break;
            }
            case "bootbin": {
                final DynModule main = DynModule.parse(SelfFile.parse("eboot.bin",
                        Files.readAllBytes(new File(args[1], "eboot.bin").toPath())));
                final Prepare p = Prepare.run(main, Prepare.imageSize(main.file));
                try (OutputStream o = new FileOutputStream(args[2])) {
                    p.writeBootBin(o);
                }
                System.out.printf("boot.bin: image %#x, entry %#x, %d segments, %d relocations, %d imports%n",
                        p.size, p.entry, p.segments.size(), p.relocs.size() / 4, p.names.size());
                break;
            }
            case "status":
                System.out.println(BootStatus.check(new File(args[1]), new File(args[2])).describe());
                break;
            case "expect-error": {
                final BootException.Kind kind = BootException.Kind.valueOf(args[1]);
                try {
                    BootLinker.build(new File(args[2]), new File(args[3]), null);
                    System.out.println("FAIL: no error, expected " + kind);
                    System.exit(1);
                } catch (BootException e) {
                    System.out.printf("%s %s: %s%n", e.kind == kind ? "ok  " : "FAIL", e.kind, e.getMessage());
                    if (e.kind != kind) System.exit(1);
                }
                System.out.println("     status: " + BootStatus.check(new File(args[2]), new File(args[3]).getParentFile())
                        .describe().replace("\n", "\n             "));
                break;
            }
            default:
                System.err.println("usage: BootTest build|bootbin|status|expect-error ...");
                System.exit(2);
        }
    }

    private BootTest() {
    }
}
