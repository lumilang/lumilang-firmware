/* @req HW-1
 *
 * Reading what the probe found out. The probe is the only thing here that
 * discovers a board, at the cost of a flash and somebody's attention, so its
 * result is kept in NVS, which survives an app flash: the probe writes it,
 * the page flashes this without touching NVS, and the panel boots knowing
 * itself.
 */
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "board_io_backlight_slot.h"
#include "board_io_out.h"
#include "board_io_part.h"
#include "wake_line.h"
#include "board_io_power.h"

#include <math.h>

#include "panel.h"
#include "board_io.h"
#include "board_keys.h"
#include "epd_variant.h"
#include "screen_confirm.h"
#include "power_sleep.h"

/* Mid-range for the rectangular boards here (167, 165, 133). Stated as a
 * constant so the number that gets used when nothing is known is one
 * place, and one place to argue with. */
#define PANEL_DPI_DEFAULT 150

static const char *TAG = "cfg";

#define NS "panelcfg"

/* No board: every pin -1, nothing stored. */
static void blank(panel_config_t *c)
{
    memset(c, 0, sizeof(*c));
    for (int i = 0; i < 8; i++) {
        c->sig[i] = -1;
    }
    for (int i = 0; i < 16; i++) {
        c->data[i] = -1;
    }
    c->init_spi[0] = c->init_spi[1] = c->init_spi[2] = -1;
    c->touch_sda = c->touch_scl = c->touch_int = c->touch_rst = c->touch_cs = c->touch_miso = -1;
    memset(c->keys, -1, sizeof c->keys);
    memset(c->touch_calibration, -1, sizeof c->touch_calibration);   /* @req HW-40 */
    memset(c->expander_bus, -1, sizeof c->expander_bus);
    memset(c->expander_pins, -1, sizeof c->expander_pins);
    memset(c->coprocessor_pins, -1, sizeof c->coprocessor_pins);   /* @req HW-88 */
    c->battery[0] = c->battery[2] = -1;   /* @req HW-132: no ADC pin, no enable pin; divider 0 and chemistry 0 (lipo) */
    c->madctl = -1;   /* @req HW-70 */
}

/* @req HW-1. No board is compiled in: a panel with nothing usable stored drives no pin. */
static void unset(panel_config_t *config, const char *why)
{
    blank(config);
    config->unset_why = why;
}

static esp_err_t get_i32(nvs_handle_t h, const char *k, int *out, int dflt)
{
    int32_t v = 0;
    if (nvs_get_i32(h, k, &v) == ESP_OK) {
        *out = (int) v;
        return ESP_OK;
    }
    *out = dflt;
    return ESP_ERR_NVS_NOT_FOUND;
}

/* A string key, or "" when it is absent. */
static void get_str(nvs_handle_t h, const char *k, char *out, size_t n)
{
    if (nvs_get_str(h, k, out, &n) != ESP_OK) {
        out[0] = '\0';
    }
}

static bool get_bool(nvs_handle_t h, const char *k)
{
    uint8_t v = 0;
    return nvs_get_u8(h, k, &v) == ESP_OK && v;
}

int panel_backlight_slot(panel_bus_t bus)
{
    switch (bus) {
    case PANEL_BUS_SPI: return BOARD_IO_BACKLIGHT_SLOT_SPI;
    case PANEL_BUS_RGB: return BOARD_IO_BACKLIGHT_SLOT_RGB;
    case PANEL_BUS_DSI: return BOARD_IO_BACKLIGHT_SLOT_DSI;
    case PANEL_BUS_QSPI: return BOARD_IO_BACKLIGHT_SLOT_QSPI;
    default:            return BOARD_IO_BACKLIGHT_SLOT_I80;
    }
}

int panel_busy_slot(panel_bus_t bus)
{
    return bus == PANEL_BUS_SPI ? 7 : -1;
}

/* The rgb/DPI timing and the DSI link: zero on a bus that has none. */
static void load_scan_timing(nvs_handle_t h, panel_config_t *out)
{
    get_i32(h, "rpclk", &out->rgb.pclk_hz, 0);
    get_i32(h, "rhpw", &out->rgb.hpw, 0);
    get_i32(h, "rhbp", &out->rgb.hbp, 0);
    get_i32(h, "rhfp", &out->rgb.hfp, 0);
    get_i32(h, "rvpw", &out->rgb.vpw, 0);
    get_i32(h, "rvbp", &out->rgb.vbp, 0);
    get_i32(h, "rvfp", &out->rgb.vfp, 0);
    out->rgb.hsync_idle_low = get_bool(h, "rhsl");
    out->rgb.vsync_idle_low = get_bool(h, "rvsl");
    out->rgb.de_idle_high   = get_bool(h, "rdeh");
    out->rgb.pclk_neg       = get_bool(h, "rpn");
    get_i32(h, "dln", &out->dsi_lanes, 0);
    get_i32(h, "dmbps", &out->dsi_lane_mbps, 0);
    get_i32(h, "dldo", &out->dsi_ldo_chan, 0);
    get_i32(h, "dldomv", &out->dsi_ldo_mv, 0);
    get_i32(h, "ics", &out->init_spi[0], -1);        /* @req HW-31 */
    get_i32(h, "isck", &out->init_spi[1], -1);
    get_i32(h, "isda", &out->init_spi[2], -1);
    out->rgb.restart_vsync = get_bool(h, "rrst");
    get_i32(h, "rbb", &out->rgb.bb_lines, 0);
    get_i32(h, "gapx", &out->gap_x, 0);              /* @req HW-4 */
    get_i32(h, "gapy", &out->gap_y, 0);
}

/* A bus with no controller holding the frame: the host restates it every frame. */
static bool bus_scans(panel_bus_t b)
{
    return b == PANEL_BUS_RGB || b == PANEL_BUS_DSI;
}

