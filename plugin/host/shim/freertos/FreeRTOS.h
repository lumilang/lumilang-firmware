#pragma once
/* @req PLG-21
 *
 * There is no scheduler here, and this header is where that is admitted.
 *
 * A plugin that starts a task to do an HTTPS round trip is doing the right
 * thing on the device - the UI task must not block for a second and a half -
 * but on the host xTaskCreate() below runs the task body to completion before
 * it returns. That makes the harness deterministic and it makes the fetch's
 * *result* testable, which is what a plugin's logic test is for.
 *
 * What it costs is every bug that only exists because two things ran at once:
 * a missing volatile, a torn read of a struct written by another task, a
 * priority inversion, a stack that was big enough on the host's 8 MB and is
 * not on the 5120 bytes the plugin asked for. None of those can fail here.
 * They are the emulator's job, and plugin/host/README.md lists them.
 */
#include <stdint.h>
#include <stdbool.h>

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;

#define pdTRUE   1
#define pdFALSE  0
#define pdPASS   1
#define pdFAIL   0

#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms)  ((TickType_t) (ms))
#define configMAX_PRIORITIES 25
#define portMAX_DELAY ((TickType_t) 0xffffffffU)
