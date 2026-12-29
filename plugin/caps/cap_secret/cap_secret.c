/* `secret` over `keep`: see cap_secret.h. @req SEC-67 */
#include "cap_secret.h"

#include <stdio.h>
#include <string.h>

#include "cap_keep.h"

_Static_assert(CAP_SECRET_VALUE_BYTES == CAP_KEEP_VALUE_MAX + 1, "a value keep refuses would be refused after its row was written");
_Static_assert(sizeof "app" "name" "origin" "!value" + CAP_SECRET_ID_BYTES * 2 + CAP_SECRET_ORIGIN_BYTES + CAP_SECRET_VALUE_BYTES <= CAP_KEEP_QUOTA,
               "one full row fits its keep owner's quota");

typedef struct { char id[12]; } owner_t;

static owner_t owner_of(size_t index)
{
    owner_t owner;
    snprintf(owner.id, sizeof owner.id, "secret-%u", (unsigned) (index % CAP_SECRET_ROWS));
    return owner;
}

static bool id_ok(const char *text)
{
    size_t length = text ? strlen(text) : 0;
    return length > 0 && length < CAP_SECRET_ID_BYTES && strspn(text, "abcdefghijklmnopqrstuvwxyz0123456789-_") == length;
}

/* http:// or https://, then a host and perhaps a port: no user, path, query or upper case, so a prefix test is exact. */
static bool origin_ok(const char *origin)
{
    size_t length = origin ? strlen(origin) : 0;
    if (length >= CAP_SECRET_ORIGIN_BYTES) return false;
    const char *host = length && !strncmp(origin, "https://", 8) ? origin + 8 : length && !strncmp(origin, "http://", 7) ? origin + 7 : "";
    return host[0] && host[0] != ':' && strspn(host, "abcdefghijklmnopqrstuvwxyz0123456789.-:[]") == strlen(host);
}

/* Goes into a header line: nothing that ends or splits one. */
static bool value_ok(const char *value)
{
    size_t length = value ? strlen(value) : 0;
    for (size_t at = 0; at < length; at++)
        if (value[at] <= ' ' || value[at] > '~') return false;
    return length > 0 && length < CAP_SECRET_VALUE_BYTES;
}

static bool inside(const char *origin, const char *url)
{
    size_t length = strlen(origin);
    return url && !strncmp(url, origin, length) && (url[length] == '\0' || strchr("/?#", url[length]));
}

static void row_drop(size_t index)
{
    static const char *const KEYS[] = {"value", "app", "name", "origin"};   /* the value first: a cut leaves no row without its owner */
    for (size_t key = 0; key < sizeof KEYS / sizeof KEYS[0]; key++) cap_keep_erase(owner_of(index).id, KEYS[key]);
}

bool cap_secret_row(size_t index, cap_secret_row_t *out)
{
    if (index >= CAP_SECRET_ROWS) return false;
    owner_t owner = owner_of(index);
    char probe[1];   /* the ordinary read says NOT_ALLOWED for a kept secret, and gives none of it */
    return cap_keep_get(owner.id, "value", probe, sizeof probe) == ESP_ERR_NOT_ALLOWED
        && cap_keep_get(owner.id, "app", out->app, sizeof out->app) == ESP_OK
        && cap_keep_get(owner.id, "name", out->name, sizeof out->name) == ESP_OK
        && cap_keep_get(owner.id, "origin", out->origin, sizeof out->origin) == ESP_OK;
}

/* `app`'s row `name`; CAP_SECRET_ROWS when it has none, `*free_row` then the first free one. */
static size_t find(const char *app, const char *name, cap_secret_row_t *row, size_t *free_row)
{
    size_t unused = CAP_SECRET_ROWS;
    for (size_t index = 0; index < CAP_SECRET_ROWS; index++) {
        if (!cap_secret_row(index, row)) {
            if (unused == CAP_SECRET_ROWS) unused = index;
        } else if (!strcmp(row->app, app) && !strcmp(row->name, name)) {
            return index;
        }
    }
    if (free_row) *free_row = unused;
    return CAP_SECRET_ROWS;
}

esp_err_t cap_secret_put(const char *app, const char *name, const char *origin, const char *value)
{
    if (!id_ok(app) || !id_ok(name) || !origin_ok(origin) || !value_ok(value)) return ESP_ERR_INVALID_ARG;
    cap_secret_row_t row;
    size_t free_row = CAP_SECRET_ROWS, index = find(app, name, &row, &free_row);
    if (index == CAP_SECRET_ROWS) index = free_row;
    if (index == CAP_SECRET_ROWS) return ESP_ERR_NO_MEM;
    row_drop(index);
    owner_t owner = owner_of(index);
    esp_err_t kept = cap_keep_set(owner.id, "app", app);
    if (kept == ESP_OK) kept = cap_keep_set(owner.id, "name", name);
    if (kept == ESP_OK) kept = cap_keep_set(owner.id, "origin", origin);
    if (kept == ESP_OK) kept = cap_keep_set_secret(owner.id, "value", value);   /* last: a row is one only with its value */
    if (kept != ESP_OK) row_drop(index);
    return kept;
}

esp_err_t cap_secret_use(const char *app, const char *name, const char *url, char *out, size_t room)
{
    if (!id_ok(app) || !id_ok(name)) return ESP_ERR_NOT_FOUND;
    cap_secret_row_t row;
    size_t index = find(app, name, &row, NULL);
    if (index == CAP_SECRET_ROWS) return ESP_ERR_NOT_FOUND;
    if (!out) return ESP_OK;
    if (!inside(row.origin, url)) return ESP_ERR_NOT_ALLOWED;
    return cap_keep_get_secret(owner_of(index).id, "value", out, room);
}

esp_err_t cap_secret_erase(const char *app, const char *name)
{
    if (!id_ok(app) || (name && !id_ok(name))) return ESP_ERR_NOT_FOUND;
    esp_err_t gone = ESP_ERR_NOT_FOUND;
    for (size_t index = 0; index < CAP_SECRET_ROWS; index++) {
        cap_secret_row_t row;
        if (!cap_secret_row(index, &row) || strcmp(row.app, app) || (name && strcmp(row.name, name))) continue;
        row_drop(index);
        gone = ESP_OK;
    }
    return gone;
}