/* @req HW-46. Absent on a board that declares no variant. */
static void get_epd(nvs_handle_t h, panel_config_t *out)
{
    get_str(h, "epd", out->epd, sizeof(out->epd));
    get_str(h, "epdopt", out->epd_opt, sizeof(out->epd_opt));
}

/* Only a board that declares a variant has the keys; the page's image (tools/test_page.js) writes none. */
static void put_epd(nvs_handle_t h, const panel_config_t *c)
{
    if (c->epd_opt[0]) {
        nvs_set_str(h, "epd", c->epd);
        nvs_set_str(h, "epdopt", c->epd_opt);
    }
}

/* @req HW-42. The board file's keys for `id`; false, keys untouched, for a board that declares none. */
static bool board_keys_of(const char *id, int keys[6])
{
    for (const board_keys_t *row = BOARD_KEYS; row->board; row++) {
        if (!strcmp(row->board, id)) {
            memcpy(keys, row->keys, sizeof row->keys);
            return true;
        }
    }
    return false;
}

static bool keys_stored(nvs_handle_t handle)
{
    int32_t first;
    return nvs_get_i32(handle, "k0", &first) == ESP_OK;
}

/* @req HW-33 @req HW-42: k0..k5, the declared keys in role order; -1 for a key the board lacks. With no k0
 * (set up before the setup line carried keys) the board file's, since an image update never writes NVS. */
static void load_keys(nvs_handle_t h, panel_config_t *out)
{
    memset(out->keys, -1, sizeof out->keys);
    if (!keys_stored(h)) {
        board_keys_of(out->id, out->keys);
        return;
    }
    for (int slot = 0; slot < 6; slot++) {
        char key[8];
        snprintf(key, sizeof(key), "k%d", slot);
        get_i32(h, key, &out->keys[slot], -1);
    }
}

/* @req HW-42. Where the keys came from: NVS, else load_keys()'s board file, else none at all. */
static const char *key_source(const panel_config_t *config)
{
    nvs_handle_t handle;
    bool stored = false;
    if (config->from_nvs && nvs_open(NS, NVS_READONLY, &handle) == ESP_OK) {
        stored = keys_stored(handle);
        nvs_close(handle);
    }
    return stored ? "stored" : config->keys[0] >= 0 ? "from the board file (none stored)" : "none stored";
}

static void report_keys(const panel_config_t *config)
{
    const int *keys = config->keys;
    ESP_LOGI(TAG, "  keys %d,%d,%d,%d,%d,%d, %s", keys[0], keys[1], keys[2], keys[3], keys[4], keys[5],
             key_source(config));
    if (config->from_nvs && keys[0] < 0 && config->touch_sda < 0 && config->touch_cs < 0) {
        ESP_LOGW(TAG, "  no keys and no touch: nothing on this board can be pressed - send a setup line with keys=");
    }
}

static void load_touch(nvs_handle_t h, panel_config_t *out)
{
    get_i32(h, "tsda", &out->touch_sda, -1);
    get_i32(h, "tscl", &out->touch_scl, -1);
    get_i32(h, "trst", &out->touch_rst, -1);
    get_i32(h, "tirq", &out->touch_int, -1);     /* @req HW-64 */
    get_i32(h, "tadr", &out->touch_addr, 0);
    get_i32(h, "tcs", &out->touch_cs, -1);       /* @req HW-40 */
    get_i32(h, "tmiso", &out->touch_miso, -1);
    for (int item = 0; item < 5; item++) {
        char key[8];
        snprintf(key, sizeof(key), "tcal%d", item);
        get_i32(h, key, &out->touch_calibration[item], -1);
    }
}

_Static_assert(sizeof(((panel_config_t *) 0)->expander_pins) == BOARD_IO_EXPANDER_ROLE_COUNT * sizeof(int) &&
               BOARD_IO_EXPANDER_ROLE_COUNT == 7, "an expander pin per board_io role, seven as store_ns writes them");
_Static_assert(sizeof(((panel_config_t *) 0)->expander_holds) == BOARD_IO_HOLD_TEXT, "exhold's text, as board_io sizes it");

/* @req HW-67. An older configuration has none of these: no expander, x4..x6 none, no pull-up release, no holds;
 * holds that do not parse are dropped whole and said. */
static void load_expander(nvs_handle_t h, panel_config_t *out)
{
    board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];
    get_str(h, "exp", out->expander, sizeof(out->expander));
    get_i32(h, "expa", &out->expander_address, 0);
    get_i32(h, "exsda", &out->expander_bus[0], -1);
    get_i32(h, "exscl", &out->expander_bus[1], -1);
    for (int role = 0; role < BOARD_IO_EXPANDER_ROLE_COUNT; role++) {
        char key[8];
        snprintf(key, sizeof(key), "x%d", role);
        get_i32(h, key, &out->expander_pins[role], -1);
    }
    get_i32(h, "exlow", &out->expander_low, BOARD_IO_EXPANDER_LOW_DEFAULT);
    get_i32(h, "exup", &out->expander_pull_up, 0);
    get_str(h, "exhold", out->expander_holds, sizeof(out->expander_holds));
    if (board_io_expander_holds_parse(out->expander_holds, holds) < 0) {
        ESP_LOGW(TAG, "stored exhold is not 0xAA:P:L,... - no expander hold is driven");
        out->expander_holds[0] = '\0';
    }
    for (int line = 0; line < 7; line++) {   /* @req HW-88 */
        char key[8];
        snprintf(key, sizeof(key), "sdio%d", line);
        get_i32(h, key, &out->coprocessor_pins[line], -1);
    }
    static const int battery_default[4] = { -1, 0, -1, 0 };   /* @req HW-132 */
    for (int item = 0; item < 4; item++) {
        char key[8];
        snprintf(key, sizeof(key), "bat%d", item);
        get_i32(h, key, &out->battery[item], battery_default[item]);
    }
}

