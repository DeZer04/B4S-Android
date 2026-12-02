// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.util.Locale;

/**
 * Names of the PKG table entries (the files outside the PFS image). The ids are the ones documented on
 * psdevwiki ("PKG files") and listed in shadPS4 src/core/file_format/pkg_type.cpp; the numbered
 * families are generated here instead of tabulated.
 */
final class PkgEntryNames {
    private PkgEntryNames() {}

    static final int DIGESTS = 0x0001;
    static final int ENTRY_KEYS = 0x0010;
    static final int IMAGE_KEY = 0x0020;
    static final int GENERAL_DIGESTS = 0x0080;
    static final int METAS = 0x0100;
    static final int ENTRY_NAMES = 0x0200;
    static final int PARAM_SFO = 0x1000;

    /** The file name (relative to sce_sys) of an entry id, or null for an unknown id. */
    static String name(int id) {
        switch (id) {
            case 0x0001: return "digests";
            case 0x0010: return "entry_keys";
            case 0x0020: return "image_key";
            case 0x0080: return "general_digests";
            case 0x0100: return "metas";
            case 0x0200: return "entry_names";
            case 0x0400: return "license.dat";
            case 0x0401: return "license.info";
            case 0x0402: return "nptitle.dat";
            case 0x0403: return "npbind.dat";
            case 0x0404: return "selfinfo.dat";
            case 0x0406: return "imageinfo.dat";
            case 0x0407: return "target-deltainfo.dat";
            case 0x0408: return "origin-deltainfo.dat";
            case 0x0409: return "psreserved.dat";
            case 0x1000: return "param.sfo";
            case 0x1001: return "playgo-chunk.dat";
            case 0x1002: return "playgo-chunk.sha";
            case 0x1003: return "playgo-manifest.xml";
            case 0x1004: return "pronunciation.xml";
            case 0x1005: return "pronunciation.sig";
            case 0x1006: return "pic1.png";
            case 0x1007: return "pubtoolinfo.dat";
            case 0x1008: return "app/playgo-chunk.dat";
            case 0x1009: return "app/playgo-chunk.sha";
            case 0x100A: return "app/playgo-manifest.xml";
            case 0x100B: return "shareparam.json";
            case 0x100C: return "shareoverlayimage.png";
            case 0x100D: return "save_data.png";
            case 0x100E: return "shareprivacyguardimage.png";
            case 0x1200: return "icon0.png";
            case 0x1220: return "pic0.png";
            case 0x1240: return "snd0.at9";
            case 0x1260: return "changeinfo/changeinfo.xml";
            case 0x1280: return "icon0.dds";
            case 0x12A0: return "pic0.dds";
            case 0x12C0: return "pic1.dds";
            default: break;
        }
        if (id >= 0x1201 && id <= 0x121F) return String.format(Locale.ROOT, "icon0_%02d.png", id - 0x1201);
        if (id >= 0x1241 && id <= 0x125F) return String.format(Locale.ROOT, "pic1_%02d.png", id - 0x1241);
        if (id >= 0x1261 && id <= 0x127F) return String.format(Locale.ROOT, "changeinfo/changeinfo_%02d.xml", id - 0x1261);
        if (id >= 0x1281 && id <= 0x129F) return String.format(Locale.ROOT, "icon0_%02d.dds", id - 0x1281);
        if (id >= 0x12C1 && id <= 0x12DF) return String.format(Locale.ROOT, "pic1_%02d.dds", id - 0x12C1);
        if (id >= 0x1400 && id <= 0x1463) return String.format(Locale.ROOT, "trophy/trophy%02d.trp", id - 0x1400);
        if (id >= 0x1600 && id <= 0x1609) return String.format(Locale.ROOT, "keymap_rp/%03d.png", id - 0x1600 + 1);
        if (id >= 0x1610 && id <= 0x17F9 && (id & 0xF) <= 9) {
            return String.format(Locale.ROOT, "keymap_rp/%02d/%03d.png", (id - 0x1610) >> 4, (id & 0xF) + 1);
        }
        return null;
    }

    /**
     * Whether an entry is a user-visible sce_sys file (as an extracted game folder has them): the
     * 0x1000+ range minus the signature/tool files. The 0x0xxx entries are keys, digests and licences.
     */
    static boolean isPublic(int id) {
        if (id < 0x1000) return false;
        switch (id) {
            case 0x1002: // playgo-chunk.sha
            case 0x1005: // pronunciation.sig
            case 0x1007: // pubtoolinfo.dat
            case 0x1008: // app/playgo-chunk.dat
            case 0x1009: // app/playgo-chunk.sha
            case 0x100A: // app/playgo-manifest.xml
                return false;
            default:
                return name(id) != null;
        }
    }
}
