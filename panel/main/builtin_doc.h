/* The panel's own screen documents (screens/<name>.lumi.json), packed deflated into one bundle at build time;
 * screenpack.py's PLAIN ones compiled in as plain text instead. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lumilang.h"

/* Entry `name`'s text inflated into a heap buffer the caller frees; NULL, logged with the reason, when it cannot be.
 * The inflate borrows about 11 KB of heap for as long as it runs. @req FMT-31 */
char *builtin_doc(const char *name);

/* True while `shown` (a lumilang_doc_id()) is up; once another document is, frees *held so the next show inflates it again. */
bool builtin_screen_up(uint64_t shown, char **held);

/* Document `name` loaded into the layer of the same name as lumilang_layer_load(): a plain one as it is, an entry
 * inflated and its text freed once parsed. @req FMT-31 */
lumilang_err_t builtin_layer_load(const char *name, const char *state_json, lumilang_report_t *report);
