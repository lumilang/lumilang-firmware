#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * The provisioning portal's one page.
 *
 * Copied from components/esp_http_server/include/esp_http_server.h - the
 * seven calls and two structs panel_wifi.c's captive page uses.
 *
 * The double binds no socket, and that is deliberate rather than a shortcut:
 * a host harness that opened port 80 would be a test that fails when
 * something else on the machine already has it, and PLAB-16's rule about not
 * touching the machine's own network applies to listening as much as to
 * joining. A scenario delivers a request to a registered handler directly, so
 * "somebody typed a network name into the page and pressed Connect" is a
 * state a test can stand in - and what the double records is what the handler
 * wrote back, not what a browser would have seen.
 */
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "esp_err.h"

typedef struct httpd_instance *httpd_handle_t;

typedef enum { HTTP_GET = 1, HTTP_POST = 3 } httpd_method_t;

#define HTTPD_RESP_USE_STRLEN (-1)

typedef struct { int server_port; int max_uri_handlers; } httpd_config_t;

#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t) {.server_port = 80, \
                                                  .max_uri_handlers = 8})

typedef struct httpd_req {
    httpd_handle_t handle;
    int            method;
    const char    *uri;
    size_t         content_len;
    void          *user_ctx;
} httpd_req_t;

typedef struct {
    const char    *uri;
    httpd_method_t method;
    esp_err_t    (*handler)(httpd_req_t *r);
    void          *user_ctx;
} httpd_uri_t;

esp_err_t httpd_start(httpd_handle_t *handle, const httpd_config_t *config);
esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *uri_handler);
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type);
esp_err_t httpd_resp_send(httpd_req_t *r, const char *buf, ssize_t buf_len);
esp_err_t httpd_resp_send_500(httpd_req_t *r);
int       httpd_req_recv(httpd_req_t *r, char *buf, size_t buf_len);
esp_err_t httpd_query_key_value(const char *qry, const char *key, char *val, size_t val_size);
