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
#include "nvs.h"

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

/* --------------------------------------------------------------------- nvs */

#define NVS_MAX_ENT 64
#define NVS_MAX_VAL 256

static struct {
    char          ns[20];
    char          key[20];
    unsigned char val[NVS_MAX_VAL];
    size_t        len;
    int           used;
} s_nvs[NVS_MAX_ENT];

/* A handle is an index into the namespace table plus one, so 0 is never a
 * valid handle and a plugin that uses an unopened one gets a miss. */
static char s_nvs_ns[16][20];
static int  s_nvs_nns;

void host_nvs_reset(void)
{
    memset(s_nvs, 0, sizeof(s_nvs));
    memset(s_nvs_ns, 0, sizeof(s_nvs_ns));
    s_nvs_nns = 0;
}

static const char *ns_of(nvs_handle_t h)
{
    if (h == 0 || h > (nvs_handle_t) s_nvs_nns) return NULL;
    return s_nvs_ns[h - 1];
}

esp_err_t nvs_open(const char *namespace_name, nvs_open_mode_t open_mode,
                   nvs_handle_t *out_handle)
{
    (void) open_mode;
    if (!namespace_name || !out_handle) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < s_nvs_nns; i++) {
        if (!strcmp(s_nvs_ns[i], namespace_name)) {
            *out_handle = (nvs_handle_t) (i + 1);
            return ESP_OK;
        }
    }
    if (s_nvs_nns >= 16) return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    snprintf(s_nvs_ns[s_nvs_nns], sizeof(s_nvs_ns[0]), "%s", namespace_name);
    s_nvs_nns++;
    *out_handle = (nvs_handle_t) s_nvs_nns;
    return ESP_OK;
}

void      nvs_close(nvs_handle_t handle)  { (void) handle; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void) handle; return ESP_OK; }

static int find(nvs_handle_t h, const char *key)
{
    const char *ns = ns_of(h);
    if (!ns || !key) return -1;
    for (int i = 0; i < NVS_MAX_ENT; i++) {
        if (s_nvs[i].used && !strcmp(s_nvs[i].ns, ns) && !strcmp(s_nvs[i].key, key)) {
            return i;
        }
    }
    return -1;
}

static esp_err_t put(nvs_handle_t h, const char *key, const void *v, size_t len)
{
    const char *ns = ns_of(h);
    if (!ns || !key || !v) return ESP_ERR_INVALID_ARG;
    if (len > NVS_MAX_VAL) return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    int i = find(h, key);
    if (i < 0) {
        for (i = 0; i < NVS_MAX_ENT && s_nvs[i].used; i++) { }
        if (i == NVS_MAX_ENT) return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
        s_nvs[i].used = 1;
        snprintf(s_nvs[i].ns, sizeof(s_nvs[i].ns), "%s", ns);
        snprintf(s_nvs[i].key, sizeof(s_nvs[i].key), "%s", key);
    }
    memcpy(s_nvs[i].val, v, len);
    s_nvs[i].len = len;
    return ESP_OK;
}

static esp_err_t get(nvs_handle_t h, const char *key, void *out, size_t want)
{
    int i = find(h, key);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    if (s_nvs[i].len != want) return ESP_ERR_NVS_NOT_FOUND;
    memcpy(out, s_nvs[i].val, want);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    int i = find(handle, key);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    s_nvs[i].used = 0;
    return ESP_OK;
}

esp_err_t nvs_get_u16(nvs_handle_t h, const char *key, uint16_t *out)
{
    return out ? get(h, key, out, sizeof(*out)) : ESP_ERR_INVALID_ARG;
}
esp_err_t nvs_set_u16(nvs_handle_t h, const char *key, uint16_t v)
{
    return put(h, key, &v, sizeof(v));
}
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    return out ? get(h, key, out, sizeof(*out)) : ESP_ERR_INVALID_ARG;
}
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t v)
{
    return put(h, key, &v, sizeof(v));
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    if (!len) return ESP_ERR_INVALID_ARG;
    int i = find(h, key);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    if (!out) { *len = s_nvs[i].len; return ESP_OK; }   /* the sizing call */
    if (*len < s_nvs[i].len) return ESP_ERR_INVALID_SIZE;
    memcpy(out, s_nvs[i].val, s_nvs[i].len);
    *len = s_nvs[i].len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *v, size_t len)
{
    return put(h, key, v, len);
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    return nvs_get_blob(h, key, out, len);
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *v)
{
    return v ? put(h, key, v, strlen(v) + 1) : ESP_ERR_INVALID_ARG;
}
