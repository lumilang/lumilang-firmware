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

/* The decoder's memory: LVGL's pool, idle while its task loads a screen, or the heap above what Wi-Fi and TLS need. */
static void *take(size_t bytes)
{
    void *room = panel_scratch_take(bytes);
    return room ? room : luminode_mem(NULL, bytes, true);
}

static void give(void *room)
{
    if (!panel_scratch_give(room)) free(room);
}

/* Entry `name` into `sink`. */
static lumibundle_err_t read_entry(const char *name, bool (*sink)(void *user, const char *text, size_t length), void *user)
{
    lumibundle_t bundle;
    lumibundle_entry_t entry;
    lumibundle_err_t result = lumibundle_open(&bundle, BUNDLE, sizeof BUNDLE, lumibundle_port_ops_in(take, give), NULL);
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

lumilang_err_t builtin_layer(const char *name, const char *state)
{
    lumilang_report_t report;
    lumilang_err_t result = state ? lumilang_layer_load(name, builtin_document(name), state, &report) : LUMILANG_ERR_NO_MEM;
    if (result != LUMILANG_OK) lumilang_layer_close(name);
    return result;
}
