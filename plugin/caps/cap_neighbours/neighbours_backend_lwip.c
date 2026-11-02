/* The `neighbours` capability over lwIP. Every read or write of the stack's interface and ARP table runs in the
 * TCP/IP task (tcpip_callback), as lwIP requires; the sweep itself runs in one task that exists only while a sweep
 * does, because a port check blocks in select() (cap_tcp_probe). @req NET-8 */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "lwip/def.h"
#include "lwip/etharp.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

#include "cap_tcp.h"
#include "neighbours_backend.h"

#define STACK_BYTES      4096
#define TASK_PRIORITY       3
#define STACK_WAIT_MS    1000   /* the TCP/IP task answers within this, or the link is treated as gone */

typedef enum { CALL_OWN, CALL_ASK, CALL_ANSWER } call_kind_t;

/* One call at a time: the sweep's task is the only caller while a sweep runs, and a start calls only before it. A call
 * that timed out leaves its callback queued; it carries its ticket and does nothing once a newer call has begun.
 * `status` is 1 done, 0 for an ARP lookup that found nothing, -1 when the interface or the stack was not there. */
static struct {
    uint32_t ticket;
    call_kind_t kind;
    uint32_t address;
    int32_t status;
    neighbours_own_t own;
    uint8_t mac[6];
} s_call;
static StaticSemaphore_t s_done_storage;
static SemaphoreHandle_t s_done;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    void (*body)(void *);
    void *argument;
} s_entry;

/* In the TCP/IP task: the default interface, resolved here so it cannot be destroyed while it is read. */
static void in_stack(void *ticket)
{
    if ((uint32_t) (uintptr_t) ticket != s_call.ticket) return;
    esp_netif_t *interface = esp_netif_get_default_netif();
    struct netif *link = interface ? esp_netif_get_netif_impl(interface) : NULL;
    esp_netif_ip_info_t ip = {0};
    s_call.status = -1;
    if (link && netif_is_up(link) && netif_is_link_up(link) && esp_netif_get_ip_info(interface, &ip) == ESP_OK &&
        ip.ip.addr) {
        ip4_addr_t target;
        target.addr = lwip_htonl(s_call.address);
        struct eth_addr *hardware = NULL;
        const ip4_addr_t *found = NULL;
        switch (s_call.kind) {
        case CALL_OWN:
            s_call.own = (neighbours_own_t) {.address = lwip_ntohl(ip.ip.addr), .mask = lwip_ntohl(ip.netmask.addr),
                                             .arp = (link->flags & NETIF_FLAG_ETHARP) != 0};
            s_call.status = 1;
            break;
        case CALL_ASK:
            s_call.status = etharp_request(link, &target) == ERR_OK ? 1 : -1;
            break;
        case CALL_ANSWER:
            s_call.status = etharp_find_addr(link, &target, &hardware, &found) >= 0 ? 1 : 0;
            if (s_call.status) memcpy(s_call.mac, hardware->addr, sizeof s_call.mac);
            break;
        }
    }
    xSemaphoreGive(s_done);
}

static int32_t call_stack(call_kind_t kind, uint32_t address)
{
    if (!s_done) s_done = xSemaphoreCreateBinaryStatic(&s_done_storage);   /* the first call is a start's, and starts do not overlap */
    xSemaphoreTake(s_done, 0);   /* a late answer to a call that timed out */
    s_call.ticket++;
    s_call.kind = kind;
    s_call.address = address;
    if (tcpip_callback(in_stack, (void *) (uintptr_t) s_call.ticket) != ERR_OK) return -1;
    return xSemaphoreTake(s_done, pdMS_TO_TICKS(STACK_WAIT_MS)) == pdTRUE ? s_call.status : -1;
}

static int32_t own(neighbours_own_t *out)
{
    if (call_stack(CALL_OWN, 0) != 1) return -1;
    *out = s_call.own;
    return 0;
}

static int32_t arp_ask(uint32_t address) { return call_stack(CALL_ASK, address) == 1 ? 0 : -1; }

static int32_t arp_answer(uint32_t address, uint8_t mac[6])
{
    int32_t found = call_stack(CALL_ANSWER, address);
    if (found == 1) memcpy(mac, s_call.mac, 6);
    return found;
}

/* cap_tcp_probe is a non-blocking connect with the wait in select(); closing the socket is all it sends after. */
static bool port_open(uint32_t address, uint16_t port, uint32_t timeout_ms)
{
    char host[16];
    snprintf(host, sizeof host, "%u.%u.%u.%u", (unsigned) (address >> 24), (unsigned) (address >> 16 & 255),
             (unsigned) (address >> 8 & 255), (unsigned) (address & 255));
    return cap_tcp_probe(host, port, (int) timeout_ms) >= 0;
}

static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

static void sleep_ms(uint32_t milliseconds)
{
    TickType_t ticks = pdMS_TO_TICKS(milliseconds);
    vTaskDelay(ticks ? ticks : 1);
}

static void *allocate(size_t bytes)
{
    return heap_caps_calloc_prefer(1, bytes, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void lock(void) { portENTER_CRITICAL(&s_lock); }
static void unlock(void) { portEXIT_CRITICAL(&s_lock); }

static void task_main(void *unused)
{
    (void) unused;
    s_entry.body(s_entry.argument);
    vTaskDelete(NULL);
}

static int32_t launch(void (*body)(void *), void *argument)
{
    s_entry.body = body;
    s_entry.argument = argument;
    return xTaskCreate(task_main, "neighbours", STACK_BYTES, NULL, TASK_PRIORITY, NULL) == pdPASS ? 0 : -1;
}

const cap_neighbours_backend_t *cap_neighbours_platform(void)
{
    static const cap_neighbours_backend_t backend = {own, arp_ask, arp_answer, port_open, now_ms, sleep_ms, allocate,
                                                     lock, unlock, launch};
    return &backend;
}
