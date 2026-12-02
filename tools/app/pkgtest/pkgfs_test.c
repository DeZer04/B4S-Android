/* B4S-Android (GPL-2.0-or-later): a Linux PC test of runtime/b4s/pkgfs.c (the native .pkg reader).
 *
 *   cc -O2 -Wall -Wextra -I runtime/b4s tools/app/pkgtest/pkgfs_test.c -lz -lpthread -o pkgfs_test
 *   ./pkgfs_test <dir>     (dir: from `PkgTest synthetic <dir>`: base.pkg, update.pkg, game.idx, expected.txt)
 *
 * Checks the portable AES against FIPS-197 and IEEE 1619 vectors, opens the index (with its CRC checks),
 * reads every file whole and in odd pieces, compares the CRC-32s with expected.txt (the Java generator's),
 * tries case-insensitive and untidy guest paths, and reads from 8 threads at once. No game data: the
 * packages are made up (tools/app/pkgtest/io/github/dezer04/b4s/pkg/IndexCheck.java). Exit 0 = pass. */
#include "pkgfs.c"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); ++failures; } } while (0)

static int hex_eq(const uint8_t *d, const char *hex, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1 || v != d[i]) return 0;
    }
    return 1;
}

static void vectors(void) {
    aes_tables();
    /* FIPS-197 appendix C.1 */
    uint8_t key[16], s[16], pt[16], ek[176];
    for (int i = 0; i < 16; ++i) key[i] = (uint8_t)i, pt[i] = (uint8_t)(i << 4 | i);
    aes_expand(key, ek);
    memcpy(s, pt, 16);
    sw_encrypt(ek, s);
    CHECK(hex_eq(s, "69c4e0d86a7b0430d8cdb78070b4c55a", 16), "FIPS-197 C.1 encryption");
    sw_decrypt(ek, s);
    CHECK(!memcmp(s, pt, 16), "FIPS-197 C.1 decryption");
    /* IEEE 1619 XTS-AES-128 vector 1: keys 0, data unit 0, 32 zero bytes. */
    uint8_t ct[32], zero[16] = {0}, tek[176], dek[176], t[16] = {0};
    const char *want = "917cf69ebd68b2ec9b9fe9a3eadda692cd43d2f59598ed858c02c2652fbf922e";
    for (int i = 0; i < 32; ++i) sscanf(want + 2 * i, "%2hhx", &ct[i]);
    aes_expand(zero, tek);
    aes_expand(zero, dek);
    sw_encrypt(tek, t);
    uint64_t lo = le64(t), hi = le64(t + 8);
    for (int u = 0; u < 32; u += 16) {
        uint8_t tw[16];
        memcpy(tw, &lo, 8);
        memcpy(tw + 8, &hi, 8);
        for (int k = 0; k < 16; ++k) ct[u + k] ^= tw[k];
        sw_decrypt(dek, ct + u);
        for (int k = 0; k < 16; ++k) ct[u + k] ^= tw[k];
        tweak_next(&lo, &hi);
    }
    uint8_t zeros[32] = {0};
    CHECK(!memcmp(ct, zeros, 32), "IEEE 1619 vector 1 decryption");
    uint8_t dk[176];
    aes_dec_schedule(ek, dk);
    CHECK(!memcmp(dk, ek + 160, 16) && !memcmp(dk + 160, ek, 16), "inverse schedule ends");
    printf("vectors: %s\n", failures ? "FAILED" : "AES and XTS OK");
}

typedef struct { char path[512]; uint32_t crc; uint64_t size; } Want;
static Want wants[256];
static int want_count;

static uint32_t crc_of(const B4sPkgNode *n, size_t chunk) {
    uint8_t *buf = malloc(chunk);
    uLong crc = crc32(0, Z_NULL, 0);
    for (uint64_t at = 0; at < b4s_pkgfs_size(n);) {
        const int64_t k = b4s_pkgfs_read(n, buf, chunk, at);
        if (k <= 0) {
            printf("FAIL: read %lld at %llu\n", (long long)k, (unsigned long long)at);
            ++failures;
            break;
        }
        crc = crc32(crc, buf, (uInt)k);
        at += (uint64_t)k;
    }
    free(buf);
    return (uint32_t)crc;
}

