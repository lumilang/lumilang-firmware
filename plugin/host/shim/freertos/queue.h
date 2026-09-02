#pragma once
/* @req PLG-21
 *
 * A queue between two things that never run at the same instant.
 *
 * On the device this carries commands from the UI task to a plugin's worker.
 * Here the worker is a real task that the test pumps (see FreeRTOS.h), so a
 * send puts an item in a buffer and the worker takes it out the next time the
 * baton reaches it. That is enough to make a plugin's *decision* to enqueue
 * testable - which command, with which argument, and whether it was refused
 * because the queue was full - and it is not a scheduler.
 *
 * A receive on an empty queue *blocks*, by handing the baton back through
 * host_task_yield() and looking again when it returns. It used to answer
 * pdFALSE at once, on the reasoning that nothing could arrive while the
 * caller was blocked because the only thing that could put it there was the
 * caller. That stopped being true when tasks stopped running inline: the
 * ordinary worker
 *
 *     for (;;) { xQueueReceive(q, &cmd, portMAX_DELAY); handle(cmd); }
 *
 * became a spin that never yields and the pump never got the baton back. A
 * caller that is not a task still gets pdFALSE at once - it has nothing to
 * yield to - and so does one whose timeout has run out against the harness
 * clock.
 */
#include <stddef.h>

#include "freertos/FreeRTOS.h"

typedef struct host_queue *QueueHandle_t;

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size);
void          vQueueDelete(QueueHandle_t q);

/* pdTRUE when the item was stored, pdFALSE when the queue stayed full for as
 * long as `wait` allowed. */
BaseType_t    xQueueSend(QueueHandle_t q, const void *item, TickType_t wait);
/* pdTRUE when an item was copied out, pdFALSE when none arrived within
 * `wait`. Yields to the pump while it waits. */
BaseType_t    xQueueReceive(QueueHandle_t q, void *out, TickType_t wait);
UBaseType_t   uxQueueMessagesWaiting(QueueHandle_t q);
