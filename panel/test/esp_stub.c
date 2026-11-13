/*
 * The two ESP-IDF symbols lumilang.c reaches for that are not LVGL. @req CAP-1
 *
 * The headers are plugin/host/shim/'s own - esp_err.h's numbers are IDF's
 * numbers and `harness.py doctor` re-reads IDF and refuses if they have
 * drifted, so a test asserting ESP_ERR_NO_MEM here is asserting the number
 * the firmware returns. Only the two definitions behind them are local.
 *
 * plugin/host/core/host_shim.c is where those two normally live, and this is
 * not it: that file also carries the clock, the random source and the queue
 * hooks, and pulls in the whole host task scheduler with them. A plain-`cc`
 * unit test of one file's arithmetic should not link a scheduler to get an
 * error-name table. If a third caller ever wants these, splitting host_shim.c
 * is the better answer than a third copy.
 */
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"

/* WARN, like the harness's default: lumilang.c logs its refusals at ERROR and
 * its evictions at WARN, and those lines are the readable half of a failing
 * test. Its INFO chatter is not. */
esp_log_level_t host_log_level = ESP_LOG_WARN;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void) tag;
    host_log_level = level;
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                     return "ESP_OK";
    case ESP_FAIL:                   return "ESP_FAIL";
    case ESP_ERR_NO_MEM:             return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:      return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:       return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:          return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:      return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_INVALID_RESPONSE:   return "ESP_ERR_INVALID_RESPONSE";
    default:                         return "ERROR";
    }
}
