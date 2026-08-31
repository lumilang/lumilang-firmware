/* @req HW-1
 *
 * Writing down what the run established, where another firmware can read it.
 *
 * A probe run costs a flash cycle and somebody's attention, and until now its
 * result left the board as text on a console. Somebody then had to copy pin
 * numbers into a source file by hand, which is exactly the kind of transfer
 * that turns a 16-entry data bus into a typo.
 *
 * NVS survives an app flash. So the result goes in NVS, and the application
 * flashed afterwards reads it and comes up already knowing the board. The
 * namespace and key names here are the contract with panel/main/panel_config.c
 * and changing either side alone breaks a board that is already in a drawer.
 */
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

static const char *TAG = "handoff";

#define NS "panelcfg"

/* The store has to be mounted before anything can be written to it, and for a
 * long time nothing mounted it. Every run therefore ended the same way:
 *
 *   W handoff: cannot open NVS (ESP_ERR_NVS_NOT_INITIALIZED)
 *
 * which reads like a warning and is actually the whole run being discarded -
 * a flash cycle and somebody's attention, spent and then dropped. It is the
 * failure mode this project keeps meeting: well-formed, arriving after the
 * result has already been printed, and invisible to everything downstream.
 *
 * The erase-and-retry pair is kept rather than shortened to ESP_ERROR_CHECK.
 * NO_FREE_PAGES is a store a previous firmware filled; NEW_VERSION_FOUND is
 * one written by a newer NVS than this build knows. Both are recoverable by
 * erasing a partition holding nothing this firmware needs, and neither is a
 * reason to refuse to boot: a probe that panics before it can measure
 * anything is worse than a probe that cannot save its answer.
 */
bool probe_handoff_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs erasing (%s) - doing that and retrying",
                 esp_err_to_name(err));
        if (nvs_flash_erase() == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        probe_emitf("{\"t\":\"warn\",\"msg\":\"NVS did not mount (%s). The run will "
                    "still print its result, but nothing is saved on the board - "
                    "copy the config lines, or let the flashing page carry "
                    "them.\"}", esp_err_to_name(err));
        return false;
    }
    return true;
}

static void put_i32(nvs_handle_t h, const char *k, int v)
{
    nvs_set_i32(h, k, (int32_t) v);
}

static void put_bool(nvs_handle_t h, const char *k, bool v)
{
    nvs_set_u8(h, k, v ? 1 : 0);
}

bool probe_handoff_write(const probe_board_t *b, bool bgr, bool swap_bytes,
                         bool invert, bool mirror_x, bool mirror_y,
                         int touch_sda, int touch_scl)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cannot open NVS (%s) - the result is on the console "
                      "only", esp_err_to_name(err));
        probe_emitf("{\"t\":\"handoff\",\"stored\":false,\"err\":\"%s\","
                    "\"note\":\"the result was not saved to this board. It is "
                    "still complete on the console, and the flashing page keeps "
                    "a copy - so the run is not wasted, it just has to be "
                    "carried rather than left here.\"}", esp_err_to_name(err));
        return false;
    }
    /* Written whole, every time. A partially updated configuration is worse
     * than none: the reader cannot tell which half is stale. */
    nvs_erase_all(h);

    nvs_set_str(h, "id", b->id);
    nvs_set_str(h, "ctrl", b->controller);
    put_i32(h, "bus", (int) b->bus);
    put_i32(h, "w", b->width);
    put_i32(h, "h", b->height);
    put_i32(h, "dw", b->data_width);
    for (int i = 0; i < 7; i++) {
        char k[8];
        snprintf(k, sizeof(k), "s%d", i);
        put_i32(h, k, b->sig[i]);
    }
    for (int i = 0; i < 16; i++) {
        char k[8];
        snprintf(k, sizeof(k), "d%d", i);
        put_i32(h, k, b->data[i]);
    }
    put_bool(h, "bl_low", b->backlight_active_low);
    put_bool(h, "swap_xy", b->swap_xy);
    put_bool(h, "mirror_x", mirror_x);
    put_bool(h, "mirror_y", mirror_y);
    put_bool(h, "bgr", bgr);
    put_bool(h, "swap_bytes", swap_bytes);
    put_bool(h, "invert", invert);
    put_i32(h, "tsda", touch_sda);
    put_i32(h, "tscl", touch_scl);

    err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not commit (%s)", esp_err_to_name(err));
        probe_emitf("{\"t\":\"handoff\",\"stored\":false,\"err\":\"%s\"}",
                    esp_err_to_name(err));
        return false;
    }
    return true;
}