_Static_assert(sizeof(((panel_config_t *) 0)->power_enable) == BOARD_IO_POWER_TEXT, "pwr's text, as board_io sizes it");

/* @req HW-83. Absent is none; a value that does not parse is dropped whole and said. */
static void load_power(nvs_handle_t handle, panel_config_t *out)
{
    int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
    get_str(handle, "pwr", out->power_enable, sizeof(out->power_enable));
    if (board_io_power_parse(out->power_enable, pins, levels) < 0) {
        ESP_LOGW(TAG, "stored pwr is not G:L,... - no power enable is driven");
        out->power_enable[0] = '\0';
        out->power_refused = true;
    }
}

_Static_assert(sizeof(((panel_config_t *) 0)->outputs) == BOARD_IO_OUT_TEXT, "out's text, as board_io sizes it");

/* @req HW-172. Absent is none; a value that does not parse is dropped whole and said. */
static void load_outputs(nvs_handle_t handle, panel_config_t *out)
{
    board_io_out_t entries[BOARD_IO_OUT_MAX];
    get_str(handle, "out", out->outputs, sizeof(out->outputs));
    if (board_io_out_parse(out->outputs, entries) < 0) {
        ESP_LOGW(TAG, "stored out is not kind:pins:level[:boot],... - no output is driven");
        out->outputs[0] = '\0';
    }
}

_Static_assert(sizeof(((panel_config_t *) 0)->wake) == WAKE_LINE_MAX + 1, "wake's text, as wake_line.h sizes it");

/* @req HW-173. Absent is none; a value that does not parse is dropped whole and said. */
static void load_wake(nvs_handle_t handle, panel_config_t *out)
{
    char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];
    wake_source_config_t sources[WAKE_SOURCE_MAX];
    get_str(handle, "wake", out->wake, sizeof(out->wake));
    if (wake_line_parse(out->wake, names, sources) < 0) {
        ESP_LOGW(TAG, "stored wake is not id.class.pin.level.pull.modes.action,... - the keys wake deep sleep");
        out->wake[0] = '\0';
    }
}

_Static_assert(sizeof(((panel_config_t *) 0)->parts) == BOARD_IO_PART_TEXT, "part's text, as board_io sizes it");

/* @req HW-172. Absent is none; a value that does not parse is dropped whole and said. */
static void load_parts(nvs_handle_t handle, panel_config_t *out)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    get_str(handle, "part", out->parts, sizeof(out->parts));
    if (board_io_part_parse(out->parts, entries) < 0) {
        ESP_LOGW(TAG, "stored part is not chip:bus:address:interrupt:values - no part is read");
        out->parts[0] = '\0';
    }
}

/* One namespace's configuration, as stored: ESP_ERR_NOT_FOUND for none,
 * ESP_ERR_INVALID_STATE for one with no id. No checks. */
static esp_err_t read_ns(const char *ns, panel_config_t *out)
{
    nvs_handle_t h;
    memset(out, 0, sizeof(*out));
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    size_t n = sizeof(out->id);
    if (nvs_get_str(h, "id", out->id, &n) != ESP_OK) {
        nvs_close(h);
        return ESP_ERR_INVALID_STATE;
    }
    n = sizeof(out->controller);
    nvs_get_str(h, "ctrl", out->controller, &n);

    int bus = 0;
    get_i32(h, "bus", &bus, PANEL_BUS_I80);
    out->bus = (panel_bus_t) bus;
    get_i32(h, "w", &out->width, 0);
    get_i32(h, "h", &out->height, 0);
    get_i32(h, "dw", &out->data_width, 0);

    for (int i = 0; i < 8; i++) {
        char k[8];
        snprintf(k, sizeof(k), "s%d", i);
        get_i32(h, k, &out->sig[i], -1);
    }
    for (int i = 0; i < 16; i++) {
        char k[8];
        snprintf(k, sizeof(k), "d%d", i);
        get_i32(h, k, &out->data[i], -1);
    }

    out->backlight_active_low = get_bool(h, "bl_low");
    out->swap_xy    = get_bool(h, "swap_xy");
    out->mirror_x   = get_bool(h, "mirror_x");
    out->mirror_y   = get_bool(h, "mirror_y");
    out->bgr        = get_bool(h, "bgr");
    out->swap_bytes = get_bool(h, "swap_bytes");
    out->invert     = get_bool(h, "invert");
    /* @req HW-70. Absent: mounted unturned, shown as mounted, path auto, no raw MADCTL. */
    get_i32(h, "rotm", &out->rotation_mount, 0);
    get_i32(h, "rot", &out->rotation, out->rotation_mount);
    get_str(h, "rotby", out->rotate_by, sizeof(out->rotate_by));
    get_str(h, "pxby", out->pixel_by, sizeof(out->pixel_by));   /* @req HW-95 */
    get_str(h, "dsicopy", out->dsi_copy, sizeof(out->dsi_copy));   /* @req HW-93 */
    get_i32(h, "madctl", &out->madctl, -1);
    load_touch(h, out);
    load_keys(h, out);
    /* @req HW-11. A stored configuration written before these existed simply
     * has none of them, which reads back as 0 and "" - a board that says
     * nothing, which panel_dpi() and panel_shape() already handle out loud.
     * That is the whole migration: an older board in a drawer does not become
     * unreadable, it becomes a board with no stated physics. */
    get_i32(h, "wmm", &out->width_mm, 0);
    get_i32(h, "hmm", &out->height_mm, 0);
    get_i32(h, "dmm", &out->diagonal_mm, 0);
    get_i32(h, "pxa", &out->pixel_aspect, 0);   /* @req HW-95 */
    get_i32(h, "blhz", &out->backlight_pwm_hz, 0);   /* @req HW-180 */
    get_str(h, "shape", out->shape, sizeof(out->shape));
    get_epd(h, out);
    get_str(h, "tctrl", out->touch_controller, sizeof(out->touch_controller));
    get_str(h, "src", out->src, sizeof(out->src));   /* @req DEV-28 */
    load_expander(h, out);
    load_power(h, out);
    load_outputs(h, out);
    load_wake(h, out);
    load_parts(h, out);
    load_scan_timing(h, out);
    out->from_nvs = true;
    nvs_close(h);
    return ESP_OK;
}

