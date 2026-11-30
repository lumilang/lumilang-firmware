/* @req PLG-62
 *
 * The device's own cap_wasm.c over the real WAMR interpreter: cap_wasm_host() called three times in one process,
 * with three tables of three sizes. Each call leaves only its own table in the runtime, so a module importing a
 * name that only an earlier table carried does not link. Built and run by test_cap_wasm_dynamic_hosts.py under
 * the sanitizers; the IDF calls cap_wasm.c makes are defined below.
 *
 * usage: wasm_dynamic_hosts
 */
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "wasm_export.h"

esp_log_level_t host_log_level = ESP_LOG_WARN;

/* The host's WAMR is built without WASM_MEM_ALLOC_WITH_USAGE, which cap_wasm.c's allocator takes, so the runtime
 * gets the system's instead and the two heap calls below are linked but never made. */
__typeof__(wasm_runtime_full_init) __real_wasm_runtime_full_init, __wrap_wasm_runtime_full_init;   // namecheck: ok ld's --wrap names

bool __wrap_wasm_runtime_full_init(RuntimeInitArgs *arguments)   // namecheck: ok ld's --wrap
{
    arguments->mem_alloc_type = Alloc_With_System_Allocator;
    return __real_wasm_runtime_full_init(arguments);
}

void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps)   // namecheck: ok ESP-IDF's name
{
    (void) alignment, (void) size, (void) caps;
    return NULL;
}

size_t heap_caps_get_allocated_size(void *block)
{
    (void) block;
    return 0;
}

size_t esp_get_free_heap_size(void) { return 0; }
int64_t esp_timer_get_time(void) { return 0; }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return NULL; }   /* the worker names itself to the stack watch, absent here */

struct host_sem { sem_t count; };   // namecheck: ok freertos/semphr.h's type in the host shim

static SemaphoreHandle_t semaphore(unsigned initial)
{
    SemaphoreHandle_t made = calloc(1, sizeof *made);
    if (made) sem_init(&made->count, 0, initial);
    return made;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void) { return semaphore(0); }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return semaphore(1); }
BaseType_t xSemaphoreGive(SemaphoreHandle_t held) { return sem_post(&held->count) == 0; }

BaseType_t xSemaphoreTake(SemaphoreHandle_t held, TickType_t wait)
{
    (void) wait;
    return sem_wait(&held->count) == 0;
}

static int s_bad;

static void ok(const char *what, int cond)
{
    printf("%s  %s\n", cond ? "ok  " : "FAIL", what);
    s_bad += !cond;
}

/* Whether a module whose one import is env.`name`, () -> (), links against what is registered. */
static bool links(const char *name)
{
    uint8_t bytes[64] = { 0, 'a', 's', 'm', 1, 0, 0, 0,   1, 4, 1, 0x60, 0, 0,   2, 0, 1, 3, 'e', 'n', 'v' };
    size_t at = 21, length = strlen(name);
    bytes[at++] = (uint8_t) length;
    memcpy(bytes + at, name, length);
    at += length;
    bytes[at++] = 0;   /* a function */
    bytes[at++] = 0;   /* of type 0 */
    bytes[15] = (uint8_t) (at - 16);

    char error[128] = "";
    wasm_module_t module = wasm_runtime_load(bytes, (uint32_t) at, error, sizeof error);
    if (!module) {
        printf("FAIL  a module importing %s does not load: %s\n", name, error);
        s_bad++;
        return false;
    }
    wasm_import_t import;
    memset(&import, 0, sizeof import);
    wasm_runtime_get_import_type(module, 0, &import);
    wasm_runtime_unload(module);
    return import.linked;
}

static void dummy(void) {}

/* CAP_WASM_MAX_HOSTS + 6: comfortably over the design threshold without
 * hard-coding a number that would drift the moment cap_wasm.h's changes. */
#define BIG_N (CAP_WASM_MAX_HOSTS + 6)
static char             s_names[BIG_N][8];
static cap_wasm_host_t  s_big[BIG_N];

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);   /* a crash must not take the checks before it with it */
    cap_wasm_host_t small1[2] = {
        { "h_a", CAP_WASM_HOST_V, (void *) dummy },
        { "h_b", CAP_WASM_HOST_V, (void *) dummy },
    };
    ok("a small table registers ok", cap_wasm_host(small1, 2) == ESP_OK);
    ok("its names link", links("h_a") && links("h_b"));

    for (int index = 0; index < BIG_N; index++) {
        snprintf(s_names[index], sizeof(s_names[index]), "big%02d", index);
        s_big[index].name = s_names[index];
        s_big[index].kind = CAP_WASM_HOST_V;
        s_big[index].fn   = (void *) dummy;
    }

    /* The warning itself lands on this process's real stderr - the Python
     * driver already captures that (subprocess.run(..., capture_output=True))
     * and checks it against the two numbers printed here, so there is no
     * need to duplicate stderr-capture in C to read it back. */
    printf("expect the warning to name %d and %d\n", BIG_N, CAP_WASM_MAX_HOSTS);
    ok("a table over CAP_WASM_MAX_HOSTS is NOT refused",
       cap_wasm_host(s_big, BIG_N) == ESP_OK);
    ok("its names link", links("big00"));
    ok("and a name only the first table carried no longer does", !links("h_a"));

    cap_wasm_host_t small2[1] = { { "h_c", CAP_WASM_HOST_V, (void *) dummy } };
    ok("registering a third, different-sized table afterwards still works",
       cap_wasm_host(small2, 1) == ESP_OK);
    ok("only its names link", links("h_c") && !links("big00") && !links("h_b"));

    ok("a NULL table is still refused, unchanged", cap_wasm_host(NULL, 3) == ESP_ERR_INVALID_ARG);

    printf("%d check(s) failing\n", s_bad);
    return s_bad ? 1 : 0;
}
