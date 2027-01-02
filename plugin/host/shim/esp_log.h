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
#include <stdarg.h>
#include <stdio.h>

typedef enum {
    ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN,
    ESP_LOG_INFO, ESP_LOG_DEBUG, ESP_LOG_VERBOSE
} esp_log_level_t;

/* Set by the harness from HOST_LOG. Default is WARN: a tier-1 run that prints
 * a plugin's INFO chatter buries the one line that says a check failed. */
extern esp_log_level_t host_log_level;
typedef int (*vprintf_like_t)(const char *format, va_list arguments);   // namecheck: ok ESP-IDF's type
vprintf_like_t esp_log_set_vprintf(vprintf_like_t function);
/* What esp_log_set_vprintf() set; weak, as a test that links no host_shim.c has none. */
extern vprintf_like_t host_log_function __attribute__((weak));
__attribute__((format(printf, 1, 2), unused)) static void host_log_line(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    if (&host_log_function && host_log_function) host_log_function(format, arguments);
    else vfprintf(stderr, format, arguments);
    va_end(arguments);
}
void esp_log_level_set(const char *tag, esp_log_level_t level);

#define HOST_LOG_AT(lvl, letter, tag, fmt, ...)                            \
    do {                                                                   \
        if (host_log_level >= (lvl)) {                                     \
            host_log_line(letter " (%s) " fmt "\n", tag, ##__VA_ARGS__); \
        }                                                                  \
    } while (0)

#define ESP_LOGE(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_ERROR,   "E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_WARN,    "W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_INFO,    "I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_DEBUG,   "D", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGV(tag, fmt, ...) HOST_LOG_AT(ESP_LOG_VERBOSE, "V", tag, fmt, ##__VA_ARGS__)
