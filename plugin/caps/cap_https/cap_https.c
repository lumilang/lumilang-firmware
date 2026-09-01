/*
 * The `https` capability, over esp_http_client.
 *
 * It is a wrapper and it stays a wrapper. esp_http_client's own API is broad
 * enough that re-exporting it would let a plugin do anything the firmware can,
 * which is the failure mode the whole capability idea exists to avoid: an
 * interface wide enough to be convenient is wide enough to be a published ABI
 * nobody can change later.
 *
 * Refusing an oversized response rather than truncating is the same stance
 * lumilang/SPEC.md takes about unknown node types. This tree has produced three
 * silent-failure bugs already and none of them were found by the thing that
 * broke.
 */
/* @req PLG-3 */
#include "cap_https.h"

#include <string.h>

#include "cap_tcp.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "cap.https";

static esp_err_t run(esp_http_client_handle_t cli, const char *body,
                     char *buf, size_t cap, size_t *out_len)
{
    /* open()/write(), not perform(): perform() would need the response to
     * fit before it is known how large it is. But open() is the low-level
     * path, and on it the post field is not sent for us - the body has to be
     * written by hand after the headers. Before this was done every POST
     * from this capability went out with Content-Length: 0, and the Sonos
     * mock, which reads the action from the SOAPACTION header and the
     * arguments from the body, answered every Get* correctly and every Set*
     * with the arguments missing. The fixture-driven remote is what found
     * it; nothing before it had ever needed a POST body to arrive. */
    int blen = body ? (int) strlen(body) : 0;
    esp_err_t err = esp_http_client_open(cli, blen);
    if (err != ESP_OK) {
        return err;
    }
    if (blen > 0 && esp_http_client_write(cli, body, blen) != blen) {
        esp_http_client_close(cli);
        return ESP_FAIL;
    }
    int64_t len = esp_http_client_fetch_headers(cli);
    if (len >= (int64_t) cap) {
        ESP_LOGW(TAG, "response is %lld bytes, buffer is %u — refusing",
                 (long long) len, (unsigned) cap);
        esp_http_client_close(cli);
        return ESP_ERR_INVALID_SIZE;
    }
    int got = esp_http_client_read_response(cli, buf, (int) cap - 1);
    esp_http_client_close(cli);
    if (got < 0) {
        return ESP_FAIL;
    }
    buf[got] = '\0';
    if (out_len) {
        *out_len = (size_t) got;
    }
    return ESP_OK;
}

esp_err_t cap_https_get(const char *url, char *buf, size_t cap, size_t *out_len)
{
    if (cap_tcp_up() != ESP_OK) {
        return ESP_FAIL;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 4000,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = run(cli, NULL, buf, cap, out_len);
    esp_http_client_cleanup(cli);
    return err;
}

esp_err_t cap_https_post(const char *url, const char *content_type,
                         const char *extra_header, const char *body,
                         char *buf, size_t cap, size_t *out_len)
{
    if (cap_tcp_up() != ESP_OK) {
        return ESP_FAIL;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 4000,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(cli, "Content-Type", content_type);
    if (extra_header) {
        /* One header, split on the first colon. A general header API is the
         * kind of surface that never shrinks again. */
        const char *colon = strchr(extra_header, ':');
        if (colon) {
            char key[48];
            size_t n = (size_t) (colon - extra_header);
            if (n < sizeof(key)) {
                memcpy(key, extra_header, n);
                key[n] = '\0';
                esp_http_client_set_header(cli, key, colon + 1);
            }
        }
    }
    esp_err_t err = run(cli, body, buf, cap, out_len);
    esp_http_client_cleanup(cli);
    return err;
}
