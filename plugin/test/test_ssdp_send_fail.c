/* @req PLG-45
 *
 * cap_ssdp_search()'s send-side refusal: all 3 M-SEARCH attempts fail, and
 * only then does the search return ESP_ERR_INVALID_STATE rather than go on
 * to listen for replies that were never sent for.
 *
 * A sibling of test_ssdp_wire.c, not a fourth case in it, because forcing a
 * send failure needs a different compile-time destination: the broadcast
 * address with no SO_BROADCAST set, which sendto() refuses with EACCES on
 * every attempt - deterministic, and needs no responder, no unreachable
 * route, and no network condition to arrange.
 *
 *     cd plugin/test
 *     cc -Wall -Wextra -Werror -o test_ssdp_send_fail test_ssdp_send_fail.c \
 *        ../caps/cap_ssdp/cap_ssdp.c ../host/fakes/fake_cap_tcp.c \
 *        -I../caps/cap_ssdp/include -I../caps/cap_tcp/include \
 *        -I../host/shim -I../host/fakes \
 *        -DCAP_SSDP_ADDR='"255.255.255.255"' -DCAP_SSDP_PORT=41901
 *     ./test_ssdp_send_fail
 */
#include <stdio.h>

#include "cap_ssdp.h"
#include "esp_log.h"
#include "esp_timer.h"

esp_log_level_t host_log_level = ESP_LOG_WARN;

/* The send-failure path returns before this is ever read. */
int64_t esp_timer_get_time(void) { return 0; }

int main(void)
{
    esp_err_t rc = cap_ssdp_search("ssdp:all", 100, NULL, NULL);
    int fail = rc != ESP_ERR_INVALID_STATE;
    if (fail) {
        printf("  FAIL  all 3 sends failing returns ESP_ERR_INVALID_STATE "
               "(got %d)\n", rc);
    }
    printf("ssdp send fail: 1 checks, %d failures\n", fail);
    return fail ? 1 : 0;
}
