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

/* What the run established beyond the pins: the glass (from the board file
 * the panel turned out to be), the init bus it used, the offset it confirmed. */
static void put_found(nvs_handle_t h, const probe_board_t *b)
{
    const probe_board_t *f = probe_file_for(b);
    put_i32(h, "wmm", f->width_mm);
    put_i32(h, "hmm", f->height_mm);
    put_i32(h, "dmm", f->diagonal_mm);
    nvs_set_str(h, "shape", f->shape ? f->shape : "");
    /* @req HW-31: the init bus the run sent the controller's init on. */
    int ip[3];
    if (probe_panel_init_spi(ip)) {
        put_i32(h, "ics", ip[0]);
        put_i32(h, "isck", ip[1]);
        put_i32(h, "isda", ip[2]);
    }
    /* @req HW-4: the window offset the geometry step confirmed. */
    int gx, gy;
    probe_refine_gap(&gx, &gy);
    put_i32(h, "gapx", gx);
    put_i32(h, "gapy", gy);
}

/* The board file a run's panel turned out to be, for the physics a pin trial
 * cannot carry; the board itself when no file has its id. */
const probe_board_t *probe_file_for(const probe_board_t *b)
{
    for (size_t i = 0; b && i < PROBE_BOARD_COUNT; i++) {
        if (strcmp(PROBE_BOARDS[i].id, b->id) == 0) {
            return &PROBE_BOARDS[i];
        }
    }
    return b;
}

/* @req HW-83. Two at most, so "48:1,47:0" always fits the panel's 20 bytes. */
bool probe_power_enables(char *out, size_t size)
{
    int rail_level = 1, map_level = 1;
    int rail = probe_rail_held(&rail_level), map = probe_panel_power_driven(&map_level);
    int used = rail >= 0 ? snprintf(out, size, "%d:%d", rail, rail_level) : snprintf(out, size, "%s", "");
    if (map >= 0 && map != rail && used >= 0 && (size_t) used < size) {
        used += snprintf(out + used, size - (size_t) used, "%s%d:%d", used ? "," : "", map, map_level);
    }
    return used >= 0 && (size_t) used < size;
}

/* @req HW-73. The panel's first boot on what this writes asks its glass to keep it (panel/main/screen_confirm.c). */
static void put_trial(void)
{
    nvs_handle_t handle;
    if (nvs_open("setuprvt", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_u8(handle, "pend", 1);
    nvs_set_u8(handle, "boots", 0);
    nvs_set_str(handle, "src", "probe");
    nvs_commit(handle);
    nvs_close(handle);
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
    put_trial();   /* before the configuration: a reset between the two must not leave it unconfirmed */
    /* Written whole, every time. A partially updated configuration is worse
     * than none: the reader cannot tell which half is stale. */
    nvs_erase_all(h);

    nvs_set_str(h, "id", b->id);
    nvs_set_str(h, "ctrl", b->controller);
    put_i32(h, "bus", (int) b->bus);
    put_i32(h, "w", b->width);
    put_i32(h, "h", b->height);
    put_i32(h, "dw", b->data_width);
    for (int i = 0; i < 8; i++) {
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
    nvs_set_str(h, "tctrl", probe_last_i2c_chip());
    /* @req HW-11
     *
     * The panel's physics, carried across with the pin map because it is the
     * same kind of fact and has the same one source. The probe does not
     * measure these - no sequence of GPIO drives yields a diagonal - so they
     * are the board file's, reaching the application through the run that
     * identified which board file applies. A board this run could not name
     * carries zeroes and an empty shape, which panel_dpi() and panel_shape()
     * announce rather than assume. */
    put_found(h, b);
    char power[20];
    if (probe_power_enables(power, sizeof power) && power[0]) {
        nvs_set_str(h, "pwr", power);   /* @req HW-83 */
    }
    /* On an rgb bus the timing is the driver, so a pin map without it is not
     * a configuration. Writing the pins and not the numbers would leave a
     * store the panel loads, checks, refuses and replaces with its fallback -
     * which looks from outside like the probe having been wrong. */
    pl_rgb_timing_t t;
    if (b->bus == BUS_RGB && probe_panel_rgb_used(&t)) {
        put_i32(h, "rpclk", t.pclk_hz);
        put_i32(h, "rhpw", t.hsync_pulse_width);
        put_i32(h, "rhbp", t.hsync_back_porch);
        put_i32(h, "rhfp", t.hsync_front_porch);
        put_i32(h, "rvpw", t.vsync_pulse_width);
        put_i32(h, "rvbp", t.vsync_back_porch);
        put_i32(h, "rvfp", t.vsync_front_porch);
        put_bool(h, "rhsl", t.hsync_idle_low);
        put_bool(h, "rvsl", t.vsync_idle_low);
        put_bool(h, "rdeh", t.de_idle_high);
        put_bool(h, "rpn", t.pclk_active_neg);
    }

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
