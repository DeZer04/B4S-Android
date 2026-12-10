// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.util.Locale;

/**
 * B4S, 2026-12-10 (agent I18N, docs/research/i18n-2026-12-10.md): the texts this package shows the player (why a package
 * is refused, a DLC import's report, a preparation's steps), by their string resource names. The app hands its resources in
 * (Lang: Bahasa Indonesia or English). The package stays plain Java for the PC harness (tools/app/pkgtest): there no source
 * is set and the Indonesian text written next to each name is used, the same text as res/values/strings.xml
 * (tools/app/check_strings.py compares the two).
 *
 * <p>Values go in as format args (%1$s, %2$.1f ...), formatted with Locale.ROOT; a text without args is used as it is.
 */
public final class PkgText {
    /** A string resource by name, null when there is none. */
    public interface Source {
        String get(String key);
    }

    private static volatile Source source;

    private PkgText() {}

    public static void use(Source s) {
        source = s;
    }

    /** The text named `key` in the app's language, else `indonesian` (the PC); `args` formatted into it. */
    public static String t(String key, String indonesian, Object... args) {
        String text = null;
        final Source s = source;
        if (s != null) {
            try {
                text = s.get(key);
            } catch (RuntimeException ignored) {
                // the Indonesian text below
            }
        }
        if (text == null) text = indonesian;
        return args.length == 0 ? text : String.format(Locale.ROOT, text, args);
    }
}
