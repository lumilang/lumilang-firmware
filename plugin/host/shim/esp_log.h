#pragma once
/* @req PLG-21
 *
 * ESP_LOGx on stderr.
 *
 * stderr rather than stdout on purpose: stdout is where the plugin runtime
 * writes its machine-readable lines (@@SET, @@W, @@LUMILANG) and a harness that
 * mixed logging into that stream would make the tree dump unparseable for
 * exactly the assertions this exists to carry over from the emulator.
 */
#include <stdio.h>

typedef enum {
    ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN,
    ESP_LOG_INFO, ESP_LOG_DEBUG, ESP_LOG_VERBOSE
} esp_log_level_t;

/* Set by the harness from HOST_LOG. Default is WARN: a tier-1 run that prints
 * a plugin's INFO chatter buries the one line that says a check failed. */
extern esp_log_level_t host_log_level;
void esp_log_level_set(const char *tag, esp_log_level_t level);
esp_log_level_t esp_log_get_default_level(void);

#define HOST_LOG_AT(lvl, letter, tag, fmt, ...)                            \
    do {                                                                   \
        if (host_log_level >= (lvl)) {                                     \
            fprintf(stderr, letter " (%s) " fmt "\n", tag, ##__VA_ARGS__); \
        }                                                                  \
    } while (0)

#define ESP_LOGE(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_ERROR,   "E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_WARN,    "W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_INFO,    "I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_DEBUG,   "D", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGV(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_VERBOSE, "V", tag, fmt, ##__VA_ARGS__)
