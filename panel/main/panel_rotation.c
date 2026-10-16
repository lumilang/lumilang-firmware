/* @req HW-70 @req UI-18. The rotation on the glass, for every backend; panel_rotation.h and panel.h say what. */
#include "panel_rotation.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "panel.h"
#include "pixel_strips.h"
#include "plug.h"

static const char *TAG = "orient";

static panel_rotation_port_t s_port;
static bool s_started;
static board_io_orientation_t s_now;
static char s_rotate_by[12];            /* the choice as stored: "", auto, controller or cpu */
static bool s_by_cpu;
static board_io_flip_t s_controller;    /* what the controller was last asked for; nothing at boot */
static uint16_t *s_scratch;             /* 90/270 on the CPU, one draw buffer, made at the first quarter turn */
static int s_refusals;

static bool flip_equal(board_io_flip_t one, board_io_flip_t other)
{
    return one.swap_xy == other.swap_xy && one.mirror_x == other.mirror_x && one.mirror_y == other.mirror_y;
}

static bool choice_valid(const char *choice)
{
    return !choice[0] || !strcmp(choice, "auto") || !strcmp(choice, "controller") || !strcmp(choice, "cpu");
}

/* The path for `choice` on this backend; NULL, *reason why, where it has none. */
static const char *path_for(const char *choice, const char **reason)
{
    return board_io_rotation_route(s_port.bus, choice, s_port.controller_turn != NULL, s_port.flush_turns, reason);
}

static void log_line(void)
{
    char line[192];
    board_io_orientation_line(line, sizeof line, &s_now);
    ESP_LOGI(TAG, "%s", line);
}

/* The copy a CPU turn lands in, made once; false, said, where there is no room for it. */
static bool scratch_ready(int degrees, bool by_cpu)
{
    if (!by_cpu || s_port.copy_turn || s_scratch || !(degrees % 180 || (degrees && s_port.buffer_kept))) {
        return true;
    }
    s_scratch = heap_caps_malloc_prefer(s_port.buffer_bytes, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
    if (!s_scratch) {
        ESP_LOGE(TAG, "rotation %d refused: no %u B for the turned copy", degrees, (unsigned) s_port.buffer_bytes);
    }
    return s_scratch != NULL;
}

/* The controller, asked only for a change; on the CPU path a driver refusing the wiring is a warning. */
static esp_err_t controller_asked(board_io_flip_t controller, bool by_cpu, int degrees)
{
    if (!s_port.controller_turn || flip_equal(controller, s_controller)) {
        return ESP_OK;
    }
    esp_err_t result = s_port.controller_turn(controller);
    if (result != ESP_OK && !by_cpu) {
        ESP_LOGE(TAG, "rotation %d refused: the controller said %s", degrees, esp_err_to_name(result));
        return result;
    }
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "the driver refused the wiring (%s): the picture may be mirrored", esp_err_to_name(result));
    }
    s_controller = controller;
    return ESP_OK;
}

/* The rows LVGL draws at `degrees`: stretched ones at 0 and 180 only, where the glass's tall pixels lie along them. */
static int stretched_at(int degrees)
{
    return degrees % 180 ? 0 : s_port.stretch_rows;
}

/* LVGL's resolution for `degrees`; true when it moved. */
/* The columns LVGL draws at `degrees`: squeezed ones at 0 and 180 only, like stretched rows. */
static int squeezed_at(int degrees)
{
    return degrees % 180 ? 0 : s_port.squeeze_columns;
}

static bool resolution_set(int degrees)
{
    bool quarter = degrees % 180;
    int width = quarter ? s_port.height : squeezed_at(degrees) ? s_port.squeeze_columns : s_port.width;
    int height = quarter ? s_port.width : stretched_at(degrees) ? s_port.stretch_rows : s_port.height;
    if (lv_display_get_horizontal_resolution(s_port.display) == width &&
        lv_display_get_vertical_resolution(s_port.display) == height) {
        return false;
    }
    lv_display_set_resolution(s_port.display, width, height);
    return true;
}

static void uncorrected_said(int degrees)
{
    if ((s_port.stretch_rows && !stretched_at(degrees)) || (s_port.squeeze_columns && !squeezed_at(degrees))) {
        ESP_LOGI(TAG, "pixels are not corrected at %d degrees", degrees);   /* @req HW-95 */
    }
}

