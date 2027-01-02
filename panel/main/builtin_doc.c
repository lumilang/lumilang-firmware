/* @req FMT-31 */
#include "builtin_doc.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lumibundle.h"
#include "lumilang_doc.h"

static const char *TAG = "builtin_doc";

static const uint8_t BUNDLE[] __attribute__((aligned(4))) = {
#include "builtin_docs.inc"
};

static const struct {
    const char *name, *text;
} PLAIN[] = {
#include "builtin_plain.inc"
};

/* Entry `name` into `sink`. */
static lumibundle_err_t read_entry(const char *name, bool (*sink)(void *user, const char *text, size_t length), void *user)
{
    lumibundle_err_t result = lumibundle_pour_named(BUNDLE, sizeof BUNDLE, lumibundle_port_ops(), 0, name, sink, user);
    if (result != LUMIBUNDLE_OK && result != LUMIBUNDLE_ERR_REFUSED) ESP_LOGE(TAG, "the %s document did not load (%s)", name, lumibundle_err_name(result));
    return result;
}

static bool feed(void *stream, const char *text, size_t length)
{
    return luminode_stream_feed(stream, text, length);
}

static void pour(const char *name, luminode_stream_t *stream)
{
    lumibundle_err_t result = read_entry(name, feed, stream);   /* refused: the parse's own error stands */
    if (result != LUMIBUNDLE_OK) luminode_stream_fail(stream, result == LUMIBUNDLE_ERR_SPACE ? LUMINODE_E_NOMEM : LUMINODE_E_SYNTAX);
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
    lumilang_poured = (lumilang_poured_t) {name, pour};
    return LUMILANG_POURED;
}

lumilang_err_t builtin_layer(const char *name, const char *state)
{
    lumilang_report_t report;
    lumilang_err_t result = state ? lumilang_layer_load(name, builtin_document(name), state, &report) : LUMILANG_ERR_NO_MEM;
    if (result != LUMILANG_OK) lumilang_layer_close(name);
    return result;
}
