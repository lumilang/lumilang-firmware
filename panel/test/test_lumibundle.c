/* The bundle reader on the host, under ASan and UBSan (test_lumibundle.py builds and drives it). For each file named it
 * prints one line, `<file> open=<err> [<entry>=<err> ...]`, which the driver holds to tools/lumilangpack/lumibundle.py's
 * verdict on the same bytes; `--api FILE` also checks find, find_sha, view and the signature on a known bundle.
 * zlib is opened at run time, so a host without it reports deflate entries as `codec` and the driver says so.
 * @req FMT-14 @req SEC-2 @req SEC-21 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "lumibundle.h"

/* sha256 and deflate from the host's own libcrypto and zlib, opened at run time: no headers needed, as in CI. */
typedef unsigned char *(*sha256_fn)(const unsigned char *, size_t, unsigned char *);
static sha256_fn s_sha256;
static void sha256(const void *data, size_t len, uint8_t out[32]) { s_sha256(data, len, out); }

typedef int (*uncompress_fn)(unsigned char *, unsigned long *, const unsigned char *, unsigned long);
static uncompress_fn s_uncompress;
static long inflate_z(void *dst, size_t dst_len, const void *src, size_t src_len, void *ctx)
{
    (void) ctx;
    unsigned long n = dst_len;
    return s_uncompress(dst, &n, src, src_len) == 0 ? (long) n : -1;
}

static lumibundle_ops_t s_ops = { sha256, NULL, NULL };

/* The file in a block of exactly its size, so ASan sees one byte past it. */
static uint8_t *slurp(const char *path, size_t *len)
{
    struct stat st;
    FILE *f = stat(path, &st) == 0 ? fopen(path, "rb") : NULL;
    uint8_t *p = f ? malloc(st.st_size > 0 ? (size_t) st.st_size : 1) : NULL;
    *len = p && fread(p, 1, (size_t) st.st_size, f) == (size_t) st.st_size ? (size_t) st.st_size : 0;
    if (f) fclose(f);
    return p;
}

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void verdicts(const char *path)
{
    size_t len = 0;
    uint8_t *bytes = slurp(path, &len);
    if (!bytes) { printf("%s unreadable\n", path); failures++; return; }
    lumibundle_t b;
    lumibundle_err_t err = lumibundle_open(&b, bytes, len, &s_ops, NULL);
    printf("%s open=%s", path, lumibundle_err_name(err));
    for (int i = 0; err == LUMIBUNDLE_OK && i < (int) b.count; i++) {
        lumibundle_entry_t e;
        lumibundle_entry(&b, i, &e);
        void *out = malloc(e.raw_len ? e.raw_len : 1);
        printf(" %.*s=%s", (int) e.name_len, e.name, lumibundle_err_name(lumibundle_read(&b, i, out, e.raw_len, NULL)));
        free(out);
    }
    printf("\n");
    free(bytes);
}

/* The known bundle test_lumibundle.py writes: a document, a state, one picture stored raw, signed with algorithm 7. */
static void api(const char *path, const char *sha_src)
{
    size_t len = 0;
    uint8_t *bytes = slurp(path, &len);
    lumibundle_t b;
    CHECK(bytes && lumibundle_open(&b, bytes, len, &s_ops, NULL) == LUMIBUNDLE_OK);
    if (failures) { free(bytes); return; }
    int doc = lumibundle_find(&b, "main.lumi.json", 15);
    CHECK(doc >= 0);
    CHECK(lumibundle_find(&b, "main.lumilang.jso", 14) < 0);
    CHECK(lumibundle_find(&b, "main.lumi.json!", 16) < 0);
    CHECK(lumibundle_find(&b, "", 0) < 0);
    CHECK(lumibundle_find(&b, "zzz", 3) < 0 && lumibundle_find(&b, "A", 1) < 0);
    int img = lumibundle_find_sha(&b, sha_src, strlen(sha_src));
    CHECK(img >= 0);
    CHECK(lumibundle_find_sha(&b, sha_src, strlen(sha_src) - 1) < 0);
    size_t n = 0;
    const uint8_t *px = lumibundle_view(&b, img, &n);
    CHECK(px && n > 12 && px[0] == 0x19 && ((uintptr_t) (px - bytes)) % 4 == 0);   /* an LVGL header, aligned in place */
    lumibundle_entry_t e;
    CHECK(lumibundle_entry(&b, doc, &e) && e.role == LUMIBUNDLE_ROLE_DOCUMENT);
    char small[4];
    CHECK(lumibundle_read(&b, doc, small, sizeof small, NULL) == LUMIBUNDLE_ERR_SPACE);
    CHECK(!lumibundle_entry(&b, -1, &e) && !lumibundle_entry(&b, (int) b.count, &e));
    uint16_t algorithm = 0;
    const uint8_t *signature = NULL;
    size_t signature_len = 0;
    CHECK(lumibundle_signature(&b, &algorithm, &signature, &signature_len) && algorithm == 7 && signature_len == 64 && signature[0] == 0xA5);
    lumibundle_limits_t tight = { .max_raw = 16 };
    lumibundle_t c;
    CHECK(lumibundle_open(&c, bytes, len, &s_ops, &tight) == LUMIBUNDLE_ERR_LIMIT);
    tight = (lumibundle_limits_t) { .max_bytes = (uint32_t) len - 1 };
    CHECK(lumibundle_open(&c, bytes, len, &s_ops, &tight) == LUMIBUNDLE_ERR_LIMIT);
    tight = (lumibundle_limits_t) { .max_entries = 1 };
    CHECK(lumibundle_open(&c, bytes, len, &s_ops, &tight) == LUMIBUNDLE_ERR_LIMIT);
    CHECK(lumibundle_open(&c, bytes, len, NULL, NULL) == LUMIBUNDLE_ERR_ARG);
    free(bytes);
}

int main(int argc, char **argv)
{
    void *crypto = dlopen("libcrypto.so.3", RTLD_NOW);
    if (!crypto) crypto = dlopen("libcrypto.so.1.1", RTLD_NOW);
    s_sha256 = crypto ? (sha256_fn) dlsym(crypto, "SHA256") : NULL;
    if (!s_sha256) { printf("FAIL no libcrypto on this host: the reader needs a sha256\n"); return 1; }
    void *z = dlopen("libz.so.1", RTLD_NOW);
    s_uncompress = z ? (uncompress_fn) dlsym(z, "uncompress") : NULL;
    if (s_uncompress) s_ops.inflate = inflate_z;
    printf("zlib %s\n", s_uncompress ? "yes" : "no");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--api") && i + 2 < argc) {
            api(argv[i + 1], argv[i + 2]);
            i += 2;
        } else {
            verdicts(argv[i]);
        }
    }
    printf("%d failure(s)\n", failures);
    return failures != 0;
}
