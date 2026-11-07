/* tools/neighbourproof's wraps: which task each etharp call came from, and the slow port check of the deadline run.
 * Debug image only, linked through PANEL_DEBUG_MODULES. @req NET-8 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/etharp.h"
#include "lwip/opt.h"

const char neighbours_proof_mode[] = NEIGHBOURS_PROOF_MODE_TEXT;

static volatile unsigned s_in_stack_task, s_elsewhere;
static char s_foreign[configMAX_TASK_NAME_LEN];
static volatile unsigned s_stack_free = UINT_MAX;   /* the sweep task's least free stack, read as it deletes itself */   /* the first other task that called, by name */

static void note_caller(void)
{
    const char *name = pcTaskGetName(NULL);
    if (!strcmp(name, TCPIP_THREAD_NAME)) {
        s_in_stack_task++;
    } else {
        if (!s_elsewhere++) snprintf(s_foreign, sizeof s_foreign, "%s", name);
    }
}

err_t __real_etharp_request(struct netif *, const ip4_addr_t *);   // namecheck: ok the linker's --wrap name for lwIP's function
ssize_t __real_etharp_find_addr(struct netif *, const ip4_addr_t *, struct eth_addr **, const ip4_addr_t **);   // namecheck: ok as above
int __real_cap_tcp_probe(const char *host, int port, int timeout_ms);
void __real_vTaskDelete(TaskHandle_t task);   // namecheck: ok the linker's --wrap name for FreeRTOS's function

err_t __wrap_etharp_request(struct netif *link, const ip4_addr_t *target)   // namecheck: ok the linker's --wrap name for lwIP's function
{
    note_caller();
    return __real_etharp_request(link, target);
}

ssize_t __wrap_etharp_find_addr(struct netif *link, const ip4_addr_t *target, struct eth_addr **hardware,   // namecheck: ok as above
                                const ip4_addr_t **found)
{
    note_caller();
    return __real_etharp_find_addr(link, target, hardware, found);
}

int __wrap_cap_tcp_probe(const char *host, int port, int timeout_ms)
{
    if (strcmp(neighbours_proof_mode, "deadline")) return __real_cap_tcp_probe(host, port, timeout_ms);
    vTaskDelay(pdMS_TO_TICKS(2500));
    return -1;
}

/* The sweep task ends by deleting itself: its stack high-water mark is exact here, after its last log line. */
void __wrap_vTaskDelete(TaskHandle_t task)   // namecheck: ok the linker's --wrap name for FreeRTOS's function
{
    if (!task && !strcmp(pcTaskGetName(NULL), "neighbours")) s_stack_free = (unsigned) uxTaskGetStackHighWaterMark(NULL);
    __real_vTaskDelete(task);
}

unsigned neighbours_proof_stack_free(void) { return s_stack_free; }

void neighbours_proof_calls(unsigned *in_stack_task, unsigned *elsewhere, const char **foreign)
{
    *in_stack_task = s_in_stack_task;
    *elsewhere = s_elsewhere;
    *foreign = s_foreign;
}
