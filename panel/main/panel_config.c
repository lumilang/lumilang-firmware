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
static void fallback(panel_config_t *c)
{
    memset(c, 0, sizeof(*c));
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
    c->from_nvs = false;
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

static bool get_bool(nvs_handle_t h, const char *k)
{
    uint8_t v = 0;
    return nvs_get_u8(h, k, &v) == ESP_OK && v;
}

int panel_backlight_slot(panel_bus_t bus)
{
    switch (bus) {
    case PANEL_BUS_SPI: return 6;    /* sck mosi miso cs dc rst BL */
    case PANEL_BUS_RGB: return 4;    /* de vsync hsync pclk BL */
    default:            return 5;    /* wr rd dc cs rst BL */
    }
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

    for (int i = 0; i < 7; i++) {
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
    n = sizeof(out->touch_controller);
    if (nvs_get_str(h, "tctrl", out->touch_controller, &n) != ESP_OK) {
        out->touch_controller[0] = '\0';
    }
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
    out->from_nvs = true;
    nvs_close(h);

    /* An rgb configuration with no pixel clock is not a configuration. There
     * is no controller to ask for a default and nothing to fall back on: the
     * panel would be handed a zero clock and shift nothing, which looks
     * exactly like a dead board. */
    if (out->bus == PANEL_BUS_RGB && out->rgb.pclk_hz <= 0) {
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
    for (int i = 0; i < 7; i++) {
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

void panel_config_report(const panel_config_t *c)
{
    ESP_LOGI(TAG, "%s (%s) %dx%d %s, %s",
             c->id, c->controller, c->width, c->height,
             c->bus == PANEL_BUS_SPI ? "spi" : "i80",
             c->from_nvs ? "as the probe measured it"
                         : "COMPILED IN - run the probe to replace this");
    if (c->bus == PANEL_BUS_SPI) {
        ESP_LOGI(TAG, "  sck %d mosi %d miso %d cs %d dc %d rst %d bl %d",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->sig[6]);
    } else {
        ESP_LOGI(TAG, "  wr %d rd %d dc %d cs %d rst %d bl %d, %d data lines",
                 c->sig[0], c->sig[1], c->sig[2], c->sig[3], c->sig[4],
                 c->sig[5], c->data_width);
    }
    ESP_LOGI(TAG, "  swap_xy %d mirror_x %d mirror_y %d bgr %d swap_bytes %d",
             c->swap_xy, c->mirror_x, c->mirror_y, c->bgr, c->swap_bytes);
    ESP_LOGI(TAG, "  touch %s",
             c->touch_sda >= 0 ? "on the I2C bus the probe found" : "none");
}

/* @req UI-1
 *
 * Density, which is the unit lumilang/TOUCH.md is written in.
 *
 * A touch target is a property of the finger and not of the framebuffer, so
 * the guide states sizes in millimetres and something has to convert them. The
 * arithmetic is the diagonal in pixels over the diagonal in inches; the only
 * interesting part is what happens when the board never said how big it is.
 *
 * 150 is mid-range for the rectangular boards this project owns - they measure
 * 167, 165 and 133 - so a panel that was never told still lays out sensibly.
 * It is wrong for a round panel by a factor of three, which is exactly why it
 * is logged rather than assumed quietly: on a 1.43" AMOLED the true density is
 * 461, and a target sized against 150 comes out at a quarter of a fingertip.
 */
int panel_dpi(const panel_config_t *c)
{
    static bool said;

    if (!c || c->diagonal_mm <= 0 || c->width <= 0 || c->height <= 0) {
        if (!said) {
            said = true;
            ESP_LOGW(TAG, "no physical size for this panel, so density is a "
                          "guess: assuming %d dpi. Touch targets asked for in "
                          "millimetres will be wrong in proportion - badly so "
                          "on a small dense panel. The board file's "
                          "diagonal_inch, or the flashing page, is where this "
                          "comes from.", PANEL_DPI_DEFAULT);
        }
        return PANEL_DPI_DEFAULT;
    }

    double diag_px = sqrt((double) c->width * c->width +
                          (double) c->height * c->height);
    double diag_in = c->diagonal_mm / 25.4;
    int dpi = (int) ((diag_px / diag_in) + 0.5);

    if (!said) {
        said = true;
        ESP_LOGI(TAG, "panel is %dx%d over %d mm: %d dpi, so 7 mm is %d px",
                 c->width, c->height, c->diagonal_mm, dpi,
                 (int) ((7.0 * dpi / 25.4) + 0.5));
    }
    return dpi;
}
