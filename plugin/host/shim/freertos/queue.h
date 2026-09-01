#pragma once
/* @req PLG-21
 *
 * A queue between two things that are not running at once.
 *
 * On the device this carries commands from the UI task to a plugin's worker.
 * Here there is no worker running concurrently (see FreeRTOS.h), so a send
 * puts an item in a buffer and nothing takes it out until the plugin's own
 * code gets round to receiving. That is enough to make a plugin's *decision*
 * to enqueue testable - which command, with which argument, and whether it
 * was refused because the queue was full - and it is not a scheduler.
 *
 * A receive on an empty queue returns pdFALSE immediately whatever the
 * timeout says. Nothing can arrive while the caller is blocked, because the
 * only thing that could put it there is the caller.
 */
#include <stddef.h>

#include "freertos/FreeRTOS.h"

typedef struct host_queue *QueueHandle_t;

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size);
void          vQueueDelete(QueueHandle_t q);

/* pdTRUE when the item was stored, pdFALSE when the queue is full. */
BaseType_t    xQueueSend(QueueHandle_t q, const void *item, TickType_t wait);
/* pdTRUE when an item was copied out, pdFALSE when there was none. */
BaseType_t    xQueueReceive(QueueHandle_t q, void *out, TickType_t wait);
UBaseType_t   uxQueueMessagesWaiting(QueueHandle_t q);
