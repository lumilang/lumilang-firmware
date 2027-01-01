/* The panel's own screen documents (screens/<name>.lumi.json), packed deflated into one bundle at build time;
 * screenpack.py's PLAIN ones compiled in as plain text instead. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Screen `name`, a literal, as the `doc_json` of one lumilang load, whichever: a plain one's text, an entry read from flash a
 * piece at a time as the load parses it, so its text stands nowhere whole; one already up is not read. LVGL task. @req FMT-31 */
const char *builtin_document(const char *name);

/* Entry `name` into `sink` a piece at a time, for a plugin that parses it itself; false when it was cut short, by
 * `sink` or, logged, by the bundle. LVGL task. */
bool builtin_read(const char *name, bool (*sink)(void *user, const char *text, size_t length), void *user);