static void walk(const B4sPkgNode *d, int *files) {
    for (const B4sPkgNode *c = b4s_pkgfs_first_child(d); c; c = b4s_pkgfs_next_sibling(c)) {
        if (b4s_pkgfs_is_dir(c)) {
            walk(c, files);
            continue;
        }
        ++*files;
        const char *path = c->path;
        int found = 0;
        for (int i = 0; i < want_count; ++i) {
            if (strlen(wants[i].path) != c->path_len || memcmp(wants[i].path, path, c->path_len)) continue;
            found = 1;
            const size_t chunks[] = {1 << 20, 65536, 4096, 777, 100003};
            for (size_t k = 0; k < sizeof chunks / sizeof *chunks; ++k) {
                const uint32_t crc = crc_of(c, chunks[k]);
                CHECK(crc == wants[i].crc, "%.*s: crc %08x with %zu-byte reads, expected %08x", (int)c->path_len, path, crc,
                      chunks[k], wants[i].crc);
            }
            CHECK(b4s_pkgfs_size(c) == wants[i].size, "%.*s: size", (int)c->path_len, path);
            uint8_t tail[16];
            CHECK(b4s_pkgfs_read(c, tail, 16, b4s_pkgfs_size(c)) == 0, "%.*s: read at the end", (int)c->path_len, path);
        }
        CHECK(found, "%.*s: not in expected.txt", (int)c->path_len, path);
    }
}

static void *reader_thread(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    for (int round = 0; round < 200; ++round) {
        seed = seed * 1103515245u + 12345u;
        const Want *w = &wants[(seed >> 8) % (unsigned)want_count];
        const B4sPkgNode *n = b4s_pkgfs_lookup(w->path);
        if (!n) {
            __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
            continue;
        }
        const uint32_t crc = crc_of(n, 1000 + (seed >> 12) % 70000);
        if (crc != w->crc) {
            printf("FAIL: thread read of %s\n", w->path);
            __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) {
        printf("usage: %s <dir>\n", argv[0]);
        return 2;
    }
    vectors();
    char path[4200], sources[8400], line[700];
    snprintf(path, sizeof path, "%s/expected.txt", argv[1]);
    FILE *f = fopen(path, "r");
    if (!f) {
        printf("no %s\n", path);
        return 2;
    }
    while (want_count < 256 && fgets(line, sizeof line, f)) {
        Want *w = &wants[want_count];
        unsigned long long size;
        if (sscanf(line, "%8x %llu %511s", &w->crc, &size, w->path) == 3) {
            w->size = size;
            ++want_count;
        }
    }
    fclose(f);
    char dir[4096]; /* realpath writes up to PATH_MAX */
    if (!realpath(argv[1], dir)) return 2;
    snprintf(sources, sizeof sources, "%s/base.pkg,%s/update.pkg", dir, dir);
    snprintf(path, sizeof path, "%s/game.idx", dir);
    CHECK(b4s_pkgfs_init(path, sources) == 0, "init");
    if (!b4s_pkgfs_active()) return 1;
    int files = 0;
    walk(b4s_pkgfs_lookup(""), &files);
    CHECK(files == want_count, "%d files in the index, %d expected", files, want_count);
    /* lookups */
    const B4sPkgNode *a = b4s_pkgfs_lookup("nativePS4/rom/a.arc");
    CHECK(a && b4s_pkgfs_lookup_guest("/app0//nativePS4/./rom/a.arc/") == a, "untidy guest path");
    CHECK(b4s_pkgfs_lookup("NATIVEps4/ROM/b.arc") == b4s_pkgfs_lookup("nativePS4/rom/B.ARC"), "case-insensitive lookup");
    CHECK(b4s_pkgfs_lookup_guest("/hostapp/eboot.bin") == b4s_pkgfs_lookup("eboot.bin"), "/hostapp");
    CHECK(!b4s_pkgfs_lookup("nativePS4/rom/none.arc") && !b4s_pkgfs_lookup_guest("/savedata0/x"), "missing paths");
    CHECK(b4s_pkgfs_is_dir(b4s_pkgfs_lookup_guest("/app0")) && b4s_pkgfs_is_dir(b4s_pkgfs_lookup("nativePS4/rom")), "folders");
    size_t n;
    const char *name = b4s_pkgfs_name(b4s_pkgfs_first_child(b4s_pkgfs_lookup("nativePS4/rom")), &n);
    CHECK(n == 5 && !memcmp(name, "B.ARC", 5), "first entry of nativePS4/rom: %.*s", (int)n, name);
    /* threads */
    pthread_t t[8];
    for (int i = 0; i < 8; ++i) pthread_create(&t[i], NULL, reader_thread, (void *)(uintptr_t)(i + 1));
    for (int i = 0; i < 8; ++i) pthread_join(t[i], NULL);
    b4s_pkgfs_report();
    printf("%s: %d files, %d failures\n", failures ? "FAIL" : "PASS", files, failures);
    return failures ? 1 : 0;
}
