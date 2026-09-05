/*
 * The four pieces of ESP-IDF lumilang.c touches that are not LVGL: an error
 * name, a log level, a clock and nothing else.
 *
 * plugin/host/core/host_shim.c is the general answer and is deliberately not
 * used: it brings FreeRTOS queues, semaphores and a task scheduler with it,
 * none of which either arm exercises, and every byte of that would land in
 * the .bss figure this harness exists to compare. Both arms link this file,
 * so it is charged once and to neither.
 */
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"

esp_log_level_t host_log_level = ESP_LOG_ERROR;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void) tag;
    host_log_level = level;
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case 0:      return "ESP_OK";
    case 0x101:  return "ESP_ERR_NO_MEM";
    case 0x102:  return "ESP_ERR_INVALID_ARG";
    case 0x103:  return "ESP_ERR_INVALID_STATE";
    case 0x104:  return "ESP_ERR_INVALID_SIZE";
    case 0x108:  return "ESP_ERR_INVALID_RESPONSE";
    default:     return "ESP_FAIL";
    }
}

/* A clock the harness owns: it starts at zero and moves only when the driver
 * moves it, so two runs of the same operation are the same run. */
static int64_t s_now_us;
int64_t esp_timer_get_time(void) { return s_now_us; }
void host_clock_set_us(int64_t us) { s_now_us = us; }
void host_clock_advance_us(int64_t us) { s_now_us += us; }
