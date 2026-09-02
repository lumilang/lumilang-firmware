#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_http_client/include/esp_http_client.h - the
 * seven calls panel_ota.c's fetch_manifest() makes and the four config fields
 * it sets.
 *
 * This sits at the binding, so it records what the OS asked for and never
 * what went on the wire; the same limit cap_https's double has, and for the
 * same reason (plugin/host/README.md, "what a double still cannot see").
 */
#include "esp_err.h"

typedef struct esp_http_client *esp_http_client_handle_t;

typedef struct {
    const char *url;
    esp_err_t (*crt_bundle_attach)(void *conf);
    int         timeout_ms;
    bool        keep_alive_enable;
} esp_http_client_config_t;

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len);
int64_t   esp_http_client_fetch_headers(esp_http_client_handle_t client);
int       esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len);
int       esp_http_client_get_status_code(esp_http_client_handle_t client);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);
