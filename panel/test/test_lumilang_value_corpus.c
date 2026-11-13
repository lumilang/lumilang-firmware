/*
 * The value corpus (lumilang/value_corpus.json, FMT-29 V5.1): each case's value read against the corpus state, as a
 * label shows it or as a number, refused, plain or with a key absent. lumilang-tools' checker reads the same file.
 * @req FMT-29
 *
 *     python3 panel/test/test_lumilang_value_corpus.py
 */
#include <math.h>
#include <stdlib.h>

#include "lumilang_records_rig.h"
#include "lumilang_debug.h"
#include "luminode.h"

static char got[512];
static luminode_doc_t *s_corpus;
static uint16_t s_state;
static char s_texts[32][64];
static unsigned s_n_texts;

static uint16_t named(uint16_t obj, const char *name, unsigned len) { return luminode_find_name(s_corpus, obj, "", 0, name, len); }

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *) a, *(char *const *) b); }

/* `lines`, one name a line, sorted and each once, joined by spaces in `out`. */
static void sorted_once(char *lines, char *out, size_t cap)
{
    char *name[64];
    unsigned n = 0;
    for (char *t = strtok(lines, "\n"); t && n < 64; t = strtok(NULL, "\n")) name[n++] = t;
    qsort(name, n, sizeof *name, by_text);
    size_t at = 0;
    out[0] = '\0';
    for (unsigned k = 0; k < n; k++)
        if (!k || strcmp(name[k], name[k - 1])) at += (size_t) snprintf(out + at, at < cap ? cap - at : 0, "%s%s", at ? " " : "", name[k]);
}

/* The case's `keys` as written, joined by spaces, and its `refused` ("" for false). */
static void case_keys(uint16_t c, char *keys, size_t cap, char *refused, size_t rcap)
{
    size_t at = 0;
    keys[0] = refused[0] = '\0';
    for (uint16_t k = luminode_first(s_corpus, named(c, "keys", 4)); k; k = luminode_next(s_corpus, k)) {
        char name[80];
        luminode_str_copy(s_corpus, k, name, sizeof name);
        at += (size_t) snprintf(keys + at, at < cap ? cap - at : 0, "%s%s", at ? " " : "", name);
    }
    uint16_t r = named(c, "refused", 7);
    if (r && luminode_type(s_corpus, r) == LUMIN_STRING) luminode_str_copy(s_corpus, r, refused, rcap);
}

static double number_at(uint16_t h)
{
    char text[40];
    unsigned len = 0;
    if (!h) return 0;
    if (luminode_type(s_corpus, h) == LUMIN_INT) return luminode_int(s_corpus, h);
    const char *p = luminode_span(s_corpus, h, &len);
    snprintf(text, sizeof text, "%.*s", (int) len, p ? p : "0");
    return strtod(text, NULL);
}

static bool corpus_key(const char *key, unsigned len, float *number, const char **text, unsigned *n)
{
    uint16_t at = named(s_state, key, len);
    if (!at) return false;
    if (luminode_type(s_corpus, at) == LUMIN_STRING) {
        char *t = s_texts[s_n_texts++ % 32];
        int m = luminode_str_copy(s_corpus, at, t, sizeof s_texts[0]);
        *text = t, *n = m > 0 ? (unsigned) m : 0;
        return true;
    }
    *number = (float) number_at(at);
    return true;
}

/* The corpus file the driver names in $LUMILANG_VALUE_CORPUS, into `text`; its length, 0 when it cannot be read. */
static size_t corpus_read(char *text, size_t cap)
{
    const char *path = getenv("LUMILANG_VALUE_CORPUS");
    FILE *file = path ? fopen(path, "rb") : NULL;
    size_t length = file ? fread(text, 1, cap, file) : 0;
    if (file) fclose(file);
    return length;
}

static void corpus(void)
{
    static char text[131072];
    s_corpus = luminode_parse(text, corpus_read(text, sizeof text), NULL);
    expect("the corpus parses", s_corpus != NULL);
    if (!s_corpus) return;
    uint16_t root = luminode_root(s_corpus);
    s_state = named(root, "state", 5);
    int32_t total = (int32_t) number_at(named(root, "total", 5));
    uint32_t tick = (uint32_t) number_at(named(root, "tick", 4));
    lumilang_set_dpi((int) lround(number_at(named(root, "px_per_mm", 9)) * 25.4));
    uint16_t cases = named(root, "cases", 5);
    unsigned run = 0, failed = 0, run_keys = 0, failed_keys = 0;
    for (uint16_t c = luminode_first(s_corpus, cases); c; c = luminode_next(s_corpus, c)) {
        char src[300], want[200], line[200];
        luminode_str_copy(s_corpus, named(c, "src", 3), src, sizeof src);
        luminode_str_copy(s_corpus, named(c, "want", 4), want, sizeof want);
        int32_t i = (int32_t) number_at(named(c, "i", 1));
        lumilang_value_debug_in_t in = { i, total, tick, corpus_key, NULL, 0, 0 };
        lumilang_value_debug_t result = { 0 };
        bool plain = !strchr(src, '{');   /* a plain string is text as written, never compiled */
        int status = plain ? 0 : lumilang_value_debug_eval(src, strlen(src), &in, &result);
        snprintf(line, sizeof line, "%s", result.line);
        char out[220];
        if (status) snprintf(out, sizeof out, "!");
        else if (plain) snprintf(out, sizeof out, "-");
        else if (want[0] == '=' || result.text) snprintf(out, sizeof out, "=%s", line);
        else if ((result.missing || result.absent) && result.number == 0) snprintf(out, sizeof out, "?");
        else snprintf(out, sizeof out, "#%g", (double) result.number);
        bool ok = !strcmp(out, want) || (want[0] == '#' && out[0] == '#' && fabs(atof(out + 1) - atof(want + 1)) < 1e-3);
        run++;
        if (!ok) {
            failed++;
            printf("  case %-48s got %-20s want %s\n", src, out, want);
            if (getenv("VALUE_CORPUS_RECORD")) printf("record\t%u\t%s\n", run - 1, out);   /* a want re-recorded on purpose */
        }
        /* The keys the compiler's program reads (its VAR ops) and its refusal, against the case's own. */
        char lines[512], keys[512], want_keys[512], refused[16], want_refused[16];
        int err = plain ? 0 : lumilang_value_debug_keys(src, lines, sizeof lines);
        if (plain) lines[0] = '\0';
        sorted_once(lines, keys, sizeof keys);
        snprintf(refused, sizeof refused, "%s", err == 0 ? "" : err == 1 ? "empty" : err == 2 ? "syntax" : "other");
        case_keys(c, want_keys, sizeof want_keys, want_refused, sizeof want_refused);
        run_keys++;
        if (strcmp(keys, want_keys) || strcmp(refused, want_refused)) {
            failed_keys++;
            printf("  case %-48s keys [%s] refused '%s', want [%s] '%s'\n", src, keys, refused, want_keys, want_refused);
        }
    }
    snprintf(got, sizeof got, "%u of %u failed", failed, run);
    expect("every corpus case reads as the corpus says", !failed && run > 0);
    snprintf(got, sizeof got, "%u of %u failed", failed_keys, run_keys);
    expect("every case's keys and refusal are what the compiler extracts", !failed_keys && run_keys == run);
    luminode_free(s_corpus);
}

int main(void)
{
    world();
    corpus();
    return tally();
}
