/*
 * Board implementation for the QEMU esp32c3 machine.
 *
 * The Espressif QEMU fork exposes a virtual RGB framebuffer at 0x20000000
 * that shows up as a QEMU graphics console — which means the host can grab
 * it with a QMP `screendump`. esp_lcd_qemu_rgb wraps that as a standard
 * esp_lcd panel, so LVGL binds to it exactly as it would to a real panel.
 */
#include "board.h"
#include "board_io_flush_cost.h"

#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_qemu_rgb.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lumilang.h"
#include "panel.h"
#include "panel_rotation.h"
#include "pixel_fix.h"

static const char *TAG = "board.qemu";

/* g_board_pointer used to be defined here, and that was the quiet reason a
 * real board could not be tapped: the pointer a wire drives is a property of
 * the control channel, not of the emulated framebuffer. It now lives in
 * ctrl_channel.c, which every backend compiles. This file still reads it, so
 * nothing about the bench changed. */

static esp_lcd_panel_handle_t s_panel;

/* @req UI-120. The bench has no backlight; a build with BOARD_BACKLIGHT_DIMS=1 pretends to one that dims, so the sheet's slider can be looked at. */
#ifndef BOARD_BACKLIGHT_DIMS
#define BOARD_BACKLIGHT_DIMS 0
#endif
bool panel_display_dims(void)
{
    return BOARD_BACKLIGHT_DIMS;
}

void panel_display_backlight_level(int level)
{
    printf("@@BACKLIGHT {\"level\":%d}\n", level);
    fflush(stdout);
}

/* @req HW-95. The bench's glass is as tall-pixelled as the build says (BOARD_PIXEL_ASPECT, 1000 = square). */
#ifndef BOARD_PIXEL_ASPECT
#define BOARD_PIXEL_ASPECT 1000
#endif
static pixel_fix_mode_t s_pixel_mode;
static const char *s_pixel_why;

/* @req UI-21
 *
 * The bench's half of UI-17's instrument. Two of the four watermarks exist
 * here and two do not, and which is which is a property of this backend
 * rather than of the measurement:
 *
 *  - `refr_ms` is LVGL's own bracket around a refresh cycle. It is display
 *    code, not panel code - the same two events on the same display object
 *    panel_display.c hooks - so the emulator measures the identical thing,
 *    and it is the one number that makes a redraw change visible below glass.
 *    A QEMU refresh is not an ESP32 refresh and no figure taken here may be
 *    quoted as one; what it can settle is whether a change moved the amount
 *    of work in a frame at all, which is the question a lab is for.
 *  - `flushes` counts presents. In DIRECT mode that is one per frame, and it
 *    is a real transfer to a real (virtual) panel, so the count means the
 *    same thing it means on a board.
 *  - the two touch gaps stay zero. There is no controller here to poll and
 *    no task polling one: the pointer is written straight into
 *    g_board_pointer by the control channel. Reporting zero rather than
 *    inventing a number is the honest answer, and panel.h says so beside the
 *    struct so a reader of the health line knows which zero this is. */
static uint32_t s_worst_refr;
static uint32_t s_refr_begin;
static uint32_t s_flushes;

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static void on_refr_start(lv_event_t *e)
{
    (void) e;
    s_refr_begin = now_ms();
}

static void on_refr_ready(lv_event_t *e)
{
    (void) e;
    uint32_t took = now_ms() - s_refr_begin;
    if (took > s_worst_refr) {
        s_worst_refr = took;
    }
}

void panel_perf_read(panel_perf_t *out)
{
    if (!out) {
        return;
    }
    out->refr_ms     = s_worst_refr;
    out->poll_gap_ms = 0;
    out->read_gap_ms = 0;
    out->flushes     = s_flushes;
}

/* @req UI-90. No finger here, so nothing to measure: every figure is 0,
 * "not measured", except the LVGL task's stack high-water mark, which is as
 * real here as on a board and is the bench's evidence for the report path. */
void panel_input_read(panel_input_t *out)
{
    if (out) {
        TaskHandle_t ui = xTaskGetHandle("lvgl");
        *out = (panel_input_t) {.stk_ui = ui ? (uint16_t) uxTaskGetStackHighWaterMark(ui) : 0};
    }
}

void panel_input_report(void)
{
}