static void nvs_up(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

esp_err_t panel_config_load(panel_config_t *out)
{
    nvs_up();
    esp_err_t got = read_ns(NS, out);
    if (got == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "no stored configuration");
        unset(out, "no stored configuration");
        return got;
    }
    if (got == ESP_OK && !out->id[0]) {
        got = ESP_ERR_INVALID_STATE;
    }
    if (got != ESP_OK) {
        /* A namespace with no id in it is not a configuration. Treating a
         * half-written one as usable is how a panel comes up driving a bus
         * that is not there. */
        ESP_LOGW(TAG, "stored configuration is incomplete");
        unset(out, "the stored configuration has no id");
        return got;
    }

    /* An rgb configuration with no pixel clock is not a configuration. There
     * is no controller to ask for a default and nothing to fall back on: the
     * panel would be handed a zero clock and shift nothing, which looks
     * exactly like a dead board. */
    if (bus_scans(out->bus) && out->rgb.pclk_hz <= 0) {
        ESP_LOGW(TAG, "stored rgb configuration carries no pixel clock");
        unset(out, "the stored configuration has no pixel clock");
        return ESP_ERR_INVALID_STATE;
    }
    if (!panel_config_describes_panel(out)) {
        ESP_LOGW(TAG, "stored configuration does not describe a panel "
                      "(%dx%d, first signal %d)",
                 out->width, out->height, out->sig[0]);
        unset(out, out->width <= 0 || out->height <= 0 ? "the stored configuration has no panel size"
                                                       : "the stored configuration has no first signal pin");
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/* @req WEB-3 begin */
static void put_i32(nvs_handle_t h, const char *k, int v)
{
    nvs_set_i32(h, k, (int32_t) v);
}

/* `count` ints as `prefix`0, `prefix`1, ...: what the loaders read item by item (tools/test_page.js parses this form). */
static void put_list(nvs_handle_t handle, const char *prefix, const int *items, int count)
{
    for (int item = 0; item < count; item++) {
        char key[16];   /* NVS keys are at most 15 characters */
        int length = snprintf(key, sizeof(key), "%s%d", prefix, item);
        if (length > 0 && length < (int) sizeof(key)) {
            put_i32(handle, key, items[item]);
        }
    }
}

/* @req HW-70 */
static void put_rotation(nvs_handle_t handle, const panel_config_t *config)
{
    put_i32(handle, "rotm", config->rotation_mount);
    put_i32(handle, "rot", config->rotation);
    nvs_set_str(handle, "rotby", config->rotate_by);
    put_i32(handle, "madctl", config->madctl);
}

static void put_bool(nvs_handle_t h, const char *k, bool v)
{
    nvs_set_u8(h, k, v ? 1 : 0);
}

/* The texts of pins and parts the panel drives from boot. */
static void store_driven_pins(nvs_handle_t handle, const panel_config_t *config)
{
    nvs_set_str(handle, "pwr", config->power_enable);   /* @req HW-83 */
    nvs_set_str(handle, "out", config->outputs);        /* @req HW-172 */
    nvs_set_str(handle, "wake", config->wake);          /* @req HW-173 */
    nvs_set_str(handle, "part", config->parts);         /* @req HW-172 */
}

/* The mirror of probe/main/handoff.c, and it has to stay one: the namespace
 * and every key name are the contract between the two projects, and a board
 * already in a drawer was written by whichever side was current when it was
 * probed. Changing a key here without changing it there does not fail - it
 * reads back a default and the panel comes up on a pin map missing one wire.
 *
 * This exists because the probe's own write no longer arrives. A merged image
 * fills the gap between the partition table and the app with 0xFF, and NVS is
 * in that gap, so flashing this application erases whatever the probe stored.
 * The configuration therefore comes back in from outside, and this is where
 * it lands. */
/* The RGB bus's timing and idle levels, under the keys the probe writes. */
static void store_rgb_timing(nvs_handle_t handle, const panel_config_t *config)
{
    put_i32(handle, "rpclk", config->rgb.pclk_hz);
    put_i32(handle, "rhpw", config->rgb.hpw);
    put_i32(handle, "rhbp", config->rgb.hbp);
    put_i32(handle, "rhfp", config->rgb.hfp);
    put_i32(handle, "rvpw", config->rgb.vpw);
    put_i32(handle, "rvbp", config->rgb.vbp);
    put_i32(handle, "rvfp", config->rgb.vfp);
    put_bool(handle, "rhsl", config->rgb.hsync_idle_low);
    put_bool(handle, "rvsl", config->rgb.vsync_idle_low);
    put_bool(handle, "rdeh", config->rgb.de_idle_high);
    put_bool(handle, "rpn", config->rgb.pclk_neg);
}

static esp_err_t store_ns(const char *ns, const panel_config_t *c)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }

    nvs_handle_t h;
    err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    /* Written whole, every time - the same rule the probe writes under. */
    nvs_erase_all(h);

    nvs_set_str(h, "id", c->id);
    nvs_set_str(h, "ctrl", c->controller);
    put_i32(h, "bus", (int) c->bus);
    put_i32(h, "w", c->width);
    put_i32(h, "h", c->height);
    put_i32(h, "dw", c->data_width);
    for (int i = 0; i < 8; i++) {
        char k[8];
        snprintf(k, sizeof(k), "s%d", i);
        put_i32(h, k, c->sig[i]);
    }
    for (int i = 0; i < 16; i++) {
        char k[8];
        snprintf(k, sizeof(k), "d%d", i);
        put_i32(h, k, c->data[i]);
    }
    put_bool(h, "bl_low", c->backlight_active_low);
    put_bool(h, "swap_xy", c->swap_xy);
    put_bool(h, "mirror_x", c->mirror_x);
    put_bool(h, "mirror_y", c->mirror_y);
    put_bool(h, "bgr", c->bgr);
    put_bool(h, "swap_bytes", c->swap_bytes);
    put_bool(h, "invert", c->invert);
    put_rotation(h, c);
    put_i32(h, "tsda", c->touch_sda);
    put_i32(h, "tscl", c->touch_scl);
    put_i32(h, "trst", c->touch_rst);
    put_i32(h, "tirq", c->touch_int);            /* @req HW-64 */
    put_i32(h, "tadr", c->touch_addr);
    put_i32(h, "tcs", c->touch_cs);              /* @req HW-40 */
    put_i32(h, "tmiso", c->touch_miso);
    put_list(h, "tcal", c->touch_calibration, 5);   /* @req HW-40 */
    put_i32(h, "wmm", c->width_mm);          /* @req HW-11 */
    put_i32(h, "hmm", c->height_mm);
    put_i32(h, "dmm", c->diagonal_mm);
    put_i32(h, "pxa", c->pixel_aspect);   /* @req HW-95 */
    put_i32(h, "blhz", c->backlight_pwm_hz);   /* @req HW-180 */
    nvs_set_str(h, "pxby", c->pixel_by);
    nvs_set_str(h, "dsicopy", c->dsi_copy);   /* @req HW-93 */
    nvs_set_str(h, "shape", c->shape);
    nvs_set_str(h, "tctrl", c->touch_controller);
    put_epd(h, c);
    store_rgb_timing(h, c);
    put_i32(h, "dln", c->dsi_lanes);
    put_i32(h, "dmbps", c->dsi_lane_mbps);
    put_i32(h, "dldo", c->dsi_ldo_chan);
    put_i32(h, "dldomv", c->dsi_ldo_mv);
    put_i32(h, "ics", c->init_spi[0]);
    put_i32(h, "isck", c->init_spi[1]);
    put_i32(h, "isda", c->init_spi[2]);
    put_list(h, "k", c->keys, 6);
    put_bool(h, "rrst", c->rgb.restart_vsync);
    put_i32(h, "rbb", c->rgb.bb_lines);
    put_i32(h, "gapx", c->gap_x);
    put_i32(h, "gapy", c->gap_y);
    nvs_set_str(h, "exp", c->expander);               /* @req HW-67 */
    put_i32(h, "expa", c->expander_address);
    put_i32(h, "exsda", c->expander_bus[0]);
    put_i32(h, "exscl", c->expander_bus[1]);
    put_list(h, "x", c->expander_pins, 7);
    put_i32(h, "exlow", c->expander_low);
    put_i32(h, "exup", c->expander_pull_up);
    nvs_set_str(h, "exhold", c->expander_holds);
    put_list(h, "sdio", c->coprocessor_pins, 7);     /* @req HW-88 */
    put_list(h, "bat", c->battery, 4);               /* @req HW-132 */
    store_driven_pins(h, c);
    nvs_set_str(h, "src", c->src);                   /* @req DEV-28: last, so tools/nvsimage.js's order holds */

    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t panel_config_store(const panel_config_t *c)
{
    esp_err_t err = store_ns(NS, c);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "stored %s (%s) %dx%d", c->id, c->controller,
                 c->width, c->height);
    }
    return err;
}