/* Everything but storage; the state moves only once the hardware has. */
static esp_err_t turn(int degrees, const char *choice)
{
    const char *reason = NULL, *path = path_for(choice, &reason);
    if (!path) {
        ESP_LOGE(TAG, "rotation %d refused: %s", degrees, reason);
        return ESP_ERR_NOT_SUPPORTED;
    }
    bool by_cpu = !strcmp(path, "cpu");
    if (!scratch_ready(degrees, by_cpu)) {
        return ESP_ERR_NO_MEM;
    }
    board_io_flip_t controller = by_cpu ? s_port.wiring : board_io_flip_turned(s_port.wiring, -degrees);
    esp_err_t result = controller_asked(controller, by_cpu, degrees);
    if (result == ESP_OK && s_port.copy_turn) {
        result = s_port.copy_turn(by_cpu ? degrees : 0);   /* @req HW-93 */
    }
    if (result != ESP_OK) {
        return result;
    }
    board_io_flip_t touch = board_io_flip_turned(s_port.wiring, s_now.mount - degrees);
    if (s_port.touch_turn && s_port.touch_turn(touch) != ESP_OK) {
        ESP_LOGW(TAG, "touch did not take its turn: taps may land elsewhere");
    }
    bool resized = resolution_set(degrees);
    uncorrected_said(degrees);
    s_by_cpu = by_cpu;
    s_now.degrees = degrees;
    s_now.path = path;
    s_now.reason = reason;
    s_now.touch = touch;
    if (choice != s_rotate_by) {   /* apply() keeping the path hands s_rotate_by itself: no overlapping copy */
        strlcpy(s_rotate_by, choice, sizeof s_rotate_by);
    }
    /* Setting the offset it has is LVGL's whole-display invalidation: a 180 turn moves every pixel. */
    lv_display_set_offset(s_port.display, lv_display_get_offset_x(s_port.display),
                          lv_display_get_offset_y(s_port.display));
    if (resized && s_started) {
        plug_refresh(NULL);   /* the app on the glass lays out again (UI-18) */
    }
    return ESP_OK;
}

void panel_rotation_start(const panel_rotation_port_t *port)
{
    s_port = *port;
    s_now = (board_io_orientation_t) {.mount = board_io_rotation_valid(port->mount) ? port->mount : 0};
    int degrees = board_io_rotation_valid(port->degrees) ? port->degrees : s_now.mount;
    const char *choice = port->rotate_by && choice_valid(port->rotate_by) ? port->rotate_by : "";
    s_controller = (board_io_flip_t) {false, false, false};
    if (turn(degrees, choice) != ESP_OK && turn(0, choice) != ESP_OK) {
        s_now.path = "none";
        path_for(choice, &s_now.reason);
        s_now.touch = port->wiring;
    }
    s_started = true;
    log_line();
}

uint8_t *panel_rotation_flush(const lv_area_t *area, uint8_t *pixels, lv_area_t *landed)
{
    *landed = *area;
    if (!s_by_cpu || !s_now.degrees) {
        return pixels;
    }
    int width = lv_area_get_width(area), height = lv_area_get_height(area);
    int drawn_rows = stretched_at(s_now.degrees) ? s_port.stretch_rows : s_port.height;
    board_io_area_t turned = board_io_area_turned((board_io_area_t) {area->x1, area->y1, area->x2, area->y2},
                                                  s_now.degrees, s_port.width, drawn_rows);
    *landed = (lv_area_t) {.x1 = turned.x1, .y1 = turned.y1, .x2 = turned.x2, .y2 = turned.y2};
    if (s_port.copy_turn) {   /* @req HW-93 */
        return pixels;
    }
    bool in_place = s_now.degrees == 180 && !s_port.buffer_kept;
    board_io_pixels_turned((uint16_t *) pixels, in_place ? NULL : s_scratch, width, height, s_now.degrees);
    return in_place ? pixels : (uint8_t *) s_scratch;
}

int panel_rotation_squeeze_columns(void)
{
    return s_started ? squeezed_at(s_now.degrees) : 0;
}

