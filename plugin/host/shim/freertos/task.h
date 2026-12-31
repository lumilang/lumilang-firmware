#pragma once
/* @req PLG-21 */
#include "freertos/FreeRTOS.h"

typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);

/* Creates the task and runs none of it. Returns pdPASS, or pdFAIL when the
 * harness is holding as many tasks as it models (HOST_MAX_TASKS) - which is a
 * refusal a plugin should handle, because the device has one too, and
 * plugin_manager is the plugin that handles it. `stack` is recorded and not
 * enforced; see FreeRTOS.h. */
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, UBaseType_t prio, TaskHandle_t *out);

/* Yields to the pump until the harness clock has moved on by `ticks`
 * milliseconds. A task that polls a flag with a delay therefore does not spin
 * the harness: it gives control back, the test advances time or changes the
 * world, and the task resumes. */
/* The same thing with a core number, which this harness records and ignores
 * for the same reason it records and ignores priority: there is one baton and
 * no second core to pin anything to. main.c pins the LVGL task to core 0 on a
 * dual-core part, and that decision is real - it is simply not a decision
 * this tier can execute or check. */
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name,
                                   uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core);

void vTaskDelay(TickType_t ticks);

/* Ends the calling task when `t` is NULL, which is how every task in this
 * tree finishes. Deleting another task is not modelled and says so. */
void vTaskDelete(TaskHandle_t t);

/* Direct-to-task notification as a counting semaphore, and the tick clock:
 * see host_tasks.c. The high-water mark is the requested stack (nothing is painted). */
TickType_t  xTaskGetTickCount(void);
uint32_t    ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
BaseType_t  xTaskNotifyGive(TaskHandle_t t);
#define vTaskNotifyGiveFromISR(task, woken) ((void) (woken), (void) xTaskNotifyGive(task))   /* no interrupts here: a feed is one */
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t);
const char *pcTaskGetName(TaskHandle_t t);
TaskHandle_t xTaskGetCurrentTaskHandle(void);   /* NULL off a task */

/* Gives the baton back until the next pump; false off a task. It stays runnable: a blocking shim parks instead. */
bool host_task_yield(void);

/* ------------------------------------------------------- what a test drives */

/* Run every runnable task until each one blocks in vTaskDelay() or ends.
 * Returns how many were given a turn. Tasks whose delay has not expired are
 * left alone; hp_advance_ms() is what wakes those. */
int  host_task_pump(void);

/* How many tasks exist and have not ended. */
int  host_task_pending(void);

/* Park the calling task until host_task_unpark_all() (a send, a give, a feed) or, with a deadline, the harness clock
 * reaches it. False off a task. @req PLG-31 @req APP-11 */
bool host_task_park(void);
bool host_task_park_until(int64_t wake_us);
void host_task_unpark_all(void);

/* @req APP-11 Sleeps the pumping thread for `most_us` at most, until a send, a give or a wake, and with `deadlines`
 * until a task or timer is due; true when a wake ended it. */
bool    host_task_idle(int64_t most_us, bool deadlines);
void    host_task_wake(void);

/* Fail the next `n` xTaskCreate calls, so a plugin's "could not start the
 * fetch" path is reachable from a test. */
void host_task_refuse(int n);

uint32_t    host_task_max_stack(void);
const char *host_task_last_name(void);
void        host_task_reset(void);

/* taskENTER_CRITICAL is FreeRTOS's spelling of the spinlock portENTER_CRITICAL
 * defines in FreeRTOS.h, and it is the spelling plugins use - sonos-remote
 * guards its snapshot with one. Both are no-ops here for the reason written
 * out beside portMUX_TYPE: the baton already guarantees what the spinlock is
 * for, and every bug a critical section prevents is a bug that needs two
 * things running at once, which cannot happen on this harness. @req PLG-30 */
#define taskENTER_CRITICAL(mux)     portENTER_CRITICAL(mux)
#define taskEXIT_CRITICAL(mux)      portEXIT_CRITICAL(mux)
#define taskENTER_CRITICAL_ISR(mux) portENTER_CRITICAL_ISR(mux)
#define taskEXIT_CRITICAL_ISR(mux)  portEXIT_CRITICAL_ISR(mux)
