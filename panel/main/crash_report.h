#pragma once
/* @req DEV-21 - the last fault, kept across the reset in RTC memory and said once the panel is online. */
#include <stdbool.h>
#include <stddef.h>

/* At the top of app_main: validates the record and prints it on the console. */
void crash_report_init(void);

/* Writes ,"fault":{...} at out when this boot followed a fault; returns the bytes written, 0 if none or no room. */
size_t crash_report_health(char *out, size_t n);

/* Sends "fault: {...}" through `send` if a fault is unreported, and marks it reported when `send` accepts it. */
void crash_report_publish(bool (*send)(const char *line));

/* Restarts the panel on purpose and keeps `cause` in the record, reported as a fault's is with kind "restart"
 * (DEV-41); the reset reason stays a software restart, so it is no crash. Does not return. */
void crash_report_restart(const char *cause) __attribute__((noreturn));
