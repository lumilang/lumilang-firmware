#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * The event loop, as much of it as panel/main uses.
 *
 * Copied from components/esp_event/include/esp_event.h and esp_event_base.h.
 * `esp_event_base_t` is a `const char *` there, which is why WIFI_EVENT and
 * IP_EVENT can be compared with == : they are addresses of string constants,
 * not enum values, and panel_wifi.c's dispatch depends on that identity.
 *
 * On a device the default loop owns a task and calls handlers on it. The
 * double keeps that shape - handlers run on a task, not inside the call that
 * posted the event - because a handler may wait, and one invoked
 * inline from the poster would delay whoever posted instead.
 */
#include "esp_err.h"

typedef const char *esp_event_base_t;
typedef void *esp_event_handler_instance_t;
typedef void (*esp_event_handler_t)(void *event_handler_arg,
                                    esp_event_base_t event_base,
                                    int32_t event_id, void *event_data);

#define ESP_EVENT_ANY_ID   (-1)
#define ESP_EVENT_ANY_BASE NULL
#define ESP_EVENT_DEFINE_BASE(id) esp_event_base_t const id = #id

esp_err_t esp_event_loop_create_default(void);
/* The double carries no data with a post. */
esp_err_t esp_event_post(esp_event_base_t event_base, int32_t event_id, const void *event_data, size_t event_data_size,
                         uint32_t ticks_to_wait);
esp_err_t esp_event_handler_instance_register(esp_event_base_t event_base,
                                              int32_t event_id,
                                              esp_event_handler_t event_handler,
                                              void *event_handler_arg,
                                              esp_event_handler_instance_t *instance);
