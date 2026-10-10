/* @req HW-1
 *
 * Reading what the probe found out.
 *
 * The probe is the only thing in this system that discovers anything. It
 * drives pins it has never seen, asks a person what happened, and narrows 154
 * candidate wirings down to one. That result is expensive - it costs a flash
 * cycle and somebody's attention - so it is written down where a differently
 * compiled binary can find it, rather than being printed and retyped.
 *
 * NVS survives an app flash. That is the whole trick: flash the probe, run it
 * once, flash this, and the panel already knows itself.
 */
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <math.h>

#include "panel.h"

/* Mid-range for the rectangular boards here (167, 165, 133). Stated as a
 * constant so the number that gets used when nothing is known is one
 * place, and one place to argue with. */
#define PANEL_DPI_DEFAULT 150

static const char *TAG = "cfg";

#define NS "panelcfg"

/* The board this falls back to when NVS is empty. It is a real board - the
 * one this app was developed against - and not a set of plausible-looking
 * numbers, because a fallback that half works is harder to diagnose than one
 * that fails cleanly. Change it, or better, run the probe. */
#if CONFIG_IDF_TARGET_ESP32P4
/* @req HW-10 @req HW-29. The one P4 board, boards/waveshare-p4-7b.yml (measured on that
 * board): EK79007 on 2 DSI lanes, rst 33, backlight 32 inverted, GT911 on I2C 7/8. */
static void fallback(panel_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->init_spi[0] = c->init_spi[1] = c->init_spi[2] = -1;
    strlcpy(c->id, "waveshare-p4-7b", sizeof(c->id));
    strlcpy(c->controller, "EK79007", sizeof(c->controller));
    c->bus = PANEL_BUS_DSI;
    c->width = 1024;
    c->height = 600;
    for (int i = 0; i < 8; i++) {
        c->sig[i] = -1;
    }
    for (int i = 0; i < 16; i++) {
        c->data[i] = -1;
    }
    c->sig[0] = 33;
    c->sig[1] = 32;
    c->backlight_active_low = true;      /* GPIO 32 feeds the boost's FB node: low is bright */
    c->dsi_lanes = 2;
    c->dsi_lane_mbps = 1000;
    c->dsi_ldo_chan = 3;
    c->dsi_ldo_mv = 2500;
    c->rgb = (panel_rgb_timing_t) {.pclk_hz = 52000000, .hpw = 10, .hbp = 160, .hfp = 160,
                                   .vpw = 1, .vbp = 23, .vfp = 12};
    c->touch_sda = 7;
    c->touch_scl = 8;
    c->touch_rst = -1;
    c->touch_cs = c->touch_miso = -1;
    strlcpy(c->touch_controller, "GT911", sizeof(c->touch_controller));
    c->diagonal_mm = 178;
    strlcpy(c->shape, "rect", sizeof(c->shape));
    c->from_nvs = false;
}
#else
static void fallback(panel_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->init_spi[0] = c->init_spi[1] = c->init_spi[2] = -1;
    strlcpy(c->id, "dlc35010r", sizeof(c->id));
    strlcpy(c->controller, "ILI9488", sizeof(c->controller));
    c->bus = PANEL_BUS_I80;
    c->width = 480;
    c->height = 320;
    /* wr rd dc cs rst bl - CS and RST are strapped on this board, hence -1 */
    c->sig[0] = 18; c->sig[1] = 48; c->sig[2] = 45;
    c->sig[3] = -1; c->sig[4] = -1; c->sig[5] = 46;
    static const int d[16] = {47, 21, 14, 13, 12, 11, 10, 9,
                              3,  8,  16, 15, 7,  6,  5,  4};
    memcpy(c->data, d, sizeof(d));
    c->data_width = 16;
    c->swap_xy = true;
    c->mirror_y = true;
    c->bgr = true;
    c->touch_sda = 38;
    c->touch_scl = 39;
    c->touch_rst = -1;
    c->touch_cs = c->touch_miso = -1;
    /* @req HW-11. The physics, transcribed from boards/dlc35010r.yml the same
     * way every pin above it was: 88.9 mm of diagonal - 3.5 in, the vendor's
     * own product name - rounded to whole millimetres, and a rectangular TFT.
     * 480x320 over 89 mm is 165 dpi, so a board that comes up on the
     * compiled-in configuration lays out at the density it actually has
     * rather than at the 150 fallback. tools/test_boards.py checks this pair
     * against the board file, because a hand-copied fact is a fact that can
     * drift. */
    c->diagonal_mm = 89;
    strlcpy(c->shape, "rect", sizeof(c->shape));
    c->from_nvs = false;
}
#endif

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
    case PANEL_BUS_SPI: return 6;    /* sck mosi miso cs dc rst BL busy */
    case PANEL_BUS_RGB: return 4;    /* de vsync hsync pclk BL */
    case PANEL_BUS_DSI: return 1;    /* rst BL */
    default:            return 5;    /* wr rd dc cs rst BL */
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
}

