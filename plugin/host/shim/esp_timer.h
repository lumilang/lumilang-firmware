#pragma once
/* @req PLG-21
 *
 * A clock the test owns.
 *
 * Not the host's wall clock. A plugin that stamps an audit record with
 * esp_timer_get_time() produces output a test wants to assert on byte for
 * byte, and a real clock makes that output different on every run - which
 * ends with the assertion being weakened to "contains a number" and the
 * timestamp never being checked again.
 *
 * So it starts at zero and does not move unless something moves it:
 * host_clock_advance_us() from a test, or the render loop's tick.
 */
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

int64_t esp_timer_get_time(void);

/* @mirrors esp_timer.h: one-shot and periodic timers. Due callbacks run from
 * host_task_pump(), between task turns. */
typedef struct esp_timer *esp_timer_handle_t;
typedef void (*esp_timer_cb_t)(void *arg);
typedef struct {
    esp_timer_cb_t callback;
    void          *arg;
    int            dispatch_method;
    const char    *name;
    bool           skip_unhandled_events;
} esp_timer_create_args_t;

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t timeout_us);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t period_us);
esp_err_t esp_timer_stop(esp_timer_handle_t t);
esp_err_t esp_timer_delete(esp_timer_handle_t t);

void host_clock_set_us(int64_t us);
void host_clock_advance_us(int64_t us);
void host_clock_live(void);   /* the machine's own clock from here on */
