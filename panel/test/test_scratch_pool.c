/* Where the chip's bundle decoder takes its memory: LVGL's pool, which has no lock, on LVGL's task and no other, else the heap
 * above the reserve. Over the chip's own pool file and decoder, with a pool, a heap, tasks and an inflate of this test's;
 * test_shell_layers.py builds and runs it. @req FMT-31 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "luminode.h"

#define LV_STDLIB_CUSTOM 1
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CUSTOM
#define LV_OS_NONE 0
#define LV_USE_OS LV_OS_NONE
#define CONFIG_PANEL_LVGL_POOL_SIZE 16384
#define LV_ASSERT_MALLOC(block) ((void) (block))

typedef struct {
    size_t total_size, used_cnt, free_cnt, free_size, free_biggest_size, used_pct, frag_pct, max_used;
} lv_mem_monitor_t;
typedef enum { LV_RESULT_INVALID, LV_RESULT_OK } lv_result_t;

typedef char *multi_heap_handle_t;
typedef bool (*walker_t)(void *block, size_t size, int used, void *user);
static int s_pool_calls;
static bool s_pool_full;
static multi_heap_handle_t multi_heap_register(void *memory, size_t size) { (void) size; return memory; }
static void *multi_heap_malloc(multi_heap_handle_t heap, size_t size) { s_pool_calls++; return s_pool_full || size > 8192 ? NULL : heap + 64; }
static void *multi_heap_realloc(multi_heap_handle_t heap, void *block, size_t size) { (void) heap; (void) size; return block; }
static void multi_heap_free(multi_heap_handle_t heap, void *block) { (void) heap; (void) block; s_pool_calls++; }
static size_t multi_heap_get_allocated_size(multi_heap_handle_t heap, void *block) { (void) heap; (void) block; return 16; }
static void multi_heap_walk(multi_heap_handle_t heap, walker_t each, void *user) { (void) heap; (void) each; (void) user; }
static bool multi_heap_check(multi_heap_handle_t heap, bool print) { (void) heap; return !print; }

typedef const char *TaskHandle_t;
static TaskHandle_t s_running;
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return s_running; }

/* The ROM's inflate: one letter, of a decoder small enough for this pool. */
typedef struct { unsigned m_dist; size_t m_dist_from_out_buf_start; } tinfl_decompressor;
typedef enum { TINFL_STATUS_DONE, TINFL_STATUS_HAS_MORE_OUTPUT } tinfl_status;
enum { TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF = 4, PSA_SUCCESS = 0, PSA_ALG_SHA_256 = 0 };
#define tinfl_init(decoder) memset(decoder, 0, sizeof *(decoder))
static tinfl_status tinfl_decompress(tinfl_decompressor *decoder, const uint8_t *in, size_t *in_size, uint8_t *start, uint8_t *out,
                                     size_t *out_size, int flags)
{
    (void) decoder; (void) in; (void) start; (void) flags;
    *out = 'x';
    *in_size = *out_size = 1;
    return TINFL_STATUS_DONE;
}
static int psa_hash_compute(int algorithm, const void *data, size_t size, uint8_t *out, size_t room, size_t *made)
{
    (void) algorithm; (void) data; (void) size; (void) out; (void) room; (void) made;
    return PSA_SUCCESS;
}

static int s_checked, s_unchecked;
static bool s_heap_full;
void *luminode_mem(void *old, size_t size, bool checked)
{
    *(checked ? &s_checked : &s_unchecked) += 1;
    return s_heap_full ? NULL : realloc(old, size);
}

#include "../main/lvhook/lv_mem_core_multi_heap.c"
#include "../../lumilang-engine/lumilang/ports/esp-idf/lumibundle_esp.c"

static int s_failures;

static void check(const char *what, bool held)
{
    printf("  %s  %s\n", held ? "ok  " : "FAIL", what);
    s_failures += !held;
}

static bool one_letter(void *context, const char *text, size_t length)
{
    (void) context;
    return length == 1 && text[0] == 'x';
}

/* One entry poured by `task`; the calls it made to the pool and the heap are counted anew. */
static long pour_on(TaskHandle_t task)
{
    s_running = task;
    s_pool_calls = s_checked = s_unchecked = 0;
    return lumibundle_port_ops()->inflate(NULL, 1, "", 1, one_letter, NULL);
}

int main(void)
{
    lv_mem_init();
    check("before LVGL's task exists the heap above the reserve lends", pour_on("main") == 1 && !s_pool_calls && s_checked == 1);
    panel_lvgl_task = (void *) "lvgl";
    check("another task never touches the pool", pour_on("mqtt") == 1 && !s_pool_calls && s_checked == 1);
    check("LVGL's task borrows from the pool and gives it back", pour_on(panel_lvgl_task) == 1 && s_pool_calls == 2 && !s_checked);
    s_pool_full = true;
    check("with the pool full it takes the heap above the reserve", pour_on(panel_lvgl_task) == 1 && s_pool_calls == 1 && s_checked == 1);
    s_heap_full = true;
    check("with neither, the answer is no room", pour_on(panel_lvgl_task) == -LUMIBUNDLE_ERR_SPACE && !s_unchecked);
    printf("scratch pool: %d failure(s)\n", s_failures);
    return s_failures != 0;
}
