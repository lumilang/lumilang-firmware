/* @req PLG-30
 *
 * The panel, as a lump of memory.
 *
 * panel/main/panel_display.c and panel/main/board_qemu.c are *replaced* by
 * this file rather than shimmed, and the difference matters. A shim would
 * mean keeping esp_lcd, two touch controllers, an RGB bus and a DMA-capable
 * heap answering on a host, all of it in service of a driver whose whole
 * output is "these pixels, at this size". board.h already draws the line the
 * project wants drawn - everything above it is portable application code -
 * so the honest thing on a host is to answer board.h and stop.
 *
 * What that buys is the same thing tier 2 bought: the geometry is an argument.
 * A real board has one panel and the only way to see a second is to build a
 * second image. Here `panel_config_t` arrives from panel_config_load(), which
 * reads a store a scenario wrote, so the size, the diagonal and therefore the
 * density are all things the caller chose - and the OS goes through its own
 * panel_dpi() to convert them, which is the arithmetic that would otherwise
 * only ever run on hardware.
 *
 * What it costs is every fact about a display bus. No pin is driven, no
 * controller is initialised, nothing is sent over SPI, i80 or RGB, and a
 * configuration that would put the backlight on the wrong pin or shift a
 * whole frame by one pixel clock is a configuration this file accepts without
 * comment. panel_display.c is 397 lines and none of them run here.
 * plugin/host/README.md says so again where it will be read.
 */
#include "knob.h"
#include "board_io_backlight.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ctrl_channel.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "host_board.h"
#include "epd_frame.h"
#include "fb_format.h"
#include "panel.h"
#include "panel_rotation.h"

static const char *TAG = "board";

/* Weak, with ctrl_init()/ctrl_service() below: a build that links the real
 * panel/main/ctrl_channel.c (the APK, DEV-17) takes its definitions. */
__attribute__((weak)) board_pointer_t g_board_pointer;

static uint8_t     *s_rgb;
static int          s_frame_bytes = 3;   /* s_rgb's bytes a pixel: 3 RGB, 4 RGBA */
static uint32_t     s_flushes;
static void        *s_draw;
static int          s_w, s_h;
static lv_display_t *s_disp;
static bool          s_backlight;
static bool          s_dims, s_active_low;
static board_io_backlight_path_t s_path;
static int           s_light_level;
static int           s_bl_changes;
static char          s_shape[8] = "rect";
/* @req UI-96. HOST_EPD=1 (harness.py os --epd): a 1-bit e-paper board, drawn
 * through panel_display.c's own epd_frame.h. */
static bool          s_epd;
static uint8_t      *s_packed;
static uint32_t      s_epd_grey;

/* A full-frame draw buffer's bytes: the native format's pixels (2 at the chips' 16 bits, 4 at the Android build's 32, APP-28), rounded up to LVGL's word. */
static size_t frame_draw_bytes(int width, int height)
{
    return (fb_band_bytes(LV_COLOR_FORMAT_NATIVE, width, height) + 3) & ~(size_t) 3;
}

/* host_render.c's conversion (fb_format.h): an OS screenshot and a plugin screenshot are the same picture. */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    lv_area_t landed;
    px = panel_rotation_flush(area, px, &landed);   /* @req HW-70: s_rgb is the glass, unturned */
    if (s_frame_bytes == 4) {   /* a constant width a call, so the compiler vectorises each row (APP-14) */
        fb_flush(LV_COLOR_FORMAT_NATIVE, &landed, px, s_rgb, s_w, 4);
    } else {
        fb_flush(LV_COLOR_FORMAT_NATIVE, &landed, px, s_rgb, s_w, 3);
    }
    s_flushes++;
    lv_display_flush_ready(disp);
}

/* The picture is the packed frame the controller would get, a pixel that was
 * neither black nor white painted red where it landed. */
