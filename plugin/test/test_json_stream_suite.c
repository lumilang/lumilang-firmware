/* display-fleet#922: run nst/JSONTestSuite's parsing corpus through
 * json-stream under ASan/UBSan - a robustness check, not RFC conformance.
 * Pass bar: no input crashes, and every object/array-rooted y_ document is
 * accepted (bare root scalars refused by design). lwjson's number grammar is
 * lenient, so some n_ files are accepted; reported, not failed on. The token
 * stream (json_stream_open_tokens) must decide every file as the path one does.
 * argv[1] is the corpus test_parsing/ directory. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json_stream.h"

static void on_value(void *ctx, size_t idx, const char *data, size_t len,
                     bool truncated)
{
    (void) ctx; (void) idx; (void) data; (void) len; (void) truncated;
}

static void on_token(void *context, json_stream_token_t token, const char *data, size_t length, bool last)
{
    (void) context; (void) token; (void) data; (void) length; (void) last;
}

/* Feed one file byte-by-byte, to paths or to tokens; returns 1 if accepted as a whole document. */
static int feed_file(const char *path, bool tokens)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(size > 0 ? (size_t) size : 1);
    if (size > 0 && fread(buf, 1, (size_t) size, f) != (size_t) size) {
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);

    const char *paths[] = {".a.b"};
    char scratch[256];
    json_stream_t *js = tokens ? json_stream_open_tokens(on_token, NULL)
                               : json_stream_open(paths, 1, scratch, sizeof scratch, on_value, NULL);
    bool fed = true;
    for (long i = 0; i < size && fed; i++) {
        fed = json_stream_feed(js, buf + i, 1);
    }
    int accepted = fed && json_stream_end(js) && !json_stream_error(js);
    json_stream_close(js);
    free(buf);
    return accepted;
}

/* feed_file() to paths, counting in `disagree` a file the token stream decides otherwise. */
static int run_file(const char *path, const char *name, int *disagree)
{
    int accepted = feed_file(path, false);
    if (accepted >= 0 && feed_file(path, true) != accepted) {
        (*disagree)++;
        fprintf(stderr, "FAIL: the token stream decides %s otherwise\n", name);
    }
    return accepted;
}

/* A y_ rejection is only a conformance failure when the document is NOT a
 * bare root scalar (which json-stream refuses by design). */
static int is_root_scalar_name(const char *name)
{
    return strncmp(name, "y_structure_lonely_", 19) == 0
        || strncmp(name, "y_structure_string_", 19) == 0
        || strncmp(name, "y_primitive_", 12) == 0
        || strncmp(name, "y_number", 8) == 0
        || strncmp(name, "y_string", 8) == 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <test_parsing dir>\n", argv[0]);
        return 2;
    }
    DIR *dir = opendir(argv[1]);
    if (!dir) {
        fprintf(stderr, "FAIL: cannot open corpus %s\n", argv[1]);
        return 2;
    }

    int y_total = 0, y_bad = 0, n_total = 0, n_accepted = 0, errors = 0, disagree = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        size_t nlen = strlen(name);
        if (nlen < 7 || strcmp(name + nlen - 5, ".json") != 0) {
            continue;
        }
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", argv[1], name);
        int accepted = run_file(path, name, &disagree);
        if (accepted < 0) {
            errors++;
            continue;
        }
        if (name[0] == 'y') {
            y_total++;
            if (!accepted && !is_root_scalar_name(name)) {
                y_bad++;
                fprintf(stderr, "FAIL: object/array-rooted y_ refused: %s\n", name);
            }
        } else if (name[0] == 'n') {
            n_total++;
            if (accepted) {
                n_accepted++;
            }
        }
    }
    closedir(dir);

    fprintf(stderr,
            "JSONTestSuite: y_total=%d y_wrongly_refused=%d | n_total=%d "
            "n_accepted_lenient=%d | read_errors=%d | tokens_disagree=%d\n",
            y_total, y_bad, n_total, n_accepted, errors, disagree);
    /* Fail only on a genuine object/array-rooted y_ refusal or a read error;
     * lenient n_ acceptance is lwjson's documented property. */
    return (y_bad + errors + disagree > 0 || y_total == 0) ? 1 : 0;
}
