/* The bundle reader on the host under ASan and UBSan, driven by test_lumibundle.py: one line per file,
 * `<file> open=<err> [<entry>=<err>|<sha256 decoded, after --digest> ...]`; `--api FILE` checks a known bundle's
 * lookups, signature and inflate order. A host without zlib reads deflate entries as `codec`. @req FMT-14 @req SEC-2 @req SEC-21 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "lumibundle.h"

/* sha256 and deflate from the host's libcrypto and zlib: lumilang/ports/host/lumibundle_host.c. */
static const lumibundle_ops_t *s_ops;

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

/* `digest`: an entry read prints the sha256 of its decoded bytes rather than `ok`. */
static void verdicts(const char *path, bool digest)
{
    size_t len = 0;
    uint8_t *bytes = slurp(path, &len);
    if (!bytes) { printf("%s unreadable\n", path); failures++; return; }
    lumibundle_t b;
    lumibundle_err_t err = lumibundle_open(&b, bytes, len, s_ops, NULL);
    printf("%s open=%s", path, lumibundle_err_name(err));
    for (int i = 0; err == LUMIBUNDLE_OK && i < (int) b.count; i++) {
        lumibundle_entry_t e;
        lumibundle_entry(&b, i, &e);
        uint8_t *out = malloc(e.raw_len ? e.raw_len : 1), sum[LUMIBUNDLE_DIGEST];
        lumibundle_err_t read = lumibundle_read(&b, i, out, e.raw_len, NULL);
        printf(" %.*s=", (int) e.name_len, e.name);
        if (read != LUMIBUNDLE_OK || !digest) {
            printf("%s", lumibundle_err_name(read));
        } else {
            s_ops->sha256(out, e.raw_len, sum);
            for (unsigned byte = 0; byte < LUMIBUNDLE_DIGEST; byte++) printf("%02x", sum[byte]);
        }
        free(out);
    }
    printf("\n");
    free(bytes);
}

static int s_inflates;

static long counted_inflate(void *destination, size_t destination_size, const void *source, size_t source_size, void *context)
{
    s_inflates++;
    return s_ops->inflate(destination, destination_size, source, source_size, context);
}

/* The known bundle's document read once with the bytes as they are, then with `change` applied and the trailer
 * written again (the index is trusted); answers the read's verdict, and how often the inflater ran, in `*inflates`. */
static lumibundle_err_t read_changed(uint8_t *bytes, size_t length, int doc, void (*change)(uint8_t *, const lumibundle_t *, int),
                                  int *inflates)
{
    lumibundle_ops_t counting = *s_ops;
    counting.inflate = counted_inflate;
    lumibundle_t bundle;
    if (lumibundle_open(&bundle, bytes, length, &counting, NULL) != LUMIBUNDLE_OK) return LUMIBUNDLE_ERR_ARG;
    change(bytes, &bundle, doc);
    s_ops->sha256(bytes, bundle.data_off, bytes + length - LUMIBUNDLE_DIGEST);
    lumibundle_err_t result = lumibundle_open(&bundle, bytes, length, &counting, NULL);
    lumibundle_entry_t entry;
    uint8_t *out = result == LUMIBUNDLE_OK && lumibundle_entry(&bundle, doc, &entry) ? malloc(entry.raw_len + 1) : NULL;
    s_inflates = 0;
    if (out) result = lumibundle_read(&bundle, doc, out, entry.raw_len, NULL);
    *inflates = s_inflates;
    free(out);
    return result;
}

static void unchanged(uint8_t *bytes, const lumibundle_t *bundle, int doc) { (void) bytes, (void) bundle, (void) doc; }

static void stored_byte(uint8_t *bytes, const lumibundle_t *bundle, int doc)
{
    lumibundle_entry_t entry;
    lumibundle_entry(bundle, doc, &entry);
    bytes[entry.stored - bytes + entry.stored_len / 2] ^= 0x10;
}

