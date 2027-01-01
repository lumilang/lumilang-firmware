/* display-fleet#922 regression. The old jsonsl read one byte past the "true"
 * literal (jsonsl.c:441) when a value was followed by an embedded NUL: a LAN
 * host answering samsung-tv's plain-HTTP :8001 discovery controls that body.
 * These exact bytes must parse with no out-of-bounds read (ASan/UBSan in
 * host_tests.sh) and the NUL after `true` must be refused, not accepted. */
#include <stdio.h>
#include <string.h>
#include "json_stream.h"

static int g_hits;
static char g_model[64];

static void on_value(void *ctx, size_t idx, const char *data, size_t len,
                     bool truncated)
{
    (void) ctx; (void) truncated;
    if (idx == 0) {
        size_t n = len < sizeof(g_model) - 1 ? len : sizeof(g_model) - 1;
        memcpy(g_model, data, n);
        g_model[n] = '\0';
    }
    g_hits++;
}

int main(void)
{
    /* modelName resolves before the poisoned value; PowerState is `true`
     * followed by a NUL and one more byte - the jsonsl crasher. */
    static const char crafted[] =
        "{\"device\":{\"modelName\":\"UE48\",\"PowerState\":true\x00X}}";
    size_t n = sizeof(crafted) - 1;   /* keep the embedded NUL + trailing byte */

    const char *paths[] = {".device.modelName", ".device.PowerState"};
    char scratch[64];
    json_stream_t *js = json_stream_open(paths, 2, scratch, sizeof scratch,
                                         on_value, NULL);
    if (!js) {
        fprintf(stderr, "FAIL: open\n");
        return 1;
    }

    bool fed = true;
    for (size_t i = 0; i < n && fed; i++) {
        fed = json_stream_feed(js, crafted + i, 1);
    }
    bool whole = json_stream_end(js);

    int fail = 0;
    /* modelName must have been extracted before the malformed tail. */
    if (g_hits < 1 || strcmp(g_model, "UE48") != 0) {
        fprintf(stderr, "FAIL: modelName not extracted (hits=%d, got=%s)\n",
                g_hits, g_model);
        fail = 1;
    }
    /* The NUL after `true` must be refused, not accepted as a whole value. */
    if (whole || !json_stream_error(js)) {
        fprintf(stderr, "FAIL: NUL-after-true not refused (whole=%d)\n", whole);
        fail = 1;
    }
    json_stream_close(js);
    if (!fail) {
        fprintf(stderr, "ok: jsonsl.c:441 OOB input parsed safely and refused\n");
    }
    return fail;
}
