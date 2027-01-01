#pragma once
/* Compiled ahead of ESP-IDF's HTTP client by quiet_secrets.cmake: where the client takes up a link or a redirect, an error
 * line names the fault alone; its other error lines are as ESP-IDF words them. @req SEC-60 */
#include "esp_log.h"

#define HTTP_CLIENT_IN(function) (!__builtin_strcmp(__func__, function))   /* known to the compiler: one line is built, not three */
#undef ESP_LOGE
#define ESP_LOGE(tag, format, ...) do { \
        if (HTTP_CLIENT_IN("esp_http_client_set_url")) ESP_LOG_LEVEL_LOCAL(ESP_LOG_ERROR, tag, "link refused"); \
        else if (HTTP_CLIENT_IN("esp_http_client_set_redirection")) ESP_LOG_LEVEL_LOCAL(ESP_LOG_ERROR, tag, "redirect refused"); \
        else ESP_LOG_LEVEL_LOCAL(ESP_LOG_ERROR, tag, format, ##__VA_ARGS__); \
    } while (0)
