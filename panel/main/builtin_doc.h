/* The panel's own screen documents (screens/<name>.lumi.json), packed deflated into one bundle at build time;
 * screenpack.py's PLAIN ones compiled in as plain text instead. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lumilang.h"

/* Screen `name`, a literal, as the `doc_json` of one lumilang load, whichever: a plain one's text, an entry read from flash a
 * piece at a time as the load parses it, so its text stands nowhere whole; one already up is not read. LVGL task. @req FMT-31 */
const char *builtin_document(const char *name);

/* Screen `name` loaded into the system layer of its name over `state` (NULL: there was no memory to write it). Refused, whatever
 * for, the layer is closed: what the caller remembers of it is this answer alone. LVGL task. @req FMT-31 */
lumilang_err_t builtin_layer(const char *name, const char *state);

/* Entry `name` into `sink` a piece at a time, for a plugin that parses it itself; false when it was cut short, by
 * `sink` or, logged, by the bundle. Any task. */
bool builtin_read(const char *name, bool (*sink)(void *user, const char *text, size_t length), void *user);

/* plug_stored(): stored bytes into `sink`, a gzip member unpacked through a 4 KB window. @req PLG-198 */
bool stored_read(const uint8_t *bytes, size_t length, bool (*sink)(void *user, const char *text, size_t size), void *user);
