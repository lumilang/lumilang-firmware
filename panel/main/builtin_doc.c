/* @req FMT-31 */
#include "builtin_doc.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lumibundle.h"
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

/* Entry `name`'s text in room from `take`; panel_scratch_give() also frees a malloc()ed one. */
static char *unpack(const char *name, void *(*take)(size_t))
{
    lumibundle_t bundle;
    lumibundle_entry_t entry;
    lumibundle_err_t result = lumibundle_open(&bundle, BUNDLE, sizeof BUNDLE, lumibundle_port_ops(), NULL);
    int found = result == LUMIBUNDLE_OK ? lumibundle_find(&bundle, name, strlen(name)) : -1;
    if (result == LUMIBUNDLE_OK && !lumibundle_entry(&bundle, found, &entry)) result = LUMIBUNDLE_ERR_NOT_FOUND;
    char *text = result == LUMIBUNDLE_OK ? take(entry.raw_len + 1) : NULL;
    size_t got = 0;
    if (text && (result = lumibundle_read(&bundle, found, text, entry.raw_len, &got)) == LUMIBUNDLE_OK) {
        text[got] = '\0';
        return text;
    }
    ESP_LOGE(TAG, "the %s document did not load (%s)", name, result == LUMIBUNDLE_OK ? "no memory" : lumibundle_err_name(result));
    panel_scratch_give(text);
    return NULL;
}

char *builtin_doc(const char *name)
{
    return unpack(name, malloc);
}

lumilang_err_t builtin_layer_load(const char *name, const char *state_json, lumilang_report_t *report)
{
    for (size_t row = 0; row < sizeof PLAIN / sizeof PLAIN[0]; row++) {
        if (!strcmp(PLAIN[row].name, name)) return lumilang_layer_load(name, PLAIN[row].text, state_json, report);
    }
    char *text = unpack(name, panel_scratch_take);   /* held through the build, when the heap is short and the pool idle */
    lumilang_err_t result = text ? lumilang_layer_load(name, text, state_json, report) : LUMILANG_ERR_NO_MEM;
    panel_scratch_give(text);   /* lumilang reads a document's text only while it parses it */
    return result;
}
