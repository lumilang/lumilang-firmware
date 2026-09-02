#pragma once
/* @req PLG-21
 *
 * There is no scheduler here, and this header is where that is admitted.
 *
 * What there is instead is a *pump*. A plugin that starts a task to do an
 * HTTPS round trip is doing the right thing on the device - the UI task must
 * not block for a second and a half - and the harness keeps that structure
 * untouched: xTaskCreate() returns immediately having run nothing, and the
 * task body runs only when the test says so, one step at a time.
 *
 * That is worth more than running the body inline. plugin_manager's
 * start_fetch() sets its phase to FETCHING and *then* creates the task, so
 * "the fetch is in flight, and here is what the panel shows meanwhile" is a
 * state a test can stand in - which is the state the whole tick()/phase
 * machinery exists for, and the one an inline call would skip over.
 *
 * Exactly one thread runs at a time and control changes hands only at points
 * a person can name: hp_pump(), vTaskDelay(), and the end of a task. So the
 * interleaving is the same on every run, on every machine.
 *
 * What that costs is every bug that exists *because* two things ran at once:
 * a missing volatile, a torn read of a struct written by another task, a
 * priority inversion, a lost wakeup, a stack that was big enough on the
 * host's 8 MB and is not at the 5120 bytes the plugin asked for. Priority is
 * recorded and ignored. A race the device can hit is a race the host will
 * never see, and plugin/host/README.md says so again where it will be read.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/* @req PLG-30
 *
 * esp_system.h, because on the target it arrives here too - through
 * freertos/portmacro.h, which every FreeRTOS.h on every port includes. That
 * is not a convenience, it is load-bearing: panel_wifi.c and panel_ota.c both
 * call esp_restart() and neither includes esp_system.h, so this include is
 * the only reason either of them compiles. Left implicit here, both files
 * would build with an implicit declaration, link against the shim by luck of
 * a matching signature, and be one gcc version away from an error nobody
 * could explain. Written down instead. */
#include "esp_system.h"

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;

#define pdTRUE   1
#define pdFALSE  0
#define pdPASS   1
#define pdFAIL   0

#define portTICK_PERIOD_MS 1
#define portMAX_DELAY      ((TickType_t) 0xffffffffU)
#define pdMS_TO_TICKS(ms)  ((TickType_t) (ms))
#define configMAX_PRIORITIES 25

/* @req PLG-30
 *
 * A spinlock, on a harness where exactly one thread runs at a time.
 *
 * net_console.c guards its ring with one, because on a device the console is
 * written from whichever task answered a control verb and drawn on the LVGL
 * task. Here the baton already guarantees what the spinlock is for - control
 * changes hands only at points a person can name - so entering one is a
 * no-op, and saying that out loud is better than a wrapper that looks like a
 * lock and is not one.
 *
 * What it costs is stated where it will be read: no bug that exists because
 * two things ran at once can fail on this harness, and that includes every
 * bug this spinlock was put there to prevent.
 */
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(mux)  ((void) (mux))
#define portEXIT_CRITICAL(mux)   ((void) (mux))
#define portENTER_CRITICAL_ISR(mux) ((void) (mux))
#define portEXIT_CRITICAL_ISR(mux)  ((void) (mux))
