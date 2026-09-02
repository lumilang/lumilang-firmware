/* @req PLG-21
 *
 * The pieces of ESP-IDF a plugin's logic touches that are not capabilities:
 * an error-name table, a log level, a clock and a random source. Each one is
 * a place the host differs from the board, and each is small enough that the
 * difference is visible in a page rather than buried in a port layer.
 *
 * Tasks used to be here too. They are now host_tasks.c, because modelling
 * them properly took a scheduler.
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
#include "freertos/task.h"        /* for host_task_yield(); see the queue */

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
    /* esp_http_client's base. A plugin that distinguishes "could not connect"
     * from "the store sent nonsense" is reading these, so a double that can
     * inject one has to be able to name it. */
    case 0x7000:                     return "ESP_ERR_HTTP_BASE";
    case 0x7001:                     return "ESP_ERR_HTTP_MAX_REDIRECT";
    case 0x7002:                     return "ESP_ERR_HTTP_CONNECT";
    case 0x7003:                     return "ESP_ERR_HTTP_WRITE_DATA";
    case 0x7004:                     return "ESP_ERR_HTTP_FETCH_HEADER";
    case 0x7005:                     return "ESP_ERR_HTTP_INVALID_TRANSPORT";
    case 0x7006:                     return "ESP_ERR_HTTP_CONNECTING";
    case 0x7007:                     return "ESP_ERR_HTTP_EAGAIN";
    default:                         break;
    }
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

/* A blocking wait, spelled the only way this harness can spell one: give the
 * baton back and look again when it comes round. Returns false once the
 * caller has waited as long as it asked to, or at once when the caller is not
 * a task and so has nothing to yield to. See task.h on host_task_yield(). */
static bool queue_wait(TickType_t wait, int64_t *deadline_us)
{
    if (wait == 0) return false;
    if (wait != portMAX_DELAY) {
        if (*deadline_us < 0) {
            *deadline_us = esp_timer_get_time() + (int64_t) wait * 1000;
        } else if (esp_timer_get_time() >= *deadline_us) {
            return false;
        }
    }
    return host_task_yield();
}

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    if (!q || !item) return pdFALSE;
    int64_t deadline_us = -1;
    while (q->count == q->len) {
        if (!queue_wait(wait, &deadline_us)) return pdFALSE;
    }
    UBaseType_t slot = (q->head + q->count) % q->len;
    memcpy(q->buf + (size_t) slot * q->item, item, q->item);
    q->count++;
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *out, TickType_t wait)
{
    if (!q || !out) return pdFALSE;
    int64_t deadline_us = -1;
    while (q->count == 0) {
        if (!queue_wait(wait, &deadline_us)) return pdFALSE;
    }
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
    (void) wait;                      /* a take never has to wait: see semphr.h */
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
