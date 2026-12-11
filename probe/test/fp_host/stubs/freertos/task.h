#pragma once
#include "FreeRTOS.h"
typedef void *TaskHandle_t;
static inline BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg,
                                     UBaseType_t prio, TaskHandle_t *out)
{
    (void) name; (void) stack; (void) prio; (void) out;
    fn(arg);
    return pdPASS;
}
static inline void vTaskDelete(TaskHandle_t t)
{
    (void) t;
}
