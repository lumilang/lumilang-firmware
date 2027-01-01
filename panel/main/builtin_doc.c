/* @req FMT-31 */
#include "builtin_doc.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lumibundle.h"
#include "lumilang_doc.h"
#include "lumilang_imath.h"
#include "lvhook/pool_hook.h"

static const char *TAG = "builtin_doc";

static const uint8_t BUNDLE[] __attribute__((aligned(4))) = {
#include "builtin_docs.inc"
};

static const struct {
    const char *name, *text;
} PLAIN[] = {
#include "builtin_plain.inc"
};

/* Entry `name` into `sink`, its decoder in LVGL's pool, idle while a screen loads, or in the heap when the pool has no room. */
static lumibundle_err_t read_entry(const char *name, bool (*sink)(void *user, const char *text, size_t length), void *user)
{
    lumibundle_t bundle;
    lumibundle_entry_t entry;
    lumibundle_err_t result = lumibundle_open(&bundle, BUNDLE, sizeof BUNDLE, lumibundle_port_ops_in(panel_scratch_take, panel_scratch_give), NULL);
    if (result == LUMIBUNDLE_OK && !lumibundle_entry(&bundle, lumibundle_find(&bundle, name, strlen(name)), &entry)) result = LUMIBUNDLE_ERR_NOT_FOUND;
    if (result == LUMIBUNDLE_OK) result = lumibundle_pour_entry(&bundle, &entry, sink, user);
    if (result != LUMIBUNDLE_OK && result != LUMIBUNDLE_ERR_REFUSED) ESP_LOGE(TAG, "the %s document did not load (%s)", name, lumibundle_err_name(result));
    return result;
}

static bool feed(void *stream, const char *text, size_t length)
{
    return luminode_stream_feed(stream, text, length);
}

static const char *s_name;   /* the entry the next load reads */

static luminode_err_t pour(const lumilang_poured_t *document, luminode_stream_t *stream)
{
    (void) document;
    lumibundle_err_t result = read_entry(s_name, feed, stream);
    if (result == LUMIBUNDLE_OK || result == LUMIBUNDLE_ERR_REFUSED) return LUMINODE_OK;   /* refused: the parse's own error says why */
    return result == LUMIBUNDLE_ERR_SPACE ? LUMINODE_E_NOMEM : LUMINODE_E_SYNTAX;
}

bool builtin_read(const char *name, bool (*sink)(void *user, const char *text, size_t length), void *user)
{
    return read_entry(name, sink, user) == LUMIBUNDLE_OK;
}

const char *builtin_document(const char *name)
{
    for (size_t row = 0; row < sizeof PLAIN / sizeof PLAIN[0]; row++) {
        if (!strcmp(PLAIN[row].name, name)) return PLAIN[row].text;
    }
    static lumilang_poured_t s_document = {.pour = pour};
    s_name = name;
    s_document.length = strlen(name);   /* an image has one document of a name: the name is its identity */
    s_document.fingerprint = lumilang_fnv64(LUMILANG_FNV64_BASIS, name, s_document.length);
    return lumilang_document_pour(&s_document);
}

char *builtin_text(const char *name)
{
    lumibundle_t bundle;
    lumibundle_entry_t entry;
    size_t got = 0;
    if (lumibundle_open(&bundle, BUNDLE, sizeof BUNDLE, lumibundle_port_ops(), NULL) != LUMIBUNDLE_OK) return NULL;
    int found = lumibundle_find(&bundle, name, strlen(name));
    char *text = lumibundle_entry(&bundle, found, &entry) ? calloc(1, entry.raw_len + 1) : NULL;
    if (text && lumibundle_read(&bundle, found, text, entry.raw_len, &got) == LUMIBUNDLE_OK) return text;
    ESP_LOGE(TAG, "the %s text did not load", name);
    free(text);
    return NULL;
}