static void decoded_length(uint8_t *bytes, int doc, int by)
{
    uint8_t *raw = bytes + LUMIBUNDLE_HEADER + (size_t) doc * LUMIBUNDLE_ENTRY + 16;
    uint32_t value = (uint32_t) (raw[0] | raw[1] << 8 | raw[2] << 16 | (uint32_t) raw[3] << 24) + (uint32_t) by;
    for (unsigned byte = 0; byte < 4; byte++) raw[byte] = (uint8_t) (value >> (8 * byte));
}

static void length_short(uint8_t *bytes, const lumibundle_t *bundle, int doc) { (void) bundle, decoded_length(bytes, doc, -1); }
static void length_long(uint8_t *bytes, const lumibundle_t *bundle, int doc) { (void) bundle, decoded_length(bytes, doc, 1); }

/* A stored byte changed is refused before the inflater sees it; a decoded length either side, after it ran. */
static void inflate_order(const char *path, int doc)
{
    static void (*const changes[])(uint8_t *, const lumibundle_t *, int) = { unchanged, stored_byte, length_short, length_long };
    static const lumibundle_err_t want[] = { LUMIBUNDLE_OK, LUMIBUNDLE_ERR_CORRUPT, LUMIBUNDLE_ERR_CORRUPT, LUMIBUNDLE_ERR_CORRUPT };
    static const int want_inflates[] = { 1, 0, 1, 1 };
    for (unsigned change = 0; change < sizeof changes / sizeof changes[0]; change++) {
        size_t length = 0;
        uint8_t *bytes = slurp(path, &length);
        int inflates = -1;
        lumibundle_err_t got = bytes ? read_changed(bytes, length, doc, changes[change], &inflates) : LUMIBUNDLE_ERR_ARG;
        if (got != want[change] || inflates != want_inflates[change]) {
            printf("FAIL inflate order, change %u: %s after %d inflate(s), want %s after %d\n", change,
                   lumibundle_err_name(got), inflates, lumibundle_err_name(want[change]), want_inflates[change]);
            failures++;
        }
        free(bytes);
    }
}

/* The known bundle test_lumibundle.py writes: a document, a state, one picture stored raw, signed with algorithm 7. */
static void api(const char *path, const char *sha_src)
{
    size_t len = 0;
    uint8_t *bytes = slurp(path, &len);
    lumibundle_t b;
    CHECK(bytes && lumibundle_open(&b, bytes, len, s_ops, NULL) == LUMIBUNDLE_OK);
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
    CHECK(lumibundle_open(&c, bytes, len, s_ops, &tight) == LUMIBUNDLE_ERR_LIMIT);
    tight = (lumibundle_limits_t) { .max_bytes = (uint32_t) len - 1 };
    CHECK(lumibundle_open(&c, bytes, len, s_ops, &tight) == LUMIBUNDLE_ERR_LIMIT);
    tight = (lumibundle_limits_t) { .max_entries = 1 };
    CHECK(lumibundle_open(&c, bytes, len, s_ops, &tight) == LUMIBUNDLE_ERR_LIMIT);
    CHECK(lumibundle_open(&c, bytes, len, NULL, NULL) == LUMIBUNDLE_ERR_ARG);
    CHECK(lumibundle_entry(&b, doc, &e) && e.codec == LUMIBUNDLE_CODEC_DEFLATE);
    free(bytes);
    if (s_ops->inflate) inflate_order(path, doc);
}

int main(int argc, char **argv)
{
    s_ops = lumibundle_port_ops();
    if (!s_ops) { printf("FAIL no libcrypto on this host: the reader needs a sha256\n"); return 1; }
    printf("zlib %s\n", s_ops->inflate ? "yes" : "no");
    bool digest = false;
    for (int argument = 1; argument < argc; argument++) {
        if (!strcmp(argv[argument], "--api") && argument + 2 < argc) {
            api(argv[argument + 1], argv[argument + 2]);
            argument += 2;
        } else if (!strcmp(argv[argument], "--digest")) {
            digest = true;
        } else {
            verdicts(argv[argument], digest);
        }
    }
    printf("%d failure(s)\n", failures);
    return failures != 0;
}
