/* @req PLG-30
 * @req PLAB-16
 * @req PROV-1
 *
 * The `esp_http_server` binding's double: the provisioning page, with no socket under it (PLAB-16 leaves the host's
 * network alone). A body goes straight to the handler, so it proves nothing of header parsing or a dropped connection.
 *
 * @mirrors components/esp_http_server/include/esp_http_server.h
 *   refuse  a path with no handler  -> ESP_ERR_NOT_FOUND, never a 404 body
 *   refuse  a request with no body  -> httpd_req_recv() 0
 *   accept  httpd_start()           -> ESP_OK, bound to nothing
 */
#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "platform.h"

#define MAX_URIS 8
#define REPLY_MAX 1024
#define BODY_MAX  2048

static httpd_uri_t s_uri[MAX_URIS];
static int         s_nuri;
static bool        s_running;
static esp_err_t   s_start_err;
static struct httpd_instance *s_handle = (struct httpd_instance *) 0x1;

static char s_reply[REPLY_MAX];
static char s_type[64];
static char s_body[BODY_MAX];
static int  s_body_left;
static int  s_piece;   /* most bytes one httpd_req_recv() gives, 0 all there are */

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
    if (s_piece && n > s_piece) {
        n = s_piece;
    }
    memcpy(buf, s_body + strlen(s_body) - s_body_left, (size_t) n);
    s_body_left -= n;
    return n;
}

/* --------------------------------------------------- what a scenario drives */

void fake_httpd_reset(void)
{
    s_nuri = 0;
    s_running = false;
    s_start_err = ESP_OK;
    s_reply[0] = s_type[0] = s_body[0] = '\0';
    s_body_left = 0;
    s_piece = 0;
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
void        fake_httpd_receive_in_pieces(int bytes) { s_piece = bytes; }
