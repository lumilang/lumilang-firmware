#pragma once
/* @req PLG-21
 *
 * A mutex with nothing to exclude.
 *
 * One thread runs here, so a take always succeeds and a give always returns.
 * The lock is still counted, which buys one real check and only one: a give
 * without a matching take, or a plugin that leaves the lock held across a
 * call that draws, shows up as a count that is not zero. Everything a mutex
 * actually exists for - two tasks in the same critical section, a torn read,
 * a priority inversion - cannot happen here and is the emulator's job.
 */
#include "freertos/FreeRTOS.h"

typedef struct host_sem *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex(void);
void              vSemaphoreDelete(SemaphoreHandle_t s);
BaseType_t        xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait);
BaseType_t        xSemaphoreGive(SemaphoreHandle_t s);

/* How deep the lock is held right now; 0 between operations in a plugin that
 * balances its takes and gives. */
int host_sem_depth(SemaphoreHandle_t s);
