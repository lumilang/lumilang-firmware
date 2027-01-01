/* @req HW-37 @req HW-34
 * The panel's fingerprint: once per boot, after every plugin started, silicon and the passive pin
 * inventory on every pin nothing here uses. A pin the board configuration or a capability claims,
 * or one any driver configured as an output, is O and is never pulled, read or redirected; the
 * panel never runs decay or an I2C scan. Printed on the console, kept for a transport's retained
 * disp/<id>/up/fingerprint (cap_control_fingerprint()). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_fp.h"
#include "board_hold.h"
#include "board_io_out.h"
#include "board_io_part.h"
#include "board_io_power.h"
#include "knob.h"
#include "panel.h"

static void own(uint64_t *m, int gpio)
{
    if (gpio >= 0 && gpio < 64) {
        *m |= 1ULL << gpio;
    }
}

/* @req HW-172: a part's interrupt line, its own bus pair and its rail are its own. */
static void own_parts(uint64_t *owned, const char *text)
{
    board_io_part_t parts[BOARD_IO_PART_MAX];
    for (int part = 0, count = board_io_part_parse(text, parts); part < count; part++) {
        for (int pin = 0; pin < BOARD_IO_PART_PINS; pin++) own(owned, parts[part].pins[pin]);
    }
}

uint64_t panel_lumip_owned(const panel_config_t *c)
{
    uint64_t m = 0;
    if (!c) {
        return m;
    }
    for (int i = 0; i < 8; i++) {
        own(&m, c->sig[i]);
    }
    for (int i = 0; i < 16; i++) {
        own(&m, c->data[i]);
    }
    for (int i = 0; i < 3; i++) {
        own(&m, c->init_spi[i]);
    }
    own(&m, c->touch_sda);
    own(&m, c->touch_scl);
    own(&m, c->touch_rst);
    own(&m, c->touch_cs);   /* @req HW-281: a probed data line would read as a press */
    own(&m, c->touch_miso);
    own(&m, c->touch_sck);
    own(&m, c->touch_mosi);
    own(&m, c->expander_bus[0]);   /* @req HW-67 */
    own(&m, c->expander_bus[1]);
    for (int line = 0; line < 7; line++) {
        own(&m, c->coprocessor_pins[line]);   /* @req HW-88 */
    }
    own(&m, c->coprocessor_uart[0]);   /* @req DEV-70 */
    own(&m, c->coprocessor_uart[1]);
    for (int contact = 0; BOARD_KNOB && contact < 2; contact++) own(&m, c->knob[contact]);
    own(&m, c->battery[0]);   /* @req HW-132: the divider's ADC pin and its switch are not for probing */
    own(&m, c->battery[2]);
    own(&m, c->light_sensor[0]);   /* @req DEV-69: the light sensor's ADC pin and its power pin */
    own(&m, c->light_sensor[4]);
    for (const board_hold_t *h = BOARD_HOLDS; h->board; h++) {
        if (!strcmp(h->board, c->id)) {
            own(&m, h->gpio);
        }
    }
    board_io_out_t entries[BOARD_IO_OUT_MAX];   /* @req HW-172: an output is driven, never probed */
    for (int entry = 0, outputs = board_io_out_parse(c->outputs, entries); entry < outputs; entry++) {
        for (int slot = 0; slot < entries[entry].pin_count; slot++) own(&m, entries[entry].pins[slot]);
    }
    own_parts(&m, c->parts);
#if CONFIG_PANEL_SENSOR_ON_BOARD
    own_parts(&m, panel_config_board_parts(c->id));   /* @req DEV-67: opened whatever the line says */
#endif
    int power_pins[BOARD_IO_POWER_MAX], power_levels[BOARD_IO_POWER_MAX];   /* @req HW-83 */
    for (int power_index = board_io_power_parse(c->power_enable, power_pins, power_levels) - 1; power_index >= 0;
         power_index--) {
        own(&m, power_pins[power_index]);
    }
    return m;
}

#ifdef ESP_PLATFORM
#include "bfp_esp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/esp_gpio_reserve.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "fp";
#define PANEL_LUMIP_MAX 1536   /* silicon and pins only: the panel runs no decay or I2C scan */

#if PANEL_SIM
/* The bench reads no ADC: linking esp_adc runs a self-calibration QEMU's SAR never finishes. */
static int sim_pull(void *ctx, int gpio, bool up, bool *moved)
{
    (void) ctx;
    return bfp_esp_read_pull(gpio, up, moved);
}
static int bench_millivolts(void *context, int gpio, bool up, bool down)
{
    (void) context;
    (void) gpio;
    (void) up;
    (void) down;
    return -1;
}
static void sim_release(void *ctx, int gpio)
{
    (void) ctx;
    bfp_esp_release(gpio);
}
static const bfp_hal_t BENCH_HAL = {.read_pull = sim_pull, .read_millivolts = bench_millivolts, .release = sim_release};
#define FINGERPRINT_HAL() (&BENCH_HAL)
#define FINGERPRINT_HAL_DONE()
#else
#define FINGERPRINT_HAL() bfp_esp_hal()
#define FINGERPRINT_HAL_DONE() bfp_esp_hal_done()
#endif
static const char *volatile s_line;   /* the record, once collected; never freed */
static uint64_t s_owned;

const char *ctrl_fingerprint(void)
{
    return s_line;
}

static void lumip_task(void *arg)
{
    (void) arg;
    bfp_record_t *r = malloc(sizeof(*r));
    char *buf = malloc(PANEL_LUMIP_MAX + 1);
    if (r && buf) {
        bfp_esp_silicon(r, "panel");
        panel_setup_console_seen(&r->con_u0, &r->con_usj);
        /* Whatever a driver took as an output since boot is IDF-reserved: owned too. */
        uint64_t owned = s_owned | bfp_claimed();
        for (int g = 0; g < BFP_GPIO_LIMIT; g++) {
            if (esp_gpio_is_reserved(1ULL << g)) {
                owned |= 1ULL << g;
            }
        }
        bfp_collect_pins(r, FINGERPRINT_HAL(), owned, false);
        FINGERPRINT_HAL_DONE();
        int len = bfp_format(r, buf, PANEL_LUMIP_MAX + 1);
        char *keep = len > 0 ? heap_caps_malloc_prefer((size_t) len + 1, 2, MALLOC_CAP_SPIRAM,
                                                       MALLOC_CAP_DEFAULT) : NULL;
        if (keep) {
            memcpy(keep, buf, (size_t) len + 1);
            printf("%s\n", keep);
            fflush(stdout);
            s_line = keep;
        } else {
            ESP_LOGE(TAG, "fingerprint not reported: %s",
                     len < 0 ? "over 1536 bytes, or chip, fw or flash size unread" : "no memory");
        }
    } else {
        ESP_LOGE(TAG, "fingerprint not reported: no memory");
    }
    free(buf);
    free(r);
    vTaskDelete(NULL);
}

void panel_lumip_start(void)
{
#if !PANEL_SIM
    panel_config_t c;
    panel_config_load(&c);   /* the board the panel drives: this runs only once it started one */
    s_owned = panel_lumip_owned(&c);
#endif
    /* Below the UI: ~55 ms a pin of busy-waiting must never hold up a frame. */
    if (xTaskCreate(lumip_task, "fp", 4096, NULL, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "fingerprint not reported: no task");
    }
}
#else
const char *ctrl_fingerprint(void)
{
    return NULL;
}

void panel_lumip_start(void) {}
#endif
