/* @req PLG-21
 *
 * The four pieces of ESP-IDF a plugin's logic actually touches, on a host:
 * an error-name table, a log level, a clock and a random source. Each one is
 * a place the host differs from the board, and each one is small enough that
 * the difference is visible in a page rather than buried in a port layer.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* ------------------------------------------------------------------ errors */

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                     return "ESP_OK";
    case ESP_FAIL:                   return "ESP_FAIL";
    case ESP_ERR_NO_MEM:             return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:      return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:       return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:          return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:      return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT:            return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE:   return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_INVALID_CRC:        return "ESP_ERR_INVALID_CRC";
    case ESP_ERR_INVALID_VERSION:    return "ESP_ERR_INVALID_VERSION";
    case ESP_ERR_INVALID_MAC:        return "ESP_ERR_INVALID_MAC";
    case ESP_ERR_NOT_FINISHED:       return "ESP_ERR_NOT_FINISHED";
    case ESP_ERR_NOT_ALLOWED:        return "ESP_ERR_NOT_ALLOWED";
    default:                         break;
    }
    /* IDF answers "UNKNOWN ERROR" for a code it has no name for, and a test
     * that prints an error should get the same word here. */
    return "UNKNOWN ERROR";
}

/* --------------------------------------------------------------- log level */

esp_log_level_t host_log_level = ESP_LOG_WARN;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void) tag;                       /* per-tag levels are not modelled */
    host_log_level = level;
}

/* ------------------------------------------------------------------- clock */

static int64_t s_now_us;

int64_t esp_timer_get_time(void) { return s_now_us; }
void host_clock_set_us(int64_t us) { s_now_us = us; }
void host_clock_advance_us(int64_t us) { s_now_us += us; }

/* ------------------------------------------------------------------ random */

/* xorshift32. Not entropy, and nothing here pretends otherwise; what it buys
 * is a run id that is the same on every run so a test can assert on it. */
static uint32_t s_rng = 0x2545f491u;

void host_random_seed(uint32_t seed) { s_rng = seed ? seed : 1u; }

uint32_t esp_random(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* ------------------------------------------------------------------- tasks */

static uint32_t s_max_stack;
static char     s_last_name[32];

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    (void) prio;
    if (stack > s_max_stack) s_max_stack = stack;
    snprintf(s_last_name, sizeof(s_last_name), "%s", name ? name : "");
    if (out) *out = NULL;
    if (!fn) return pdFAIL;
    fn(arg);                          /* now, here, to completion */
    return pdPASS;
}

void vTaskDelay(TickType_t ticks) { (void) ticks; }
void vTaskDelete(TaskHandle_t t)  { (void) t; }

uint32_t    host_task_max_stack(void) { return s_max_stack; }
const char *host_task_last_name(void) { return s_last_name; }
void        host_task_reset(void)     { s_max_stack = 0; s_last_name[0] = '\0'; }

/* ------------------------------------------------------------------ queues */

struct host_queue {
    unsigned char *buf;
    UBaseType_t    len, item, count, head;
};

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    if (!length || !item_size) return NULL;
    struct host_queue *q = calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->buf = calloc(length, item_size);
    if (!q->buf) { free(q); return NULL; }
    q->len = length;
    q->item = item_size;
    return q;
}

void vQueueDelete(QueueHandle_t q)
{
    if (!q) return;
    free(q->buf);
    free(q);
}

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    (void) wait;                      /* nothing can drain it while we block */
    if (!q || !item || q->count == q->len) return pdFALSE;
    UBaseType_t slot = (q->head + q->count) % q->len;
    memcpy(q->buf + (size_t) slot * q->item, item, q->item);
    q->count++;
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *out, TickType_t wait)
{
    (void) wait;                      /* nothing can fill it while we block */
    if (!q || !out || q->count == 0) return pdFALSE;
    memcpy(out, q->buf + (size_t) q->head * q->item, q->item);
    q->head = (q->head + 1) % q->len;
    q->count--;
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return q ? q->count : 0; }

/* -------------------------------------------------------------- semaphores */

struct host_sem { int depth; };

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return calloc(1, sizeof(struct host_sem));
}

void vSemaphoreDelete(SemaphoreHandle_t s) { free(s); }

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    (void) wait;
    if (!s) return pdFALSE;
    s->depth++;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (!s || s->depth == 0) return pdFALSE;
    s->depth--;
    return pdTRUE;
}

int host_sem_depth(SemaphoreHandle_t s) { return s ? s->depth : 0; }
