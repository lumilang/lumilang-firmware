#pragma once
/* @req PLG-21 An empty queue parks its receiver until a send or the deadline; a pdFALSE at once would spin a worker. */
#include <stddef.h>

#include "freertos/FreeRTOS.h"

typedef struct host_queue *QueueHandle_t;

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size);
void          vQueueDelete(QueueHandle_t q);

/* pdTRUE when the item was stored, pdFALSE when the queue stayed full for as
 * long as `wait` allowed. */
BaseType_t    xQueueSend(QueueHandle_t q, const void *item, TickType_t wait);
/* pdTRUE when an item was copied out, pdFALSE when none arrived within
 * `wait`. Parked while it waits. */
BaseType_t    xQueueReceive(QueueHandle_t q, void *out, TickType_t wait);
UBaseType_t   uxQueueMessagesWaiting(QueueHandle_t q);
