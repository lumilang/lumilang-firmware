/* @req PLG-30
 * @req PLAB-16
 * @req PROV-1
 *
 * The `esp_http_server` binding's double: the provisioning page, with no
 * socket under it.
 *
 * @mirrors components/esp_http_server/include/esp_http_server.h
 *   refuse  a request for a path the OS registered  -> ESP_ERR_NOT_FOUND from
 *           no handler for                             fake_httpd_request(),
 *                                                      never a 404 body the OS
 *                                                      did not write
 *   refuse  httpd_req_recv() on a request with no   -> 0, which is the "n <= 0"
 *           body                                       branch post_save() takes
 *   refuse  httpd_query_key_value() for a key that  -> ESP_ERR_NOT_FOUND, and
 *           is not in the query                        the caller's buffer is
 *                                                      left as it was
 *   accept  httpd_start()                           -> ESP_OK and a handle,
 *                                                      bound to nothing
 *
 * The refusals matter because post_save() is the one place on the whole panel
 * where a stranger's bytes become NVS. It reads the body, pulls two keys out
 * of it, percent-decodes them in place and stores them - and every one of
 * those steps has a failure the real server produces and a happy path nobody
 * would otherwise test: an empty body, a body with no `ssid`, a `%` at the end
 * of the buffer. Left as a value the caller's buffer already held, an absent
 * key would read as whatever was on the stack.
 *
 * No socket is opened, and that is a rule rather than a shortcut. PLAB-16
 * says the host's own network is never touched, and binding port 80 is
 * touching it: the test would fail on a machine where something else already
 * had the port, and pass or fail for reasons that have nothing to do with the
 * panel.
 *
 * What this cannot see: everything between a browser and the handler. Header
 * parsing, chunked bodies, a request larger than the server's buffer, a
 * connection that closes mid-write, and the captive-portal behaviour of any
 * actual phone. This double delivers a body straight to a handler, so what it
 * proves is what the handler does with bytes - not that those bytes are the
 * bytes a browser would have sent.
 */
#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "platform.h"

#define MAX_URIS 8
#define REPLY_MAX 1024
#define BODY_MAX  512

static httpd_uri_t s_uri[MAX_URIS];
static int         s_nuri;
static bool        s_running;
static esp_err_t   s_start_err;
static struct httpd_instance *s_handle = (struct httpd_instance *) 0x1;

static char s_reply[REPLY_MAX];
static char s_type[64];
static char s_body[BODY_MAX];
static int  s_body_left;

esp_err_t httpd_start(httpd_handle_t *handle, const httpd_config_t *config)
{
    (void) config;
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_start_err != ESP_OK) {
        return s_start_err;
    }
    s_running = true;
    *handle = s_handle;
    return ESP_OK;
}

esp_err_t httpd_register_uri_handler(httpd_handle_t handle,
                                     const httpd_uri_t *uri_handler)
{
    if (!handle || !uri_handler) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_nuri >= MAX_URIS) {
        return ESP_ERR_NO_MEM;
    }
    s_uri[s_nuri++] = *uri_handler;
    return ESP_OK;
}

esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type)
{
    (void) r;
    snprintf(s_type, sizeof(s_type), "%s", type ? type : "");
    return ESP_OK;
}

esp_err_t httpd_resp_send(httpd_req_t *r, const char *buf, ssize_t buf_len)
{
    (void) r;
    if (!buf) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t n = (buf_len == HTTPD_RESP_USE_STRLEN) ? strlen(buf)
                                                  : (size_t) buf_len;
    if (n >= sizeof(s_reply)) {
        n = sizeof(s_reply) - 1;
    }
    memcpy(s_reply, buf, n);
    s_reply[n] = '\0';
    return ESP_OK;
}

esp_err_t httpd_resp_send_500(httpd_req_t *r)
{
    (void) r;
    snprintf(s_reply, sizeof(s_reply), "500");
    return ESP_OK;
}

int httpd_req_recv(httpd_req_t *r, char *buf, size_t buf_len)
{
    (void) r;
    if (!buf || buf_len == 0 || s_body_left <= 0) {
        return 0;
    }
    int n = s_body_left < (int) buf_len ? s_body_left : (int) buf_len;
    memcpy(buf, s_body, (size_t) n);
    s_body_left = 0;
    return n;
}

esp_err_t httpd_query_key_value(const char *qry, const char *key, char *val,
                                size_t val_size)
{
    if (!qry || !key || !val || val_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t klen = strlen(key);
    for (const char *p = qry; p && *p; ) {
        if (!strncmp(p, key, klen) && p[klen] == '=') {
            const char *v = p + klen + 1;
            const char *end = strchr(v, '&');
            size_t n = end ? (size_t) (end - v) : strlen(v);
            if (n >= val_size) {
                return ESP_ERR_INVALID_SIZE;
            }
            memcpy(val, v, n);
            val[n] = '\0';
            return ESP_OK;
        }
        p = strchr(p, '&');
        if (p) {
            p++;
        }
    }
    /* The caller's buffer is left exactly as it was. A double that blanked it
     * would hide a caller that ignores the return value - which is the bug
     * this refusal exists to expose. */
    return ESP_ERR_NOT_FOUND;
}

/* --------------------------------------------------- what a scenario drives */

void fake_httpd_reset(void)
{
    s_nuri = 0;
    s_running = false;
    s_start_err = ESP_OK;
    s_reply[0] = s_type[0] = s_body[0] = '\0';
    s_body_left = 0;
}

esp_err_t fake_httpd_request(const char *uri, int method, const char *body)
{
    if (!s_running) {
        return ESP_ERR_INVALID_STATE;
    }
    snprintf(s_body, sizeof(s_body), "%s", body ? body : "");
    s_body_left = (int) strlen(s_body);
    s_reply[0] = '\0';
    for (int i = 0; i < s_nuri; i++) {
        if (!strcmp(s_uri[i].uri, uri) && (int) s_uri[i].method == method) {
            httpd_req_t r = {.handle = s_handle, .method = method, .uri = uri,
                             .content_len = strlen(s_body),
                             .user_ctx = s_uri[i].user_ctx};
            return s_uri[i].handler(&r);
        }
    }
    return ESP_ERR_NOT_FOUND;
}

const char *fake_httpd_reply(void)      { return s_reply; }
const char *fake_httpd_reply_type(void) { return s_type; }
bool        fake_httpd_running(void)    { return s_running; }
void        fake_httpd_fail_start(esp_err_t err) { s_start_err = err; }
