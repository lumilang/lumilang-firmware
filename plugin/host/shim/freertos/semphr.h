#pragma once
/* @req PLG-30
 *
 * A binary semaphore over the baton.
 *
 * panel_setup.c waits on one for a configuration to arrive on the console,
 * with a timeout measured in seconds. Both halves of that matter here and
 * neither is a scheduler: taking one from a *task* has to give the baton back
 * so the thing that would give the semaphore can run, and taking one from the
 * thread that is driving the harness has nothing to yield to - nothing can
 * arrive while the driver is inside the call - so the only true answer is to
 * move the clock to the end of the timeout and report that nothing came.
 *
 * That asymmetry is real and is the reason this is not a mutex wrapper. See
 * freertos/task.h for the same argument about blocking shims generally.
 */
#include "freertos/FreeRTOS.h"

typedef struct host_sem *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateBinary(void);
BaseType_t        xSemaphoreGive(SemaphoreHandle_t sem);
BaseType_t        xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks_to_wait);
void              vSemaphoreDelete(SemaphoreHandle_t sem);
