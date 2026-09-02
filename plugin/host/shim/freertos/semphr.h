#pragma once
/* @req PLG-21
 * @req PLG-30
 *
 * Two semaphores, because the tree uses one for each of the two things the
 * name covers, and they behave differently on a harness with one thread.
 *
 * A MUTEX has nothing to exclude. One thread runs here, so a take always
 * succeeds and a give always returns. The lock is still counted, which buys
 * one real check and only one: a give without a matching take, or a plugin
 * that leaves the lock held across a call that draws, shows up as a count
 * that is not zero. Everything a mutex actually exists for - two tasks in the
 * same critical section, a torn read, a priority inversion - cannot happen
 * here and is the emulator's job.
 *
 * A BINARY semaphore is a wait, and a wait is real even here. panel_setup.c
 * waits on one for a configuration to arrive on the console with a timeout in
 * seconds; sonos-remote waits on one to be woken before its poll interval is
 * up. Both halves matter and neither is a scheduler: taking one from a *task*
 * has to give the baton back so the thing that would give the semaphore can
 * run, and taking one from the thread driving the harness has nothing to
 * yield to - nothing can arrive while the driver is inside the call - so the
 * only true answer is to move the clock to the end of the timeout and report
 * that nothing came.
 *
 * That asymmetry is why this is not one implementation with a flag bolted on.
 * See freertos/task.h for the same argument about blocking shims generally.
 *
 * Worth knowing before comparing this file to ESP-IDF's: on the device these
 * are macros over the queue API, not functions. FreeRTOS has no
 * xSemaphoreTake symbol to link against - it has xQueueSemaphoreTake and a
 * #define. So the strongest true statement available is that the names exist
 * there and mean what this file says they mean; the shapes are not comparable
 * because one side is not code.
 */
#include "freertos/FreeRTOS.h"

typedef struct host_sem *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
void              vSemaphoreDelete(SemaphoreHandle_t s);
BaseType_t        xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait);
BaseType_t        xSemaphoreGive(SemaphoreHandle_t s);

/* How deep a mutex is held right now; 0 between operations in a plugin that
 * balances its takes and gives, and always 0 for a binary semaphore. */
int host_sem_depth(SemaphoreHandle_t s);