/* How LVGL hands pixels to the panel.
 *
 * On real hardware, partial rendering into small SRAM bands is right: a flush
 * costs only its SPI transfer. Under QEMU it is pathological, because the
 * panel driver waits on a status bit that only clears inside a host display
 * refresh — so every band costs a full ~29 ms refresh interval. Six bands per
 * frame measured 189 ms, 92% of it spent waiting.
 *
 * Rendering straight into the emulator's framebuffer costs one present per
 * frame instead of six, and the buffer lives in QEMU's VRAM region at
 * 0x20000000 rather than device SRAM — so a screen-sized buffer here spends
 * none of the RAM budget a real board would have to find. 189 ms -> 6.9 ms.
 *
 * board_waveshare.c should use PARTIAL: on real silicon the trade-off flips. */
/* @req LAB-9 begin */
#define FB_MODE_PARTIAL 0
#define FB_MODE_DIRECT  1

#ifndef BOARD_FB_MODE
#define BOARD_FB_MODE FB_MODE_DIRECT
#endif

/* @req end */
#ifdef BOARD_FLUSH_LINES                 /* @req HW-32: a board's own band height, for its heap figures */
#define FLUSH_LINES BOARD_FLUSH_LINES
#else
#define FLUSH_LINES 40
#endif

#if BOARD_FB_MODE != FB_MODE_DIRECT
static void draw_rows(void *unused, int x_start, int y_start, int x_end, int y_end, const uint8_t *pixels)
{
    (void) unused;
    esp_lcd_panel_draw_bitmap(s_panel, x_start, y_start, x_end, y_end, pixels);
}
#endif

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if BOARD_FB_MODE == FB_MODE_DIRECT
    /* Pixels are already in the framebuffer; only the last area of a frame
     * has to ask the emulator to present it. */
    if (lv_display_flush_is_last(disp)) {
        esp_lcd_rgb_qemu_refresh(s_panel);
        s_flushes++;                        /* @req UI-21 */
    }
#else
    if (!panel_rotation_flush_rows(area, px_map, draw_rows, NULL)) {   /* @req HW-95 */
        lv_area_t landed;
        px_map = panel_rotation_flush(area, px_map, &landed);   /* @req HW-70 */
        area = &landed;
        /* esp_lcd's draw_bitmap end coordinates are exclusive; LVGL's are inclusive. */
        esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1,
                                  area->x2 + 1, area->y2 + 1, px_map);
    }
    s_flushes++;                            /* @req UI-21 */
#endif
    lv_display_flush_ready(disp);
}

esp_err_t board_display_init(lv_display_t **out_disp)
{
    const esp_lcd_rgb_qemu_config_t cfg = {
        .width  = BOARD_LCD_H_RES,
        .height = BOARD_LCD_V_RES,
        .bpp    = RGB_QEMU_BPP_16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_qemu(&cfg, &s_panel), TAG,
                        "no QEMU RGB panel (are we running under qemu-system-riscv32 -M esp32c3?)");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");

    lv_display_t *disp = lv_display_create(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    ESP_RETURN_ON_FALSE(disp, ESP_ERR_NO_MEM, TAG, "lv_display_create");

    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);

#if BOARD_FB_MODE == FB_MODE_DIRECT
    void *fb = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_rgb_qemu_get_frame_buffer(s_panel, &fb), TAG, "framebuffer");
    lv_display_set_buffers(disp, fb, NULL,
                           BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t),
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    ESP_LOGI(TAG, "QEMU RGB panel up: %dx%d RGB565, direct into emulator VRAM",
             BOARD_LCD_H_RES, BOARD_LCD_V_RES);
