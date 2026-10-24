/* The whole-buffer calls' body read, apart from esp_http_client so a host test can drive it. @req PLG-58 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef struct {
    int (*read)(void *client, char *into, int room);   /* esp_http_client_read()'s contract */
    bool (*complete)(void *client);                    /* esp_http_client_is_complete_data_received() */
    void *client;
} whole_body_source_t;

/* The body into `buffer`, NUL-terminated, `*received` its bytes. ESP_ERR_INVALID_SIZE: a byte arrived past
 * `capacity - 1`; ESP_FAIL: a read failed or the framing never completed. Either way `buffer` is left empty. */
esp_err_t whole_body_read(const whole_body_source_t *source, char *buffer, size_t capacity, size_t *received);
