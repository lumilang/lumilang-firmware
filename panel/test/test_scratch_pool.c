/* Who may borrow from LVGL's pool, which has no lock: the task that said it is LVGL's, and no other. Over the chip's own
 * pool file, with a pool and tasks of this test's; test_shell_layers.py builds and runs it. @req FMT-31 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LV_STDLIB_CUSTOM 1
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CUSTOM
#define LV_OS_NONE 0
#define LV_USE_OS LV_OS_NONE
#define CONFIG_PANEL_LVGL_POOL_SIZE 4096
#define LV_ASSERT_MALLOC(block) ((void) (block))

typedef struct {
    size_t total_size, used_cnt, free_cnt, free_size, free_biggest_size, used_pct, frag_pct, max_used;
} lv_mem_monitor_t;
typedef enum { LV_RESULT_INVALID, LV_RESULT_OK } lv_result_t;

typedef char *multi_heap_handle_t;
typedef bool (*walker_t)(void *block, size_t size, int used, void *user);
static int s_pool_calls;
static multi_heap_handle_t multi_heap_register(void *memory, size_t size) { (void) size; return memory; }
static void *multi_heap_malloc(multi_heap_handle_t heap, size_t size) { s_pool_calls++; return size < 2048 ? heap + 64 : NULL; }
static void *multi_heap_realloc(multi_heap_handle_t heap, void *block, size_t size) { (void) heap; (void) size; return block; }
static void multi_heap_free(multi_heap_handle_t heap, void *block) { (void) heap; (void) block; s_pool_calls++; }
static size_t multi_heap_get_allocated_size(multi_heap_handle_t heap, void *block) { (void) heap; (void) block; return 16; }
static void multi_heap_walk(multi_heap_handle_t heap, walker_t each, void *user) { (void) heap; (void) each; (void) user; }
static bool multi_heap_check(multi_heap_handle_t heap, bool print) { (void) heap; return !print; }

typedef const char *TaskHandle_t;
static TaskHandle_t s_running;
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return s_running; }

#include "../main/lvhook/lv_mem_core_multi_heap.c"

static int s_failures;

static void check(const char *what, bool held)
{
    printf("  %s  %s\n", held ? "ok  " : "FAIL", what);
    s_failures += !held;
}

int main(void)
{
    char elsewhere;
    lv_mem_init();
    s_running = "main";
    check("nobody borrows before LVGL's task has started", !panel_scratch_take(100) && !s_pool_calls);
    s_running = "lvgl";
    panel_scratch_start();
    void *block = panel_scratch_take(100);
    check("LVGL's task borrows from the pool and gives it back", block && s_pool_calls == 1 && panel_scratch_give(block) && s_pool_calls == 2);
    check("a pool without room lends nothing", !panel_scratch_take(3000));
    s_running = "mqtt";
    s_pool_calls = 0;
    check("another task gets nothing and never touches the pool", !panel_scratch_take(100) && !s_pool_calls);
    check("a block of the heap is not the pool's", !panel_scratch_give(&elsewhere) && !s_pool_calls);
    printf("scratch pool: %d failure(s)\n", s_failures);
    return s_failures != 0;
}