static void flush_epd(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    s_epd_grey = epd_frame_pack(px, s_w, s_h, s_packed);
    size_t stride = lv_draw_buf_width_to_stride((uint32_t) s_w, LV_COLOR_FORMAT_L8), row = (size_t) (s_w + 7) / 8;
    for (int y = 0; y < s_h; y++) {
        for (int x = 0; x < s_w; x++) {
            uint8_t level = px[y * stride + x], *o = s_rgb + ((size_t) y * s_w + x) * s_frame_bytes;
            uint8_t ink = (s_packed[y * row + x / 8] >> (7 - x % 8) & 1) * 0xff;
            bool grey = level != 0 && level != 255;
            o[0] = grey ? 0xff : ink;
            o[1] = o[2] = grey ? 0 : ink;
            if (s_frame_bytes == 4) o[3] = 0xff;
        }
    }
    (void) area;
    s_flushes++;
    lv_display_flush_ready(disp);
}

static uint32_t tick_cb(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

/* The pointer LVGL reads. g_board_pointer is written by whichever touch
 * source a board has; on this one that source is a test. */
static void touch_read(void)
{
    lumilang_input(g_board_pointer.x, g_board_pointer.y, g_board_pointer.pressed, lv_tick_get());   /* @req UI-113 */
}

static esp_err_t bring_up_doc(int w, int h)
{
    if (w < 32 || h < 32) {
        return ESP_ERR_INVALID_ARG;
    }
    /* lv_init() lives here because it lives in panel_display.c on the device:
     * on the hardware path main.c never calls it, the display driver does.
     * Moving it would be a change to the OS's boot order, which is the thing
     * this tier exists to run unchanged. Before the sizes: a stride is 0 until then. */
    lv_init();
    lv_tick_set_cb(tick_cb);

    free(s_rgb);
    free(s_draw);
    free(s_packed);
    s_w = w;
    s_h = h;
    const char *epd = getenv("HOST_EPD");
    s_epd = epd && !strcmp(epd, "1");
    /* LVGL rounds a buffer's size up to CONFIG_LV_DRAW_BUF_ALIGN and refuses one smaller: an odd w*h (411x731) asserted. */
    size_t draw = s_epd ? epd_frame_bytes(w, h) : frame_draw_bytes(w, h);
    s_rgb = calloc((size_t) w * h, (size_t) s_frame_bytes);   // namecheck: ok the file's existing size names
    s_draw = malloc(draw);
    s_packed = s_epd ? malloc(epd_frame_packed_bytes(w, h)) : NULL;
    if (!s_rgb || !s_draw || (s_epd && !s_packed)) {
        return ESP_ERR_NO_MEM;
    }

    s_disp = lv_display_create(w, h);
    lv_display_set_flush_cb(s_disp, s_epd ? flush_epd : flush_cb);
    if (s_epd) {
        epd_frame_attach(s_disp, s_draw, draw);
    } else {
        lv_display_set_buffers(s_disp, s_draw, NULL, (uint32_t) draw, LV_DISPLAY_RENDER_MODE_FULL);
    }
    lv_display_set_default(s_disp);
    lumilang_set_shape(s_shape);
    return ESP_OK;
}

#if LUMILANG_DENSITY
/* @req DEV-19: the document is w x h; a density-d panel is d x that in pixels. What bring_up_doc()
 * made at 1x is remade here at d x, in host_render.c's order (theme after the 1x display). */

static int s_density = 1;      /* the caller's choice, never the display's */

void host_board_set_density(int d)
{
    s_density = d == 2 ? 2 : 1;
}

static esp_err_t densify(void)
{
    if (s_density == 1) {
        return ESP_OK;
    }
    if (s_epd) {
        return ESP_ERR_NOT_SUPPORTED;   /* s_packed and epd_frame_attach() are sized at 1x */
    }
    free(s_rgb);
    free(s_draw);
    s_w *= s_density;
    s_h *= s_density;
    s_rgb = calloc((size_t) s_w * s_h, (size_t) s_frame_bytes);   // namecheck: ok the file's existing size names
    s_draw = malloc(frame_draw_bytes(s_w, s_h));
    if (!s_rgb || !s_draw) {
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_resolution(s_disp, s_w, s_h);
    lv_display_set_buffers(s_disp, s_draw, NULL, (uint32_t) frame_draw_bytes(s_w, s_h),
                           LV_DISPLAY_RENDER_MODE_FULL);
    lumilang_set_density(s_density);
    return ESP_OK;
}
#endif

static esp_err_t bring_up(int w, int h)
{
    esp_err_t err = bring_up_doc(w, h);
#if LUMILANG_DENSITY
    if (err == ESP_OK) {
        err = densify();
    }
#endif
    return err;
}

/* ------------------------------------------------------------- board.h */

esp_err_t board_display_init(lv_display_t **out_disp)
{
    esp_err_t err = bring_up(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    if (err == ESP_OK && out_disp) {
        *out_disp = s_disp;
    }
    return err;
}

esp_err_t board_touch_init(void)
{
    if (!s_disp) {
        return ESP_ERR_INVALID_STATE;
    }
    return lumilang_pointer_start(touch_read) ? ESP_OK : ESP_ERR_NO_MEM;
}

/* --------------------------------------- panel.h, the hardware boot path */

/* @req UI-115. As panel_display.c's store_rotation(): the turn goes into the stored configuration the boot reads. */
static esp_err_t store_rotation(int degrees, const char *rotate_by)
{
    panel_config_t config;
    esp_err_t result = panel_config_load(&config);
    if (result != ESP_OK) {
        return result;
    }
    config.rotation = degrees;
    strlcpy(config.rotate_by, rotate_by, sizeof config.rotate_by);
    return panel_config_store(&config);
}

esp_err_t panel_display_start(const panel_config_t *c)
{
    if (!c) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = bring_up(c->width, c->height);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%dx%d is not a panel this harness can make", c->width,
                 c->height);
        return err;
    }
    /* @req HW-11
     *
     * The same call panel_display.c makes at the same point, with one
     * difference that is the whole point of this tier: `--shape round` is how
     * a document drawn for a round panel can be looked at at all, and there is
     * no board here to contradict it. So a board that states a shape wins -
     * that is a fact about a panel - and where a scenario's board says
     * nothing, the shape the harness was asked for stands rather than being
     * overwritten with an assumed "rect".
     *
     * bring_up() has already applied the harness's shape; this only replaces
     * it when the configuration is carrying a real one. */
    if (c->shape[0]) {
        lumilang_set_shape(c->shape);
    }
    /* Dark until there is something to show, which is what panel_display.c
     * does and what makes the first backlight change observable. */
    panel_display_backlight(false);
    board_touch_init();
    /* @req HW-70 @req UI-18. No controller here: every turn is panel_display.c's CPU path, through real LVGL,
     * so harness.py os --rotate shows the glass turned. The turn is stored in the fake NVS (UI-115). */
    panel_rotation_start(&(panel_rotation_port_t) {
        .display = s_disp, .width = s_w, .height = s_h, .bus = s_epd ? "epd" : "rgb",
        .wiring = {c->swap_xy, c->mirror_x, c->mirror_y},
        .degrees = c->rotation, .mount = c->rotation_mount, .rotate_by = c->rotate_by,
        .flush_turns = !s_epd, .buffer_kept = true, .buffer_bytes = (size_t) s_w * (size_t) s_h * 2,
        .store = store_rotation,
    });
    if (c->width_mm > 0 && c->height_mm > 0) {
        ESP_LOGI(TAG, "%s: %dx%d over %dx%d mm, %s, in memory", c->id,
                 c->width, c->height, c->width_mm, c->height_mm,
                 lumilang_shape());
    } else {
        ESP_LOGI(TAG, "%s: %dx%d over %d mm of diagonal, %s, in memory", c->id,
                 c->width, c->height, c->diagonal_mm, lumilang_shape());
    }
    return ESP_OK;
}

/* Only under HOST_EPD=1; otherwise the display class comes from
 * LUMILANG_THEME_DISPLAY (lumilang_theme.c), not from the port. */
bool panel_display_is_epd(void)
{
    return s_epd;
}

const char *panel_display_epd_palette(void)
{
    return NULL;   /* the host board is black and white; host_render.c draws a colour one */
}


/* @req DEV-28 */
void panel_display_describe(panel_display_desc_t *out)
{
    *out = (panel_display_desc_t) {.ctrl = "host", .bus = "virtual", .wire = s_epd ? "bw" : "rgb565",
                                   .bits = s_epd ? 1 : 16, .buf = "partial", .buf_mem = "internal", .bufs = 1};
}
bool panel_display_epd_check(struct epd_check *out) { (void) out; return false; }   /* no e-paper here. @req HW-133 */
void panel_display_full_next(void) {}   /* the host frame is always whole. @req HW-39 */

void panel_display_backlight(bool on)
{
    if (on != s_backlight) {
        s_bl_changes++;
    }
    s_backlight = on;
}

void panel_display_light(bool lit)   /* @req HW-176: no controller to blank here */
{
    panel_display_backlight(lit);
}

/* @req UI-120. A scenario's panel may dim (`panel: {dimmable: true}`); the level it was last told to show is read back. */
bool panel_display_dims(void)
{
    return s_dims;
}

void panel_display_backlight_level(int level)
{
    s_light_level = level;
}

/* ----------------------------------------------------- what the driver reads */

const uint8_t *host_board_rgb(void)     { return s_rgb; }
void host_board_set_frame_bytes(int bytes) { s_frame_bytes = bytes == 4 ? 4 : 3; }
int host_board_width(void)              { return s_w; }
int host_board_height(void)             { return s_h; }
int host_board_backlight_changes(void)  { return s_bl_changes; }
uint32_t host_board_epd_grey(void)      { return s_epd_grey; }
bool host_board_backlight(void)         { return s_backlight; }
int host_board_light_level(void)        { return s_light_level; }

void host_board_set_backlight(const char *controller, int pin, int rate, bool expander, bool active_low)
{
    board_io_backlight_wiring_t wiring = {.kind = board_io_panel_kind(controller), .pin = pin, .expander = expander, .pwm_hz = rate};
    s_path = board_io_backlight_path(&wiring);
    s_active_low = active_low;
    s_dims = board_io_backlight_dims(s_path);
}

int host_board_light_drive(void)
{
    if (s_path == BOARD_IO_BACKLIGHT_COMMAND) {
        return board_io_backlight_command_value(s_light_level);
    }
    return s_path == BOARD_IO_BACKLIGHT_PWM ? (int) board_io_backlight_duty(s_light_level, s_active_low) : -1;
}

void host_board_set_shape(const char *shape)
{
    snprintf(s_shape, sizeof(s_shape), "%s", shape ? shape : "rect");
}

/* @req HW-33. Keys a scenario holds, by GPIO: what board_key_held() reads on this tier. */
static uint64_t s_keys_held;

esp_err_t board_key_init(int gpio)
{
    return gpio >= 0 && gpio < 64 ? ESP_OK : ESP_ERR_INVALID_ARG;
}

bool board_key_held(int gpio)
{
    return gpio >= 0 && gpio < 64 && (s_keys_held >> gpio & 1);
}

void host_board_key(int gpio, bool held)
{
    s_keys_held = held ? s_keys_held | 1ULL << gpio : s_keys_held & ~(1ULL << gpio);
}

/* @req HW-42. The knob of a scenario's board, on the real decoder. */
static knob_t s_knob;
static int s_clicks;

esp_err_t board_knob_open(int a, int b, int edges)
{
    if (a < 0 || b < 0 || a == b) return ESP_ERR_INVALID_ARG;
    knob_start(&s_knob, edges, 3);
    s_clicks = 0;
    return ESP_OK;
}

int board_knob_clicks(void)
{
    int clicks = s_clicks;
    s_clicks = 0;
    return clicks;
}

void host_board_turn(int clicks)
{
    static const uint8_t CONTACTS[4] = {3, 1, 0, 2};   /* clockwise from rest */
    int direction = clicks < 0 ? 3 : 1;
    for (int left = (clicks < 0 ? -clicks : clicks) * s_knob.edges, at = s_knob.levels == 0 ? 2 : 0; left > 0; left--) {
        unsigned before = s_knob.levels;
        at = (at + direction) % 4;
        s_clicks += knob_edge(&s_knob, CONTACTS[at], true);
        s_clicks += knob_edge(&s_knob, before, false) + knob_edge(&s_knob, CONTACTS[at], false);   /* it bounces once */
    }
}

void host_board_reset(void)
{
    s_keys_held = 0;
    s_backlight = false;
    s_bl_changes = 0;
    s_dims = s_active_low = false;
    s_path = BOARD_IO_BACKLIGHT_NONE;
    s_light_level = 0;
    s_frame_bytes = 3;
    memset(&g_board_pointer, 0, sizeof(g_board_pointer));
}

/* ------------------------------------------- the control channel, on a host
 *
 * panel/main/ctrl_channel.c is the channel on both device backends, and this
 * tier replaces it for the reason harness.py's OS_REPLACED gives: it defines
 * g_board_pointer, and so does this file, because the host tier is its own
 * board. What the host has instead is host_scenario.c, which writes that same
 * struct and reads the same tree dump - a drive surface, not a wire.
 *
 * So the two calls main.c makes are answered here and do nothing. Not stubbed
 * out with an #ifdef in main.c: the point of LAB-13 is that the channel stops
 * being conditional, and a tier that answers a call it does not need is a
 * smaller lie than a core that has to know which tier it is on. @req LAB-13 */
__attribute__((weak)) esp_err_t ctrl_init(void)
{
    return ESP_OK;
}

__attribute__((weak)) void ctrl_service(void)
{
}

/* And the third call, which is not the channel at all - which is why it is
 * answered for real here rather than emptied like the two above.
 *
 * ui_settings.c reads it to decide whether this image has a way in worth
 * showing a `control` row for, and the answer is a composed transport's own
 * recorded line, not anything a wire does. So this is ctrl_channel.c's
 * definition copied rather than stubbed: weak, so an OS-tier set that
 * composed no transport still links and answers NULL, and real, so one that
 * composed mqtt-link renders the same row here that a board renders. A stub
 * returning NULL would have made this the one tier where that row can never
 * appear, which is the shape of lie this file's comment above argues
 * against. @req NET-3 */
__attribute__((weak)) const char *cap_control_link_get(void)
{
    return NULL;
}

__attribute__((weak)) const char *ctrl_link_state(void)
{
    return cap_control_link_get();
}

/* No broker session on the host tier: the origin alone ends an update's probation here. @req OTA-20 */
__attribute__((weak)) bool panel_broker_session_seen(void)
{
    return false;
}

/* The board's own watermarks, as board_qemu.c answers them: flushes are real
 * here, the timing gaps are not modelled. */
void panel_perf_read(panel_perf_t *out)
{
    if (out) {
        *out = (panel_perf_t) { .flushes = s_flushes };
    }
}

/* No finger on the host either: every UI-90 figure is 0, "not measured". */
void panel_input_read(panel_input_t *out)
{
    if (out) {
        *out = (panel_input_t) {0};
    }
}

void panel_input_report(void)
{
}

/* @req HW-40. The host has no resistive touch controller to fit. */
bool panel_touch_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5])
{
    (void) x;
    (void) y;
    (void) raw_x;
    (void) raw_y;
    (void) fit;
    return false;
}

/* @req HW-75. The host has no touch controller: no raw point, nothing counted. */
bool panel_touch_raw(int *x, int *y, int *strength)
{
    *x = *y = *strength = -1;
    return false;
}

void panel_touch_counts(uint32_t *samples, uint32_t *errors)
{
    *samples = *errors = 0;
}
