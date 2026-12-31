/* @req PLG-30
 * @req PLAB-16
 * @req WEB-3
 *
 * The setup console binding's double: UART, the chip's identity, and a binary
 * semaphore over the baton.
 *
 * @mirrors components/esp_driver_uart/include/driver/uart.h
 * @mirrors components/esp_driver_uart/include/driver/uart_select.h
 * @mirrors components/esp_hw_support/include/esp_chip_info.h
 * @mirrors components/freertos/FreeRTOS-Kernel/include/freertos/semphr.h
 *   refuse  uart_read_bytes() with nothing to read  -> blocks, giving the
 *                                                      baton back, until a
 *                                                      scenario feeds a byte
 *                                                      or the wait expires
 *   refuse  uart_read_bytes() when the wait expires -> 0 bytes, which is the
 *                                                      "!= 1, continue" branch
 *                                                      panel_setup.c takes
 *   refuse  xSemaphoreTake() on the driver's own    -> pdFALSE after the clock
 *           thread                                     has moved to the end of
 *                                                      the timeout
 *   accept  uart_driver_install()                   -> ESP_OK, recorded
 *   accept  uart_set_select_notif_callback()        -> called at every feed
 *
 * The semaphore refusal is the interesting one and it is a statement about
 * this harness rather than about FreeRTOS. panel_setup_wait() blocks the boot
 * for ever waiting for a configuration to arrive on the console.
 * When it is called from a *task*, something else can still run and give the
 * semaphore, so the wait yields in slices and re-checks. When it is called
 * from the thread driving the harness - which is where app_main() runs -
 * nothing can run while it is inside the call, so nothing can arrive, and the
 * only true answer is to move the clock to the end of the timeout and report
 * that nothing came. Pretending otherwise would make a boot that waits for a
 * person look like a boot that got one.
 *
 * That wait costs no wall time at all, because the clock is
 * the harness's. That is the whole reason a boot through the "this board has
 * no stored configuration" path ends here and waits for ever on a bench.
 *
 * What this cannot see: baud rates, framing errors, a buffer overrun, the
 * ring the driver keeps, and the fact that on a real board this UART is also
 * where ESP_LOGx goes - so a log line and a protocol line share a wire there
 * and do not here.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "driver/uart_select.h"
#include "esp_chip_info.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "platform.h"

#define FEED_MAX 2048

static char      s_feed[FEED_MAX];
static int       s_len, s_at;
static bool      s_installed;
static esp_err_t s_install_err;
static int       s_model;
static uart_select_notif_callback_t s_on_byte;

/* ---------------------------------------------------------------- the UART */

esp_err_t uart_driver_install(uart_port_t uart_num, int rx_buffer_size,
                              int tx_buffer_size, int queue_size,
                              void *uart_queue, int intr_alloc_flags)
{
    (void) uart_num; (void) rx_buffer_size; (void) tx_buffer_size;
    (void) queue_size; (void) uart_queue; (void) intr_alloc_flags;
    if (s_install_err != ESP_OK) {
        return s_install_err;
    }
    s_installed = true;
    return ESP_OK;
}

int uart_read_bytes(uart_port_t uart_num, void *buf, uint32_t length,
                    TickType_t ticks_to_wait)
{
    (void) uart_num;
    if (!s_installed || !buf || length == 0) {
        return -1;
    }
    /* Blocking, the only way a blocking shim may block here: park until a
     * feed or the deadline and re-check. A shim that decided on its own that
     * nothing can have arrived would turn panel_setup.c's reader into a spin
     * that never yields - the same hang plugin/host/shim/freertos/task.h warns
     * about, arriving by a different route. */
    int64_t deadline = esp_timer_get_time()
                     + (ticks_to_wait == portMAX_DELAY
                        ? (int64_t) 3600 * 1000 * 1000
                        : (int64_t) ticks_to_wait * 1000);
    for (;;) {
        if (s_at < s_len) {
            uint32_t n = 0;
            while (n < length && s_at < s_len) {
                ((uint8_t *) buf)[n++] = (uint8_t) s_feed[s_at++];
            }
            return (int) n;
        }
        if (esp_timer_get_time() >= deadline) {
            return 0;
        }
        if (!host_task_park_until(deadline)) {
            /* Not on a task: nothing can feed this while we are inside the
             * call, so waiting is only a way to spend the clock. */
            return 0;
        }
    }
}

void uart_set_select_notif_callback(uart_port_t uart_num, uart_select_notif_callback_t callback)
{
    (void) uart_num;
    s_on_byte = callback;
}

/* ----------------------------------------------------------- the chip */

void esp_chip_info(esp_chip_info_t *out_info)
{
    if (!out_info) {
        return;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->model = (esp_chip_model_t) s_model;
    out_info->cores = 1;
}

/* The semaphore this file used to carry moved to plugin/host/core/host_shim.c
 * when the mutex the plugin harness already had and the binary semaphore the
 * setup console needs turned out to be the same two functions. One
 * implementation, two kinds; see freertos/semphr.h. */

/* --------------------------------------------------- what a scenario drives */

void fake_uart_reset(void)
{
    s_feed[0] = '\0';
    s_len = s_at = 0;
    s_installed = false;
    s_install_err = ESP_OK;
    s_model = 0;
    s_on_byte = NULL;
    /* The semaphores are not reset here and are not this file s to reset.
     * They moved to plugin/host/core/host_shim.c beside the tasks and the
     * queues, because a semaphore is a shim primitive and not a platform
     * binding - there is no ESP-IDF header behind it to be faithful to, which
     * is exactly the test bindings.json applies. */
}

void fake_uart_feed(const char *text)
{
    if (!text) {
        return;
    }
    int n = (int) strlen(text);
    if (s_len + n >= FEED_MAX) {
        return;
    }
    memcpy(s_feed + s_len, text, (size_t) n);
    s_len += n;
    s_feed[s_len] = '\0';
    if (s_on_byte) {
        BaseType_t woken = pdFALSE;
        s_on_byte(UART_NUM_0, UART_SELECT_READ_NOTIF, &woken);
    }
    host_task_unpark_all();
}

void fake_uart_install_fail(esp_err_t err) { s_install_err = err; }
void fake_chip_model(int model)            { s_model = model; }
