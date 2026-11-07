/* The QEMU esp32c3 proof of the `neighbours` capability (NET-8), linked only through PANEL_DEBUG_MODULES with
 * wrap/ (PLUG_DEBUG_COMPONENTS): a debug image, never a release one. Once the link is up it runs one sweep as
 * `NEIGHBOURS_PROOF_MODE` says (full: with port checks, deadline, stop), prints `@@NBPROOF` lines, then tries a second
 * sweep and another owner's read. No MAC is printed. tools/neighbourproof/run_proof.py reads the lines. */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/opt.h"

#include "../../plugin/caps/cap_tcp/include/cap_tcp.h"
#include "../../plugin/caps/cap_neighbours/include/cap_neighbours.h"

#define OUT(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)
#define OWNER "proof"
#define SWEEP_TASK "neighbours"

extern const char neighbours_proof_mode[];
void neighbours_proof_calls(unsigned *in_stack_task, unsigned *elsewhere, const char **foreign);
unsigned neighbours_proof_stack_free(void);

void neighbours_proof_register(void) {}   /* kept by the -u panel/main/CMakeLists.txt adds for each debug module */


static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

/* The lowest internal heap seen while the sweep ran; its stack is read by the wrap as the task ends. */
static void sample_heap(size_t *heap_low)
{
    size_t heap_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (heap_now < *heap_low) *heap_low = heap_now;
}

static void print_hosts(int32_t sweep)
{
    cap_neighbours_entry_t entry;
    for (uint32_t cursor = 0; cap_neighbours_read(sweep, cursor, &entry, OWNER) == 1; cursor++) {
        char ports[64] = "";
        for (size_t index = 0; index < CAP_NEIGHBOURS_PORTS_COUNT; index++)
            if (entry.open_ports & (1u << index))
                snprintf(ports + strlen(ports), sizeof ports - strlen(ports), "%s%u", ports[0] ? "," : "", cap_neighbours_port(index));
        OUT("@@NBPROOF host %u.%u.%u.%u open=[%s] checked=%d locally_administered=%d\n", (unsigned) (entry.ipv4 >> 24),
            (unsigned) (entry.ipv4 >> 16 & 255), (unsigned) (entry.ipv4 >> 8 & 255), (unsigned) (entry.ipv4 & 255), ports,
            entry.ports_checked, entry.mac_locally_administered);
    }
}

static void print_end(const cap_neighbours_status_t *status, uint32_t wall_ms)
{
    OUT("@@NBPROOF end sweep=%d state=%s end=%s subnet=%u.%u.%u.%u/%u total=%u asked=%u answered=%u kept=%u dropped=%u "
        "ports_unchecked=%u elapsed_ms=%u wall_ms=%u\n",
        (int) status->sweep, cap_neighbours_state_name(status->state), cap_neighbours_end_name(status->end),
        (unsigned) (status->network >> 24), (unsigned) (status->network >> 16 & 255), (unsigned) (status->network >> 8 & 255),
        (unsigned) (status->network & 255), (unsigned) status->prefix, (unsigned) status->total, (unsigned) status->asked,
        (unsigned) status->answered, (unsigned) status->kept, (unsigned) status->dropped, (unsigned) status->ports_unchecked,
        (unsigned) status->elapsed_ms, (unsigned) wall_ms);
}

/* Polls the running sweep every 50 ms, sampling the heap, and asks it to stop 5 s in when `stop_at_five`. Returns when
 * its task is gone, with the time the status said ended and the time the stop was asked (0 when none). Stop mode stops
 * during the ARP phase; a stop during a port check waits for that check, which cap_tcp_probe bounds at 400 ms. */
static void watch_sweep(int32_t sweep, bool stop_at_five, uint32_t began, size_t *heap_low, uint32_t *ended_at, uint32_t *stop_asked)
{
    cap_neighbours_status_t status;
    *stop_asked = 0;
    for (;;) {
        cap_neighbours_status(&status);
        if (status.state != CAP_NEIGHBOURS_STATE_RUNNING) break;
        sample_heap(heap_low);
        if (stop_at_five && !*stop_asked && now_ms() - began >= 5000) {
            *stop_asked = now_ms();
            OUT("@@NBPROOF stop asked at %u ms: %s\n", (unsigned) (*stop_asked - began),
                cap_neighbours_error_name(cap_neighbours_stop(sweep, OWNER)));
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    *ended_at = now_ms();
    while (xTaskGetHandle(SWEEP_TASK)) vTaskDelay(pdMS_TO_TICKS(10));   /* until it has deleted itself */
    vTaskDelay(pdMS_TO_TICKS(500));   /* and the idle task has freed its stack */
}

static void print_afterwards(int32_t sweep, size_t heap_low, size_t heap_before)
{
    unsigned in_stack_task, elsewhere;
    const char *foreign;
    neighbours_proof_calls(&in_stack_task, &elsewhere, &foreign);
    OUT("@@NBPROOF etharp calls: in the TCP/IP task (\"%s\") %u, anywhere else %u%s%s\n", TCPIP_THREAD_NAME, in_stack_task,
        elsewhere, elsewhere ? ", first by task " : "", foreign);
    OUT("@@NBPROOF sweep task stack: %u of 4096 bytes never used; internal heap before %u, lowest during %u, after %u\n",
        neighbours_proof_stack_free(), (unsigned) heap_before, (unsigned) heap_low,
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cap_neighbours_entry_t entry;
    OUT("@@NBPROOF a second sweep: %s; another owner reads: %s\n", cap_neighbours_error_name(cap_neighbours_sweep_start(false, OWNER)),
        cap_neighbours_error_name(cap_neighbours_read(sweep, 0, &entry, "intruder")));
}

static void proof_task(void *unused)
{
    (void) unused;
    for (int tries = 0; tries < 120 && cap_tcp_up() != ESP_OK; tries++) vTaskDelay(pdMS_TO_TICKS(500));
    vTaskDelay(pdMS_TO_TICKS(3000));
    OUT("@@NBPROOF mode=%s arp_table_size=%d link=%s\n", neighbours_proof_mode, (int) ARP_TABLE_SIZE,
        cap_tcp_up() == ESP_OK ? "up" : "down");
    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    bool stopping = !strcmp(neighbours_proof_mode, "stop");
    uint32_t began = now_ms();
    int32_t sweep = cap_neighbours_sweep_start(!stopping, OWNER);
    OUT("@@NBPROOF start sweep=%d (%s)\n", (int) sweep, cap_neighbours_error_name(sweep));
    size_t heap_low = heap_before;
    uint32_t ended_at, stop_asked;
    watch_sweep(sweep, stopping, began, &heap_low, &ended_at, &stop_asked);
    cap_neighbours_status_t status;
    cap_neighbours_status(&status);
    print_end(&status, ended_at - began);
    if (stopping) OUT("@@NBPROOF stopped %u ms after the stop\n", (unsigned) (ended_at - stop_asked));
    print_hosts(sweep);
    print_afterwards(sweep, heap_low, heap_before);
    OUT("@@NBPROOF done\n");
    vTaskDelete(NULL);
}

static void __attribute__((constructor)) neighbours_proof_start(void)
{
    xTaskCreate(proof_task, "nbproof", 4096, NULL, 4, NULL);
}
