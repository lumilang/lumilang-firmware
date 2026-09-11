/* @req PLG-58
 *
 * See https_json.h for what this composes and why it is the only file that
 * gets to know both cap_https and json-stream exist.
 */
#include "https_json.h"

#include <string.h>

#include "cap_https.h"
#include "json_stream.h"

static void on_value(void *ctx, size_t path_index, const char *data,
                     size_t len, bool truncated)
{
    https_json_value_t *out = ctx;
    https_json_value_t *slot = &out[path_index];
    size_t n = len < sizeof(slot->buf) - 1 ? len : sizeof(slot->buf) - 1;
    memcpy(slot->buf, data, n);
    slot->buf[n] = '\0';
    slot->len = n;
    slot->found = true;
    slot->truncated = truncated || (n < len);
}

/* cap_https_get_stream()'s sink: hand every piece straight to
 * json_stream_feed() in the order it arrived. Stops the fetch only when
 * the body has already proven itself not valid JSON - nothing left worth
 * paying for the rest of - not when every named path has matched, since a
 * `^` wildcard path may still have more elements coming and this layer's
 * own contract (see https_json.h) is "the last match wins", which needs
 * every one of them to have been seen. */
static bool feed_sink(const void *data, size_t len, void *ctx)
{
    json_stream_t *js = ctx;
    return json_stream_feed(js, data, len);
}

static esp_err_t fetch(const char *url, bool is_post, const char *content_type,
                       const char *extra_header, const char *body,
                       const char *const paths[], https_json_value_t out[],
                       size_t n)
{
    if (!out || n == 0 || n > JSON_STREAM_MAX_PATHS) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, n * sizeof(out[0]));

    /* One scratch buffer, sized HTTPS_JSON_VALUE_MAX, but json_stream is
     * only ever told it has sizeof(scratch) - 1 to work with - the one
     * byte on_value() reserves for its own NUL terminator (slot->buf is
     * also HTTPS_JSON_VALUE_MAX). Handing json_stream the full capacity
     * looked like "no second, differently-bounded truncation point," but
     * was actually two different bounds that happened to agree everywhere
     * except the exact-fit case: a value of precisely HTTPS_JSON_VALUE_MAX
     * bytes fit json_stream's cap with overflow=false, then still lost its
     * last byte to on_value()'s own sizeof(slot->buf)-1 clamp and came back
     * wrongly flagged truncated. Reserving the byte here instead makes
     * json_stream's own overflow flag authoritative - truncated is never
     * wrong in either direction. */
    char scratch[HTTPS_JSON_VALUE_MAX];
    json_stream_t *js = json_stream_open(paths, n, scratch, sizeof(scratch) - 1,
                                         on_value, out);
    if (!js) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = is_post
        ? cap_https_post_stream(url, content_type, extra_header, body,
                                feed_sink, js)
        : cap_https_get_stream(url, feed_sink, js);

    if (err != ESP_OK) {
        /* The transport's own reason, which cap_https_why() still carries. */
        json_stream_close(js);
        return err;
    }
    /* json_stream_end(), not json_stream_error(): see json_stream.h. */
    bool whole = json_stream_end(js);
    json_stream_close(js);
    return whole ? ESP_OK : ESP_FAIL;
}

esp_err_t https_json_get(const char *url, const char *const paths[],
                         https_json_value_t out[], size_t n)
{
    return fetch(url, false, NULL, NULL, NULL, paths, out, n);
}

esp_err_t https_json_post(const char *url, const char *content_type,
                          const char *extra_header, const char *body,
                          const char *const paths[], https_json_value_t out[],
                          size_t n)
{
    return fetch(url, true, content_type, extra_header, body, paths, out, n);
}

const char *https_json_why(void)
{
    return cap_https_why();
}
