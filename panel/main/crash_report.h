#pragma once
/* @req DEV-21 - the last fault, kept across the reset in RTC memory and said once the panel is online. */
#include <stdbool.h>
#include <stddef.h>

#include "esp_system.h"

/* A panic or a watchdog: the reset the image caused. A brownout is the supply's and a software restart was asked for. @req OTA-21 */
static inline bool reset_was_fault(esp_reset_reason_t why)
{
    return why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT;
}

/* At the top of app_main: validates the record and prints it on the console. */
void crash_report_init(void);

/* Writes ,"fault":{...} at out when this boot followed a fault; returns the bytes written, 0 if none or no room. */
size_t crash_report_health(char *out, size_t n);

/* Sends "fault: {...}" through `send` if a fault is unreported, and marks it reported when `send` accepts it. */
void crash_report_publish(bool (*send)(const char *line));

/* Restarts the panel on purpose and keeps `cause` in the record, reported as a fault's is with kind "restart"
 * (DEV-41); the reset reason stays a software restart, so it is no crash. Does not return. */
void crash_report_restart(const char *cause) __attribute__((noreturn));