/* A bus with no controller holding the frame: the host restates it every frame. */
static bool bus_scans(panel_bus_t b)
{
    return b == PANEL_BUS_RGB || b == PANEL_BUS_DSI;
}

esp_err_t panel_config_load(panel_config_t *out)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGW(TAG, "no stored configuration - using the compiled-in board");
        fallback(out);
        return ESP_ERR_NOT_FOUND;
    }

    memset(out, 0, sizeof(*out));
    size_t n = sizeof(out->id);
    if (nvs_get_str(h, "id", out->id, &n) != ESP_OK) {
        /* A namespace with no id in it is not a configuration. Treating a
         * half-written one as usable is how a panel comes up driving a bus
         * that is not there. */
        nvs_close(h);
        ESP_LOGW(TAG, "stored configuration is incomplete - using the "
                      "compiled-in board");
        fallback(out);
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
    get_i32(h, "tsda", &out->touch_sda, -1);
    get_i32(h, "tscl", &out->touch_scl, -1);
    get_i32(h, "trst", &out->touch_rst, -1);
    get_i32(h, "tcs", &out->touch_cs, -1);       /* @req HW-40 */
    get_i32(h, "tmiso", &out->touch_miso, -1);
    /* @req HW-11. A stored configuration written before these existed simply
     * has none of them, which reads back as 0 and "" - a board that says
     * nothing, which panel_dpi() and panel_shape() already handle out loud.
     * That is the whole migration: an older board in a drawer does not become
     * unreadable, it becomes a board with no stated physics. */
    get_i32(h, "wmm", &out->width_mm, 0);
    get_i32(h, "hmm", &out->height_mm, 0);
    get_i32(h, "dmm", &out->diagonal_mm, 0);
    get_str(h, "shape", out->shape, sizeof(out->shape));
    get_str(h, "tctrl", out->touch_controller, sizeof(out->touch_controller));
    get_str(h, "src", out->src, sizeof(out->src));   /* @req DEV-28 */
    load_scan_timing(h, out);
    out->from_nvs = true;
    nvs_close(h);

    /* An rgb configuration with no pixel clock is not a configuration. There
     * is no controller to ask for a default and nothing to fall back on: the
     * panel would be handed a zero clock and shift nothing, which looks
     * exactly like a dead board. */
    if (bus_scans(out->bus) && out->rgb.pclk_hz <= 0) {
        ESP_LOGW(TAG, "stored rgb configuration carries no pixel clock - "
                      "using the compiled-in board");
        fallback(out);
        return ESP_ERR_INVALID_STATE;
    }
    if (out->width <= 0 || out->height <= 0 || out->sig[0] < 0) {
        ESP_LOGW(TAG, "stored configuration does not describe a panel "
                      "(%dx%d, first signal %d) - using the compiled-in board",
                 out->width, out->height, out->sig[0]);
        fallback(out);
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/* @req WEB-3 begin */
static void put_i32(nvs_handle_t h, const char *k, int v)
{
    nvs_set_i32(h, k, (int32_t) v);
}

static void put_bool(nvs_handle_t h, const char *k, bool v)
{
    nvs_set_u8(h, k, v ? 1 : 0);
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
esp_err_t panel_config_store(const panel_config_t *c)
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
    err = nvs_open(NS, NVS_READWRITE, &h);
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
    put_i32(h, "tsda", c->touch_sda);
    put_i32(h, "tscl", c->touch_scl);
    put_i32(h, "trst", c->touch_rst);
    put_i32(h, "tcs", c->touch_cs);              /* @req HW-40 */
    put_i32(h, "tmiso", c->touch_miso);
    put_i32(h, "wmm", c->width_mm);          /* @req HW-11 */
    put_i32(h, "hmm", c->height_mm);
    put_i32(h, "dmm", c->diagonal_mm);
    nvs_set_str(h, "shape", c->shape);
    nvs_set_str(h, "tctrl", c->touch_controller);
    put_i32(h, "rpclk", c->rgb.pclk_hz);
    put_i32(h, "rhpw", c->rgb.hpw);
    put_i32(h, "rhbp", c->rgb.hbp);
    put_i32(h, "rhfp", c->rgb.hfp);
    put_i32(h, "rvpw", c->rgb.vpw);
    put_i32(h, "rvbp", c->rgb.vbp);
    put_i32(h, "rvfp", c->rgb.vfp);
    put_bool(h, "rhsl", c->rgb.hsync_idle_low);
    put_bool(h, "rvsl", c->rgb.vsync_idle_low);
    put_bool(h, "rdeh", c->rgb.de_idle_high);
    put_bool(h, "rpn", c->rgb.pclk_neg);
    put_i32(h, "dln", c->dsi_lanes);
    put_i32(h, "dmbps", c->dsi_lane_mbps);
    put_i32(h, "dldo", c->dsi_ldo_chan);
    put_i32(h, "dldomv", c->dsi_ldo_mv);
    put_i32(h, "ics", c->init_spi[0]);
    put_i32(h, "isck", c->init_spi[1]);
    put_i32(h, "isda", c->init_spi[2]);
    put_bool(h, "rrst", c->rgb.restart_vsync);
    put_i32(h, "rbb", c->rgb.bb_lines);
    nvs_set_str(h, "src", c->src);                   /* @req DEV-28: last, so tools/nvsimage.js's order holds */

    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "stored %s (%s) %dx%d", c->id, c->controller,
                 c->width, c->height);
    }
    return err;
}

