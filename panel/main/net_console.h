#pragma once
/*
 * The console strip: what is happening on the network, on the panel, while it
 * happens.
 *
 * Core rather than a plugin, and deliberately so. NET-3 asks that a person
 * standing at the panel can see the device being used to work a network - who
 * is connected and what is running. A plugin cannot carry that: apps are
 * swapped, and an app that could replace the console could remove it, which
 * is precisely the property the requirement exists to prevent. So it lives on
 * LVGL's top layer, above whatever view is showing, and no plugin can reach
 * it.
 */
/* @req NET-3 */
#include <stdbool.h>
#include <stdint.h>

/* Append a line. Safe from any task: the text is copied into a ring and the
 * screen is touched later, on the LVGL task. */
void net_console_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Called from the LVGL task between lv_timer_handler() calls. */
void net_console_service(uint32_t now_ms);