static esp_err_t erase_ns(const char *ns)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    nvs_erase_all(h);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t panel_config_forget(void)
{
    return erase_ns(NS);
}
/* @req end */

/* ------------------------------------------- the one before
 *
 * @req DEV-29 @req HW-73. "panelprev" holds the last confirmed configuration while a proposal is on trial, else the
 * one the last setup line replaced; written whole like "panelcfg", and no id in it means the board was not set up.
 * screen_confirm.c owns the trial. */
#define PREV_NS "panelprev"

esp_err_t panel_config_keep_previous(void)
{
    nvs_up();
    panel_config_t cur;
    esp_err_t got = read_ns(NS, &cur);
    if (got == ESP_OK) {
        return store_ns(PREV_NS, &cur);
    }
    return erase_ns(PREV_NS);   /* an empty "panelprev": nothing was stored before */
}

esp_err_t panel_config_previous(panel_config_t *out)
{
    nvs_up();
    return read_ns(PREV_NS, out);
}

esp_err_t panel_config_forget_previous(void)
{
    nvs_up();
    return erase_ns(PREV_NS);
}

esp_err_t panel_config_restore(char *id, size_t n)
{
    nvs_up();
    nvs_handle_t h;
    if (nvs_open(PREV_NS, NVS_READONLY, &h) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;        /* no setup line ever replaced one */
    }
    nvs_close(h);
    panel_config_t *pair = malloc(2 * sizeof(*pair));   /* on the stack the pair overflowed sim_ctrl's 6 KB */
    if (!pair) {
        return ESP_ERR_NO_MEM;
    }
    panel_config_t *previous = &pair[0], *current = &pair[1];
    esp_err_t had = read_ns(PREV_NS, previous), has = read_ns(NS, current);
    /* Swapped, so a second restore undoes the first. */
    esp_err_t result = has == ESP_OK ? store_ns(PREV_NS, current) : erase_ns(PREV_NS);
    if (result == ESP_OK) {
        result = had == ESP_OK ? store_ns(NS, previous) : erase_ns(NS);
    }
    strlcpy(id, had == ESP_OK ? previous->id : "", n);
    if (result == ESP_OK) {
        ESP_LOGW(TAG, "restored the previous configuration: %s", had == ESP_OK ? previous->id : "nothing (not set up)");
    }
    free(pair);
    return result;
}

