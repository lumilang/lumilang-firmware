#pragma once
/*
 * `https-json` — fetch a URL and get back just the fields a caller named,
 * regardless of how large the response actually is.
 *
 * This is the thin convenience layer the task that built PLG-58/PLG-59
 * asked for: it composes cap_https's new streaming transport
 * (cap_https_get_stream()/post_stream(), cap_https.h) with json-stream's
 * byte-agnostic path-query engine (json_stream_feed(), json_stream.h) so a
 * plugin author never has to touch either directly for the common case - a
 * URL, a handful of JSONPointer-style paths, and the values that matched.
 * Nobody here has to think about chunk boundaries, esp_http_client read
 * loops, or jsonsl tokens; the fetch, the streaming, and the extraction all
 * happen underneath, in flat memory that does not grow with the response.
 *
 * It is deliberately the ONLY piece that knows both cap_https and
 * json-stream exist - each of those stays usable on its own (cap_https for
 * a caller that wants raw bytes for any reason, json-stream against an
 * MQTT payload or an OTA manifest that never touched HTTP at all). Losing
 * this file costs a plugin a few lines of glue, not a redesign.
 *
 * USAGE:
 *
 *     const char *paths[] = { "/device/modelName", "/device/wifiMac" };
 *     https_json_value_t out[2] = {0};
 *     esp_err_t err = https_json_get(url, paths, out, 2);
 *     if (err == ESP_OK && out[0].found) {
 *         printf("model: %.*s\n", (int) out[0].len, out[0].buf);
 *     }
 *
 * A `^` wildcard path (`/items/^/id`) still works through this call, but
 * `out[i]` only ever holds the LAST value it matched - fetching the whole
 * response and keeping only the last of N matches, same total bandwidth as
 * keeping all of them, less caller-visible complexity for the common
 * "there's one of these" case this convenience layer optimizes for. A
 * caller that genuinely wants every element of an array (a paginated
 * list's own "id" column, say) composes the two pieces directly instead -
 * cap_https_get_stream() with a sink that forwards into json_stream_feed(),
 * and a json_stream_open() callback that appends rather than overwrites.
 * That is exactly this file's own implementation, available as the escape
 * hatch the moment the convenience stops being enough.
 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* Sized for what real device-info/status replies actually carry (PLG-57:
 * single-object shapes, not a paginated list's worth) - a device name, a
 * MAC, a short status string. A value that does not fit is reported with
 * `truncated` set, the same refuse-the-guess stance json_stream.h and
 * cap_https.h both take, never silently cut and indistinguishable from a
 * real short value. */
#define HTTPS_JSON_VALUE_MAX 256

typedef struct {
    char   buf[HTTPS_JSON_VALUE_MAX];
    size_t len;
    bool   found;       /* this path matched at least once */
    bool   truncated;   /* the match existed but did not fit `buf` */
} https_json_value_t;

/* GET `url`; `paths[i]` (json_stream.h's own JSONPointer-like syntax)
 * resolves into `out[i]`. `n` must not exceed JSON_STREAM_MAX_PATHS
 * (json_stream.h). The response body is never resident as a whole - held
 * state is bounded by `n` and HTTPS_JSON_VALUE_MAX, not by how large the
 * far end's reply actually is.
 *
 *   ESP_OK                 the fetch completed (`out[]` reflects whatever
 *                           matched - check `.found` per path; a path
 *                           genuinely absent from a valid document is not
 *                           a fetch failure).
 *   ESP_ERR_INVALID_ARG    `n` is 0, over JSON_STREAM_MAX_PATHS, or `out`
 *                           is NULL.
 *   ESP_FAIL                the body was not valid JSON, or it ended before
 *                           the document did - and the second is a failure
 *                           even when every path asked for matched before
 *                           the cut (issue #488).
 *   anything cap_https_get_stream() can answer (cap_https.h) - passed
 *                           straight through; https_json_why() carries the
 *                           same sentence cap_https_why() would. */
esp_err_t https_json_get(const char *url, const char *const paths[],
                         https_json_value_t out[], size_t n);

/* POST, same composition. Same arguments as cap_https_post_stream(). */
esp_err_t https_json_post(const char *url, const char *content_type,
                          const char *extra_header, const char *body,
                          const char *const paths[], https_json_value_t out[],
                          size_t n);

/* cap_https_why()'s own answer, unchanged - this file adds no diagnostics
 * of its own and does not shadow the one the transport already gives. */
const char *https_json_why(void);