#else
    static const size_t buf_bytes = BOARD_LCD_H_RES * FLUSH_LINES * sizeof(uint16_t);
    void *buf1 = malloc(buf_bytes);
    void *buf2 = malloc(buf_bytes);
    ESP_RETURN_ON_FALSE(buf1 && buf2, ESP_ERR_NO_MEM, TAG, "draw buffers");
    lv_display_set_buffers(disp, buf1, buf2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    ESP_LOGI(TAG, "QEMU RGB panel up: %dx%d RGB565, %d-line bands",
             BOARD_LCD_H_RES, BOARD_LCD_V_RES, FLUSH_LINES);
#endif

    lv_display_set_flush_cb(disp, flush_cb);
    /* @req UI-127. The bench's panel has no bus: the join prices a band and a pixel by the CPU alone. */
    extern uint32_t lv_refr_join_slack_px;
    lv_refr_join_slack_px = board_io_join_slack_px(&(board_io_flush_board_t) {.bus = BOARD_IO_FLUSH_VIRTUAL,
                                                                              .cpu_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ});   /* any CPU: 1000 */
    /* @req HW-70. The bench is an rgb panel: it turns on the CPU, in bands only (a direct framebuffer has no
     * flush to turn). Nothing is stored here: the bench has no board configuration. */
    pixel_fix_panel_t glass = {.bus = "rgb", .pixel_aspect = BOARD_PIXEL_ASPECT,
                               .partial_buffers = BOARD_FB_MODE == FB_MODE_PARTIAL};
    s_pixel_mode = pixel_fix_resolve("", &glass, &s_pixel_why);
    panel_rotation_start(&(panel_rotation_port_t) {
        .stretch_rows = s_pixel_mode == PIXEL_FIX_STRETCH ? row_stretch_logical_rows(BOARD_LCD_V_RES, BOARD_PIXEL_ASPECT) : 0,
        .display = disp, .width = BOARD_LCD_H_RES, .height = BOARD_LCD_V_RES, .bus = "rgb",
        .flush_turns = BOARD_FB_MODE == FB_MODE_PARTIAL,
        .buffer_bytes = (size_t) BOARD_LCD_H_RES * FLUSH_LINES * sizeof(uint16_t),
    });
    /* @req UI-21. What a redraw costs, measured where LVGL brackets one -
     * the same pair panel_display.c registers, on the same events. */
    lv_display_add_event_cb(disp, on_refr_start, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(disp, on_refr_ready, LV_EVENT_REFR_READY, NULL);
    *out_disp = disp;
    return ESP_OK;
}

/* @req HW-75. The emulator has no touch controller (a tap is injected through the control channel): no raw point,
 * and the samples counted are the virtual pointer's. */
static uint32_t s_touch_samples;

bool panel_touch_raw(int *x, int *y, int *strength)
{
    *x = *y = *strength = -1;
    return false;
}

void panel_touch_counts(uint32_t *samples, uint32_t *errors)
{
    *samples = s_touch_samples;
    *errors = 0;
}

/* @req HW-40. No resistive controller here to fit. */
bool panel_touch_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5])
{
    (void) x, (void) y, (void) raw_x, (void) raw_y, (void) fit;
    return false;
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    s_touch_samples += g_board_pointer.pressed;
    lumilang_touch_sample(g_board_pointer.x, g_board_pointer.y, g_board_pointer.pressed, lv_tick_get());   /* @req UI-113 */
    data->point.x = g_board_pointer.x;
    data->point.y = g_board_pointer.y;
    data->state = g_board_pointer.pressed ? LV_INDEV_STATE_PRESSED
                                          : LV_INDEV_STATE_RELEASED;
}

esp_err_t board_touch_init(lv_indev_t **out_indev)
{
    lv_indev_t *indev = lv_indev_create();
    ESP_RETURN_ON_FALSE(indev, ESP_ERR_NO_MEM, TAG, "lv_indev_create");
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    ESP_LOGI(TAG, "virtual touch registered (driven by the sim control channel)");
    *out_indev = indev;
    return ESP_OK;
}

/* @req HW-33. The bench has no keys: panel_keys.c starts none here (no setup line reaches PANEL_SIM). */
esp_err_t board_key_init(int gpio)
{
    (void) gpio;
    return ESP_ERR_NOT_SUPPORTED;
}

bool board_key_held(int gpio)
{
    (void) gpio;
    return false;
}

/* The emulated panel is never an EPD. @req UI-35 */
bool panel_display_is_epd(void)
{
    return false;
}

const char *panel_display_epd_palette(void)
{
    return NULL;
}

bool panel_display_epd_check(struct epd_check *out)
{
    (void) out;
    return false;
}

/* The emulator's RGB framebuffer, as up/device says it. @req DEV-28 */
void panel_display_describe(panel_display_desc_t *out)
{
    *out = (panel_display_desc_t) {
        .ctrl = "qemu-rgb", .bus = "virtual", .wire = "rgb565", .bits = 16,
        .buf = BOARD_FB_MODE == FB_MODE_DIRECT ? "direct" : "partial", .buf_mem = "internal",
        .bufs = BOARD_FB_MODE == FB_MODE_DIRECT ? 1 : 2,
        .buf_lines = BOARD_FB_MODE == FB_MODE_DIRECT ? BOARD_LCD_V_RES : FLUSH_LINES,
        .pixel_by = pixel_fix_name(s_pixel_mode), .pixel_why = s_pixel_why,
    };
}
void panel_display_full_next(void) {}   /* every frame is whole here. @req HW-39 */