esp_err_t panel_config_forget(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    nvs_erase_all(h);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}
/* @req end */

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

/* @req HW-40. Five i32 keys rather than a blob: every NVS this file is built against has those. */
static const char *const TCAL_KEYS[5] = {"tcx0", "tcx1", "tcy0", "tcy1", "tcsw"};

bool panel_pref_tcal_load(int out[5])
{
    nvs_handle_t h;
    if (nvs_open(PREFS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = true;
    for (int i = 0; i < 5 && ok; i++) {
        int32_t v = 0;
        ok = nvs_get_i32(h, TCAL_KEYS[i], &v) == ESP_OK;
        out[i] = v;
    }
    nvs_close(h);
    return ok;
}

esp_err_t panel_pref_tcal_store(const int cal[5])
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PREFS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    for (int i = 0; i < 5 && err == ESP_OK; i++) {
        err = nvs_set_i32(h, TCAL_KEYS[i], cal[i]);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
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

void panel_config_report(const panel_config_t *c)
{
    ESP_LOGI(TAG, "%s (%s) %dx%d %s, %s",
             c->id, c->controller, c->width, c->height,
             c->bus == PANEL_BUS_SPI ? "spi" : c->bus == PANEL_BUS_DSI ? "mipi-dsi"
                                             : c->bus == PANEL_BUS_RGB ? "rgb" : "i80",
             c->from_nvs ? "as the probe measured it"
                         : "COMPILED IN - run the probe to replace this");
    if (c->bus == PANEL_BUS_SPI) {
        ESP_LOGI(TAG, "  sck %d mosi %d miso %d cs %d dc %d rst %d bl %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->sig[6]);
    } else if (c->bus == PANEL_BUS_RGB) {     /* @req HW-40: rgb names, not i80's - bl is slot 4 here */
        ESP_LOGI(TAG, "  de %d vsync %d hsync %d pclk %d bl %d, %d data lines, %d Hz, rgbrst %d bb %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4], c->data_width,
                 c->rgb.pclk_hz, c->rgb.restart_vsync, c->rgb.bb_lines);
    } else if (c->bus == PANEL_BUS_DSI) {
        ESP_LOGI(TAG, "  rst %d bl %d, %d lanes at %d Mbps, dpi %d Hz", c->sig[0], c->sig[1],
                 c->dsi_lanes, c->dsi_lane_mbps, c->rgb.pclk_hz);
    } else {
        ESP_LOGI(TAG, "  wr %d rd %d dc %d cs %d rst %d bl %d, %d data lines",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->data_width);
    }
    ESP_LOGI(TAG, "  swap_xy %d mirror_x %d mirror_y %d bgr %d swap_bytes %d",
             c->swap_xy, c->mirror_x, c->mirror_y, c->bgr, c->swap_bytes);
    if (c->touch_cs >= 0) {                      /* @req HW-40 */
        ESP_LOGI(TAG, "  touch %s on the panel's spi bus, cs %d miso %d", c->touch_controller,
                 c->touch_cs, c->touch_miso);
    } else {
        ESP_LOGI(TAG, "  touch %s", c->touch_sda >= 0 ? "on the I2C bus the probe found" : "none");
    }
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

/* The physical diagonal in millimetres, from whichever statement the board
 * made, and 0 from a board that made none.
 *
 * The width-and-height pair wins where it exists, because it is the stronger
 * statement: a diagonal has to be combined with the resolution to get a
 * density, and doing that assumes the pixels are square. Deriving the
 * diagonal back out of the pair is not the same assumption - it is Pythagoras
 * on two measured lengths - and it keeps one density for the panel, which is
 * what lumilang_set_dpi() takes and what a millimetre in TOUCH.md means in
 * either axis. */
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
