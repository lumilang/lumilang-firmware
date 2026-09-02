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
#define portMAX_DELAY ((TickType_t) 0xffffffffU)
