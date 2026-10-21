#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_http_client/include/esp_http_client.h - the
 * calls panel_ota.c's fetch_manifest() makes, the config fields it sets and
 * the header event it reads.
 *
 * This sits at the binding, so it records what the OS asked for and never
 * what went on the wire; the same limit cap_https's double has, and for the
 * same reason (plugin/host/README.md, "what a double still cannot see").
 */
#include "esp_err.h"

typedef struct esp_http_client *esp_http_client_handle_t;

typedef enum {
    HTTP_EVENT_ERROR = 0,
    HTTP_EVENT_ON_CONNECTED,
    HTTP_EVENT_HEADERS_SENT,
    HTTP_EVENT_ON_HEADER,
} esp_http_client_event_id_t;

typedef struct esp_http_client_event {
    esp_http_client_event_id_t event_id;
    esp_http_client_handle_t client;
    void *data;
    int data_len;   // namecheck: ok esp_http_client.h's own field
    void *user_data;
    char *header_key;
    char *header_value;
} esp_http_client_event_t;

typedef esp_err_t (*http_event_handle_cb)(esp_http_client_event_t *event);   // namecheck: ok esp_http_client.h's own type

typedef struct {
    const char *url;
    esp_err_t (*crt_bundle_attach)(void *conf);
    int         timeout_ms;
    bool        keep_alive_enable;
    http_event_handle_cb event_handler;
    void       *user_data;
} esp_http_client_config_t;

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len);
int64_t   esp_http_client_fetch_headers(esp_http_client_handle_t client);
int       esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len);
int       esp_http_client_get_status_code(esp_http_client_handle_t client);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);
