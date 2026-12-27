/* The panel's own screen documents (screens/<name>.lumi.json), packed deflated into one bundle at build time;
 * screenpack.py's PLAIN ones compiled in as plain text instead. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lumilang.h"

/* Entry `name`'s text inflated into a heap buffer the caller frees; NULL, logged with the reason, when it cannot be.
 * The inflate borrows about 11 KB of heap for as long as it runs. @req FMT-31 */
char *builtin_doc(const char *name);

/* Document `name` loaded into the layer of the same name as lumilang_layer_load(): a plain one as it is, an entry
 * inflated and its text freed once parsed. @req FMT-31 */
lumilang_err_t builtin_layer_load(const char *name, const char *state_json, lumilang_report_t *report);

/* Document `document` loaded into layer `layer`, so one layer can show a page at a time. @req FMT-31 @req UI-211 */
lumilang_err_t builtin_layer_load_named(const char *layer, const char *document, const char *state_json,
                                        lumilang_report_t *report);