int panel_rotation_touch_column(int x)
{
    int columns = panel_rotation_squeeze_columns();
    return columns ? pixel_strips_touch_column(x, columns, s_port.width) : x;
}

int panel_rotation_stretch_rows(void)
{
    return s_started ? stretched_at(s_now.degrees) : 0;
}

static row_stretch_area_t rows_of(const lv_area_t *area, int rows)
{
    return (row_stretch_area_t) {.logical_rows = rows, .physical_rows = s_port.height,
                                 .first_row = area->y1, .row_count = lv_area_get_height(area),
                                 .reversed = s_by_cpu && s_now.degrees == 180 && !s_port.copy_turn,
                                 .turned_by_copy = s_by_cpu && s_now.degrees == 180 && s_port.copy_turn,
                                 .row_bytes = (size_t) lv_area_get_width(area) * sizeof(uint16_t)};
}

int panel_rotation_stretch_calls(const lv_area_t *area)
{
    int rows = panel_rotation_stretch_rows();
    row_stretch_area_t counted = rows_of(area, rows);
    return rows ? row_stretch_emit(&counted, NULL, NULL, NULL) : 0;
}

int panel_rotation_flush_rows(const lv_area_t *area, uint8_t *pixels, row_stretch_draw_t draw, void *context)
{
    int rows = panel_rotation_stretch_rows();
    if (!rows) {
        return 0;
    }
    lv_area_t landed;
    pixels = panel_rotation_flush(area, pixels, &landed);
    row_stretch_area_t stretched = rows_of(area, rows);
    stretched.column_start = landed.x1;
    stretched.column_end = landed.x2 + 1;
    return row_stretch_emit(&stretched, pixels, draw, context);
}

int panel_rotation_touch_row(int y)
{
    int rows = panel_rotation_stretch_rows();
    return rows ? row_stretch_logical_row(y, rows, s_port.height) : y;
}

bool panel_orient_live_capable(void)
{
    const char *reason;
    return s_started && path_for(s_rotate_by, &reason);
}

const char *panel_orient_choice(void)
{
    return s_rotate_by[0] ? s_rotate_by : "auto";
}

void panel_orient_modes(char *out, size_t size)
{
    out[0] = '\0';
    if (s_started) {
        board_io_rotation_modes(s_port.bus, s_port.controller_turn != NULL, s_port.flush_turns, out, size);
    }
}

bool panel_orient_state(board_io_orientation_t *out)
{
    if (s_started) {
        *out = s_now;
    }
    return s_started;
}

/* @glass-hazard UI-18 prior:#302,#411,#413: the live-apply path (and round_area()/dma_chunk_lines() downstream of it) has produced a rotation bug on real glass through four prior "completed" attempts; every attempt was green on host/QEMU tests. The CPU path (HW-70) is new and unseen on glass. See REG-6; retag or remove once a fix is glass-confirmed. */
esp_err_t panel_orient_apply(int degrees, const char *rotate_by)
{
    degrees = degrees < 0 ? s_now.degrees : degrees;
    rotate_by = rotate_by ? rotate_by : s_rotate_by;
    if (!board_io_rotation_valid(degrees) || !choice_valid(rotate_by)) {
        s_refusals++;
        ESP_LOGW(TAG, "rotation %d by '%.12s' refused: 0, 90, 180 or 270 by auto, controller or cpu (%d refused)",
                 degrees, rotate_by, s_refusals);
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = turn(degrees, rotate_by);
    log_line();
    return result;
}

esp_err_t panel_orient_commit(void)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = s_port.store ? s_port.store(s_now.degrees, s_rotate_by) : ESP_OK;
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "rotation %d applied, not stored (%s): a restart returns the last stored one", s_now.degrees,
                 esp_err_to_name(result));
    }
    return result;
}

int panel_orient_refusals(void)
{
    return s_refusals;
}

esp_err_t panel_orient_madctl(uint8_t value)
{
    if (!s_started || !s_port.register_write) {
        ESP_LOGW(TAG, "MADCTL 0x%02x not sent: no command channel to this panel", value);
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t result = s_port.register_write(value);
    ESP_LOGI(TAG, "MADCTL 0x%02x sent raw to register 0x36: %s; rotation %d by %s is unchanged", value,
             esp_err_to_name(result), s_now.degrees, s_now.path);
    return result;
}
