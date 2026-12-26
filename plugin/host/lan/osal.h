#pragma once
/* @req PLG-186 - esp_http_server's port layer over pthreads (its own is src/port/esp32/osal.h). */
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

#include "esp_timer.h"

#define OS_SUCCESS ESP_OK
#define OS_FAIL    ESP_FAIL

typedef pthread_t othread_t;

typedef struct { void (*run)(void *); void *argument; } httpd_os_start_t;

static inline void *httpd_os_trampoline(void *start)
{
    httpd_os_start_t started = *(httpd_os_start_t *) start;
    free(start);
    started.run(started.argument);
    return NULL;
}

static inline int httpd_os_thread_create(othread_t *thread, const char *name, uint16_t stacksize, int prio,
                                         void (*thread_routine)(void *arg), void *arg, BaseType_t core_id, uint32_t caps)
{
    (void) name; (void) stacksize; (void) prio; (void) core_id; (void) caps;
    httpd_os_start_t *start = malloc(sizeof *start);
    if (!start) return OS_FAIL;
    *start = (httpd_os_start_t) { thread_routine, arg };
    if (pthread_create(thread, NULL, httpd_os_trampoline, start)) {
        free(start);
        return OS_FAIL;
    }
    pthread_detach(*thread);
    return OS_SUCCESS;
}

static inline void httpd_os_thread_delete(void) { pthread_exit(NULL); }
static inline void httpd_os_thread_sleep(int msecs) { usleep((useconds_t) msecs * 1000); }
static inline othread_t httpd_os_thread_handle(void) { return pthread_self(); }
