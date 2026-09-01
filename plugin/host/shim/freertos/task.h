#pragma once
/* @req PLG-21 */
#include "freertos/FreeRTOS.h"

typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);

/* Runs `fn` immediately, on this stack, to completion. See FreeRTOS.h for
 * what that buys and what it costs. `stack` is recorded rather than honoured:
 * plugin/host/harness.py prints the largest stack any plugin asked for so the
 * number is at least visible, but nothing here enforces it. */
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, UBaseType_t prio, TaskHandle_t *out);

/* A no-op. Nothing else is running, so there is nothing to yield to; a delay
 * that actually slept would only make the harness slower without making it
 * more like the device. */
void vTaskDelay(TickType_t ticks);
void vTaskDelete(TaskHandle_t t);

/* What the last xTaskCreate asked for, so a harness run can report it. */
uint32_t host_task_max_stack(void);
const char *host_task_last_name(void);
void host_task_reset(void);