/* @req HW-73 @req HW-72. One key at a time in a namespace of its own (the trial, the report queue, prefs), typed as
 * the page's NVS image and the probe write them. */
bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size)
{
    nvs_handle_t handle;
    if (nvs_open(space, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t length = size;
    bool got = nvs_get_str(handle, key, out, &length) == ESP_OK;
    nvs_close(handle);
    return got;
}

static void nvs_put(const char *space, const char *key, esp_err_t (*put)(nvs_handle_t, const char *, const void *),
                    const void *value)
{
    nvs_handle_t handle;
    if (power_flash_blocked() || nvs_open(space, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (put(handle, key, value) == ESP_OK) {
        nvs_commit(handle);
    }
    nvs_close(handle);
}

static esp_err_t put_text(nvs_handle_t handle, const char *key, const void *value) { return nvs_set_str(handle, key, value); }
static esp_err_t put_byte(nvs_handle_t handle, const char *key, const void *value) { return nvs_set_u8(handle, key, *(const uint8_t *) value); }
static esp_err_t put_count(nvs_handle_t handle, const char *key, const void *value) { return nvs_set_i32(handle, key, *(const int32_t *) value); }
static esp_err_t put_none(nvs_handle_t handle, const char *key, const void *value) { (void) value; return nvs_erase_key(handle, key); }

void panel_nvs_text_set(const char *space, const char *key, const char *value) { nvs_put(space, key, put_text, value); }
void panel_nvs_erase(const char *space, const char *key) { nvs_put(space, key, put_none, NULL); }

int panel_nvs_byte_get(const char *space, const char *key, int fallback)
{
    nvs_handle_t handle;
    uint8_t value = 0;
    if (nvs_open(space, NVS_READONLY, &handle) != ESP_OK) {
        return fallback;
    }
    bool got = nvs_get_u8(handle, key, &value) == ESP_OK;
    nvs_close(handle);
    return got ? value : fallback;
}

void panel_nvs_byte_set(const char *space, const char *key, int value)
{
    uint8_t byte = (uint8_t) value;
    nvs_put(space, key, put_byte, &byte);
}

uint32_t panel_nvs_count_get(const char *space, const char *key)
{
    nvs_handle_t handle;
    int32_t value = 0;
    if (nvs_open(space, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_i32(handle, key, &value);
        nvs_close(handle);
    }
    return value > 0 ? (uint32_t) value : 0;
}

void panel_nvs_count_set(const char *space, const char *key, uint32_t value)
{
    int32_t count = value > INT32_MAX ? INT32_MAX : (int32_t) value;
    nvs_put(space, key, put_count, &count);
}

/* Preferences live in their own namespace, and that is the whole reason this
 * pair exists rather than two more fields on panel_config_t: the probe writes
 * "panelcfg" whole, erase-all first, every time a board is re-measured, and a
 * navigation preference stored beside the pin numbers would be lost with them.
 * A person who chose the button bar because they cannot land a swipe should
 * not find it gone after a re-flash. "prefs" is written one key at a time and
 * nobody erases it. */
#define PREFS_NS "prefs"

void panel_pref_nav_load(char *out, size_t n)
{
    nvs_handle_t h;
    strlcpy(out, "gesture", n);
    if (nvs_open(PREFS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t len = n;
    if (nvs_get_str(h, "nav", out, &len) != ESP_OK) {
        strlcpy(out, "gesture", n);
    }
    nvs_close(h);
}

esp_err_t panel_pref_nav_store(const char *mode)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PREFS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "nav", mode);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* @req HW-46. The `epd` and `epdopt` keys of panelcfg, as `setup` writes them; these touch only their own key. */
bool panel_epd_tri(char *opt, size_t n)
{
    nvs_handle_t h;
    char choice[sizeof(((panel_config_t *) 0)->epd)] = "";
    opt[0] = '\0';
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t cn = sizeof(choice);
        nvs_get_str(h, "epdopt", opt, &n);
        nvs_get_str(h, "epd", choice, &cn);
        nvs_close(h);
    }
    return opt[0] && !strcmp(choice, "tricolour");
}

static esp_err_t epd_put(const char *choice)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    nvs_set_str(h, "epd", choice);
    nvs_set_u8(h, "epdstrike", 0);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t panel_epd_set(const char *choice)
{
    char opt[sizeof(((panel_config_t *) 0)->epd_opt)];
    panel_epd_tri(opt, sizeof opt);
    epdv_t v = epd_variant_parse(choice, opt[0] != '\0');
    return v == EPDV_PROVEN || v == EPDV_TRI ? epd_put(v == EPDV_TRI ? "tricolour" : "proven")
                                             : v == EPDV_UNDECLARED ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_INVALID_ARG;
}

/* A colour refresh ended: BUSY fell (completed) or the cap ran out. The last strike falls back to the proven driver. */
void panel_epd_strike(bool completed)
{
    nvs_handle_t h;
    uint8_t old = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_get_u8(h, "epdstrike", &old);
    int now = epd_variant_strike(old, completed);
    if (now != old) {
        nvs_set_u8(h, "epdstrike", (uint8_t) now);
    }
    panel_config_t before;
    bool fell_back = now >= EPD_VARIANT_STRIKES && panel_config_load(&before) == ESP_OK;
    if (now >= EPD_VARIANT_STRIKES) {
        nvs_set_str(h, "epd", "proven");
        nvs_set_u8(h, "epdstrike", 0);
        ESP_LOGW(TAG, "tri-colour driver left BUSY set %d times: back to the proven driver from the next boot", now);
    }
    nvs_commit(h);
    nvs_close(h);
    if (fell_back) {
        screen_confirm_carry(&before);   /* @req HW-73: the panel's own fallback is no install to test */
    }
}

/* ------------------------------------------------------- the display timeout
 *
 * @req UI-13
 *
 * The same shape as the navigation preference above, because it is the same
 * kind of thing: something a person chose, in the preferences namespace, kept
 * away from what the probe measured so that re-flashing a pin map cannot take
 * it away.
 *
 * The defaults are a wall panel's, and they are a decision rather than a
 * rounding. A minute of stillness is long enough that reading the clock from
 * across the room does not make the panel change under you, and three minutes
 * is short enough that a panel left alone overnight is not showing the same
 * pixels for nine hours - which is the burn-in the always-on design already
 * promises to mitigate. A picture frame and a light switch by the door want
 * opposite answers to both, and the role presets are where that difference
 * belongs; these are what a board with no role gets.
 */
#define PREF_DIM_S_DEFAULT  60
#define PREF_OFF_S_DEFAULT 180

void panel_pref_timeout_load(int *dim_s, int *off_s)
{
    int dim = PREF_DIM_S_DEFAULT, off = PREF_OFF_S_DEFAULT;
    nvs_handle_t h;

    if (nvs_open(PREFS_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t v;
        if (nvs_get_i32(h, "dim_s", &v) == ESP_OK) {
            dim = (int) v;
        }
        if (nvs_get_i32(h, "off_s", &v) == ESP_OK) {
            off = (int) v;
        }
        nvs_close(h);
    }

    if (dim < 0) {
        dim = 0;
    }
    if (off < 0) {
        off = 0;
    }
    /* Off wins where the two overlap, so a dim that starts at or after it is
     * a state nothing can ever be in. Dropping it says out loud that this
     * panel has two states rather than pretending it has three. */
    if (off && dim >= off) {
        ESP_LOGW(TAG, "dim at %ds is not before off at %ds, so this panel "
                      "does not dim at all", dim, off);
        dim = 0;
    }
    *dim_s = dim;
    *off_s = off;
}

esp_err_t panel_pref_timeout_store(int dim_s, int off_s)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PREFS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_i32(h, "dim_s", (int32_t) (dim_s < 0 ? 0 : dim_s));
    if (err == ESP_OK) {
        err = nvs_set_i32(h, "off_s", (int32_t) (off_s < 0 ? 0 : off_s));
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* The FPS chart overlay's on/off choice - same namespace, same shape as the
 * pair above, and off (nothing stored) is also the shipped default: a board
 * nobody has ever tapped the row on shows no chart. @req UI-33 */
void panel_pref_fps_load(bool *out)
{
    *out = false;
    nvs_handle_t h;
    if (nvs_open(PREFS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v = 0;
    if (nvs_get_u8(h, "fps", &v) == ESP_OK) {
        *out = (v != 0);
    }
    nvs_close(h);
}

esp_err_t panel_pref_fps_store(bool on)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PREFS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "fps", on ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* @req UI-120. The backlight level: 0 when nothing is stored, else the i32 written; the caller judges its range. */
int panel_preference_backlight_load(void)
{
    int32_t level = 0;
    nvs_handle_t handle;
    if (nvs_open(PREFS_NS, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_i32(handle, "light", &level);
        nvs_close(handle);
    }
    return (int) level;
}

esp_err_t panel_preference_backlight_store(int level)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(PREFS_NS, NVS_READWRITE, &handle);
    if (result != ESP_OK) {
        return result;
    }
    result = nvs_set_i32(handle, "light", level);
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    return result;
}

/* @req UI-13
 *
 * What "off" means on this board, from the one physical fact the board data
 * already states. panel.h carries the argument and the seam; this is the
 * whole of the answer, and it is one line so that replacing it with #41's
 * `emission` is one line.
 *
 * A pin of -1 is how every optional signal in this struct says it is absent,
 * and the emulated panel says it for all seven. */
bool panel_darkens(const panel_config_t *c)
{
    return c && c->sig[panel_backlight_slot(c->bus)] >= 0;
}

static const char *config_origin(const panel_config_t *c)
{
    return c->from_nvs ? "as the probe measured it" : "NOT SET UP - send a setup line";
}

/* The pin map, in the names its bus gives the slots. */
static void report_pins(const panel_config_t *c)
{
    if (c->bus == PANEL_BUS_SPI) {
        ESP_LOGI(TAG, "  sck %d mosi %d miso %d cs %d dc %d rst %d bl %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->sig[6]);
    } else if (c->bus == PANEL_BUS_RGB) {     /* @req HW-40: rgb names, not i80's - bl is slot 4 here */
        ESP_LOGI(TAG, "  de %d vsync %d hsync %d pclk %d bl %d, %d data lines, %d Hz, rgbrst %d bb %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4], c->data_width,
                 c->rgb.pclk_hz, c->rgb.restart_vsync, c->rgb.bb_lines);
    } else if (c->bus == PANEL_BUS_QSPI) {   /* @req HW-68 */
        ESP_LOGI(TAG, "  sck %d d0 %d d1 %d d2 %d d3 %d cs %d rst %d bl %d", c->sig[0], c->sig[1], c->sig[2],
                 c->sig[3], c->sig[4], c->sig[5], c->sig[6], c->sig[7]);
    } else if (c->bus == PANEL_BUS_DSI) {
        ESP_LOGI(TAG, "  rst %d bl %d, %d lanes at %d Mbps, dpi %d Hz", c->sig[0], c->sig[1],
                 c->dsi_lanes, c->dsi_lane_mbps, c->rgb.pclk_hz);
    } else {
        ESP_LOGI(TAG, "  wr %d rd %d dc %d cs %d rst %d bl %d, %d data lines",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->data_width);
    }
}

void panel_config_report(const panel_config_t *c)
{
    ESP_LOGI(TAG, "%s (%s) %dx%d %s, %s",
             c->id, c->controller, c->width, c->height,
             c->bus == PANEL_BUS_SPI ? "spi" : c->bus == PANEL_BUS_DSI ? "mipi-dsi"
             : c->bus == PANEL_BUS_RGB ? "rgb" : c->bus == PANEL_BUS_QSPI ? "qspi" : "i80",
             config_origin(c));
    report_pins(c);
    ESP_LOGI(TAG, "  swap_xy %d mirror_x %d mirror_y %d bgr %d swap_bytes %d, rotation %d mounted %d by %s",
             c->swap_xy, c->mirror_x, c->mirror_y, c->bgr, c->swap_bytes, c->rotation, c->rotation_mount,
             c->rotate_by[0] ? c->rotate_by : "auto");   /* @req HW-70 */
    if (c->touch_cs >= 0) {                      /* @req HW-40 */
        ESP_LOGI(TAG, "  touch %s on the panel's spi bus, cs %d miso %d", c->touch_controller,
                 c->touch_cs, c->touch_miso);
    } else {
        ESP_LOGI(TAG, "  touch %s", c->touch_sda >= 0 ? "on the I2C bus the probe found" : "none");
    }
    report_keys(c);
    /* @req HW-11. Printed beside the pin map rather than only when a density
     * is asked for, because "what does this board think it is" is one
     * question and the answer is incomplete without its physics. */
    if (c->width_mm > 0 && c->height_mm > 0) {
        ESP_LOGI(TAG, "  %dx%d mm of glass, %s", c->width_mm, c->height_mm,
                 c->shape[0] ? c->shape : "shape not stated");
    } else if (c->diagonal_mm > 0) {
        ESP_LOGI(TAG, "  %d mm of diagonal, %s", c->diagonal_mm,
                 c->shape[0] ? c->shape : "shape not stated");
    } else {
        ESP_LOGW(TAG, "  no physical size stated, so every millimetre in "
                      "lumilang/TOUCH.md is converted at a guess");
    }
}

/* @req UI-1 @req HW-11
 *
 * Density, which is the unit lumilang/TOUCH.md is written in.
 *
 * A touch target is a property of the finger and not of the framebuffer, so
 * the guide states sizes in millimetres and something has to convert them. The
 * arithmetic is the diagonal in pixels over the diagonal in inches; the only
 * interesting part is where the diagonal in inches comes from, and what
 * happens when the board never said how big it is.
 *
 * 150 is mid-range for the rectangular boards this project owns - they measure
 * 167, 165 and 133 - so a panel that was never told still lays out sensibly.
 * It is wrong for a round panel by a factor of three, which is exactly why it
 * is logged rather than assumed quietly: on a 1.43" AMOLED the true density is
 * 461, and a target sized against 150 comes out at a quarter of a fingertip.
 */

/* The diagonal in millimetres: Pythagoras on the width-and-height pair, else `dmm`, else 0; one density for the panel,
 * which is what lumilang_set_dpi() takes. */
static double physical_diag_mm(const panel_config_t *c)
{
    if (c->width_mm > 0 && c->height_mm > 0) {
        return sqrt((double) c->width_mm * c->width_mm +
                    (double) c->height_mm * c->height_mm);
    }
    return c->diagonal_mm > 0 ? (double) c->diagonal_mm : 0.0;
}

int panel_dpi(const panel_config_t *c)
{
    static bool said;

    double mm = c ? physical_diag_mm(c) : 0.0;
    if (!c || mm <= 0 || c->width <= 0 || c->height <= 0) {
        if (!said) {
            said = true;
            ESP_LOGW(TAG, "no physical size for this panel, so %d dpi is "
                          "assumed and touch targets in millimetres come out "
                          "the wrong size. Set panel.width_mm and "
                          "panel.height_mm, or panel.diagonal_mm, in "
                          "boards/*.yml.", PANEL_DPI_DEFAULT);
        }
        return PANEL_DPI_DEFAULT;
    }

    double diag_px = sqrt((double) c->width * c->width +
                          (double) c->height * c->height);
    double diag_in = mm / 25.4;
    int dpi = (int) ((diag_px / diag_in) + 0.5);

    if (!said) {
        said = true;
        if (c->width_mm > 0 && c->height_mm > 0) {
            ESP_LOGI(TAG, "panel is %dx%d over %dx%d mm: %d dpi, so 7 mm is "
                          "%d px", c->width, c->height, c->width_mm,
                     c->height_mm, dpi, (int) ((7.0 * dpi / 25.4) + 0.5));
        } else {
            ESP_LOGI(TAG, "panel is %dx%d over %d mm of diagonal: %d dpi, so "
                          "7 mm is %d px (a diagonal assumes square pixels; "
                          "a board that publishes its active area should "
                          "state width_mm and height_mm instead)",
                     c->width, c->height, c->diagonal_mm, dpi,
                     (int) ((7.0 * dpi / 25.4) + 0.5));
        }
    }
    return dpi;
}

/* @req HW-11
 *
 * Shape, which nothing can derive.
 *
 * Every other size class lumilang.c resolves comes out of the resolution. This
 * one cannot: 240x240 is a 1.28" round panel or a 2.4" square one, and the
 * framebuffer is identical. So `round` sat first in CLASS_ORDER from the day
 * size classes existed with nothing on a device able to turn it on, and a
 * document that patches on it was unreachable on hardware.
 *
 * "rect" is the assumption for a board that says nothing, and it is announced
 * for the same reason the density is: it is right for almost every panel and
 * wrong in a way nothing downstream can notice. A round panel silently
 * treated as rectangular puts its navigation in corners that are not there.
 */
const char *panel_shape(const panel_config_t *c)
{
    static bool said;

    if (c && c->shape[0]) {
        return c->shape;
    }
    if (!said) {
        said = true;
        ESP_LOGW(TAG, "this board does not say its shape, so rect is "
                      "assumed: on round glass, widgets land in corners it "
                      "lacks. Set panel.shape to rect or round in "
                      "boards/*.yml.");
    }
    return "rect";
}
