#pragma once
/*
 * Capability `secret` - what a person lends one Python app so it can sign in somewhere (a token, an API key).
 *
 * A row is an app's id, a name, the one origin it may be sent to and the value. Rows are `keep` values (PLG-25), each a
 * keep owner of its own so one row has the whole quota, the value under keep's secret mark: plaintext in NVS, as every
 * credential of a panel without flash encryption. The value leaves this file through cap_secret_use() alone, for the
 * app and that origin; no list, answer or log carries it. @req SEC-67
 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define CAP_SECRET_ROWS       6u
#define CAP_SECRET_OWNER      "secret-"   /* a row's keep owner, before its number: the door's `keep` takes none of them */
#define CAP_SECRET_ID_BYTES   16u   /* an app's id (PluginFS's bound) or a name, with its NUL: a-z 0-9 - _ */
#define CAP_SECRET_ORIGIN_BYTES 96u /* `https://host[:port]`, lower case, with its NUL */
#define CAP_SECRET_VALUE_BYTES 257u /* keep's longest value and its NUL: printable ASCII without a space */

typedef struct {
    char app[CAP_SECRET_ID_BYTES];
    char name[CAP_SECRET_ID_BYTES];
    char origin[CAP_SECRET_ORIGIN_BYTES];
} cap_secret_row_t;

/* Keeps `value` for `app` under `name`, replacing the row of that name. ESP_ERR_INVALID_ARG for a word that is not its
 * shape, ESP_ERR_NO_MEM when all rows are taken; nothing is kept then. */
esp_err_t cap_secret_put(const char *app, const char *name, const char *origin, const char *value);

/* The row at `index` (0 to CAP_SECRET_ROWS - 1), without its value; false when that one is free. */
bool cap_secret_row(size_t index, cap_secret_row_t *out);

/* The value for `app`'s request to `origin`, the `scheme://host[:port]` the caller's own reading of the address connects to:
 * ESP_ERR_NOT_FOUND when `app` has no such row, ESP_ERR_NOT_ALLOWED when it was stored for another. With `out` NULL it only answers whether the row is there. */
esp_err_t cap_secret_use(const char *app, const char *name, const char *origin, char *out, size_t room);

/* Forgets one row of `app`, or with `name` NULL all of them; ESP_ERR_NOT_FOUND when there was none. */
esp_err_t cap_secret_erase(const char *app, const char *name);
