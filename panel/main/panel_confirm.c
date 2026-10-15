/* @req HW-73 @req HW-72 @req HW-75
 * The glass's half of a board-settings trial: a full-screen pattern on the top layer with four corner targets (or a
 * key, or two digits; an unfitted resistive panel's four taps, HW-40), a countdown, and the verdict handed to
 * screen_confirm.c. Also the console's `screen` verb, the
 * page's way to read and acknowledge reports and set sharing. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "lumilang.h"
#include "lumilang_fonts.h"
#include "panel.h"
#include "board_io_orient.h"
#include "panel_gesture.h"
#include "screen_confirm.h"
#include "store_url.h"

static const char *TAG = "confirm";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_wake;           /* a live proposal, or this boot's trial */
static char s_typed[3];                /* digits from the console, taken by the timer */
static volatile bool s_said;           /* this boot listed its queued reports */

static confirm_ask_t *s_ask;          /* about 0.5 KB with its 24 events: on the heap, PSRAM first */
static volatile bool s_to_digits;     /* "picture right, touch wrong" from the page */
static volatile bool s_bench_keep;     /* `screen keep` on a lab image */
static confirm_counters_t s_counted;   /* the counts when the test began */
static confirm_geometry_t s_geometry;
static lv_obj_t *s_root;               /* the pattern, NULL when nothing is asked */
static lv_obj_t *s_targets[CONFIRM_CORNERS];
static lv_obj_t *s_countdown;
static lv_obj_t *s_hint;          /* what to do, and how many touches missed */
static lv_obj_t *s_miss;
static int s_shown_seconds;
static int64_t s_started_ms;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

const char *panel_confirm_firmware(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    return app ? app->version : "";
}

void panel_confirm_random(uint8_t *out, size_t size)
{
    for (size_t at = 0; at < size; at++) {
        out[at] = (uint8_t) esp_random();
    }
}

void panel_confirm_wake(void)
{
    s_wake = true;
}

void panel_confirm_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));   /* the verdict line reaches the console first */
    esp_restart();
}

/* ---- the pattern ---------------------------------------------------------------------------------------------- */

static confirm_input_t input_here(void)
{
    confirm_input_t input = CONFIRM_DIGITS;
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev; indev = lv_indev_get_next(indev)) {
        lv_indev_type_t type = lv_indev_get_type(indev);
        if (type == LV_INDEV_TYPE_POINTER) {
            return CONFIRM_TOUCH;
        }
        if (type == LV_INDEV_TYPE_KEYPAD || type == LV_INDEV_TYPE_ENCODER) {
            input = CONFIRM_KEYS;
        }
    }
    return input;
}

/* Only the target the person is asked for is drawn: four at once would each be found by a mirrored touch. */
static void paint_targets(void)
{
    confirm_corner_t shown = confirm_ask_target(s_ask);
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        lv_obj_set_hidden(s_targets[corner], corner != (int) shown);
    }
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font)
{
    lv_obj_t *line = lv_label_create(parent);
    lv_label_set_text(line, text);
    lv_obj_set_style_text_font(line, font, 0);
    lv_obj_set_style_text_color(line, lv_color_black(), 0);
    lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(line, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(line, LV_PCT(100));
    return line;
}

static void build_targets(void)
{
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        int x, y;
        confirm_corner_box(&s_geometry, (confirm_corner_t) corner, &x, &y);
        lv_obj_t *target = lv_obj_create(s_root);
        lv_obj_remove_style_all(target);
        lv_obj_set_pos(target, x, y);
        lv_obj_set_size(target, s_geometry.target_x, s_geometry.target);
        lv_obj_set_style_border_color(target, lv_color_black(), 0);
        lv_obj_set_style_border_width(target, s_geometry.target >= 40 ? 4 : 2, 0);
        lv_obj_set_style_radius(target, s_geometry.round ? LV_RADIUS_CIRCLE : 0, 0);
        lv_obj_set_clickable(target, false);
        lv_obj_t *dot = lv_obj_create(target);   /* where to press */
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, s_geometry.target_x / 3, s_geometry.target / 3);
        lv_obj_center(dot);
        lv_obj_set_style_bg_color(dot, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_clickable(dot, false);
        s_targets[corner] = target;
    }
    s_miss = lv_obj_create(s_root);   /* where the last miss landed */
    lv_obj_remove_style_all(s_miss);
    lv_obj_set_size(s_miss, 10, 10);
    lv_obj_set_style_radius(s_miss, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_miss, panel_display_is_epd() ? lv_color_black() : lv_color_hex(0xC62828), 0);
    lv_obj_set_style_bg_opa(s_miss, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_miss, false);
    lv_obj_set_hidden(s_miss, true);
    paint_targets();
}

/* The band the text may use: between the top and bottom targets (the whole glass without them), as wide as the glass
 * is at the band's edge. */
static void text_band(int *top, int *height, int *width)
{
    int x, below_top, above_bottom;
    confirm_corner_box(&s_geometry, CONFIRM_TOP_LEFT, &x, &below_top);
    confirm_corner_box(&s_geometry, CONFIRM_BOTTOM_LEFT, &x, &above_bottom);
    below_top += s_geometry.target;
    if (s_ask->input != CONFIRM_TOUCH) {
        below_top = s_geometry.round ? below_top - s_geometry.target : 0;
        above_bottom = s_geometry.round ? above_bottom + s_geometry.target : s_geometry.height;
    }
    *top = below_top;
    *height = above_bottom - below_top;
    *width = s_geometry.width;
    if (s_geometry.round) {
        int radius = s_geometry.width / 2, reach = s_geometry.height / 2 - below_top;
        *width = 2 * (int) sqrtf((float) (radius * radius - reach * reach));
    }
    *width -= 8;
}

typedef struct {
    const lv_font_t *title, *ask, *count, *footer;   /* NULL: the line is left out */
} confirm_fonts_t;

static int text_height(const char *text, const lv_font_t *font, int width)
{
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, width, LV_TEXT_FLAG_NONE);
    return size.y;
}

static const char *const TITLE = "Keep this screen setup?", *const FOOTER = "If not, the last working setup comes back.";

/* The fullest set of lines that fits the band, richest first. */
static confirm_fonts_t pick_fonts(const char *ask, int band, int width)
{
    static const confirm_fonts_t CHOICES[] = {
        {&lumilang_title_22, &lumilang_body_17, &lumilang_numeral_44, &lumilang_body_17},
        {NULL, &lumilang_body_17, &lumilang_numeral_44, &lumilang_caption_12},
        {NULL, &lumilang_caption_12, &lumilang_numeral_44, NULL},
        {NULL, &lumilang_caption_12, &lumilang_title_22, NULL},
    };
    size_t last = sizeof(CHOICES) / sizeof(CHOICES[0]) - 1;
    for (size_t choice = 0; choice < last; choice++) {
        const confirm_fonts_t *candidate = &CHOICES[choice];
        int need = (candidate->title ? text_height(TITLE, candidate->title, width) : 0) +
                   text_height(ask, candidate->ask, width) + candidate->count->line_height +
                   (candidate->footer ? text_height(FOOTER, candidate->footer, width) : 0);
        if (need <= band) {
            return *candidate;
        }
    }
    return CHOICES[last];
}

static void build_text(void)
{
    int top, band, width;
    text_band(&top, &band, &width);
    char ask[64];
    snprintf(ask, sizeof(ask), s_ask->fitting ? "Press each square firmly as it appears." :
             s_ask->input == CONFIRM_TOUCH ? "Touch each square as it appears." :
             s_ask->input == CONFIRM_KEYS ? "Press any key." : "Type %s on the setup page.", s_ask->digits);
    confirm_fonts_t fonts = pick_fonts(ask, band, width);
    lv_obj_t *column = lv_obj_create(s_root);
    lv_obj_remove_style_all(column);
    lv_obj_set_size(column, width, band);
    lv_obj_set_pos(column, (s_geometry.width - width) / 2, top);
    lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(column, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(column, false);
    lv_obj_set_scrollable(column, false);
    if (fonts.title) {
        label(column, TITLE, fonts.title);
    }
    s_hint = label(column, ask, fonts.ask);
    s_countdown = label(column, "", fonts.count);
    if (fonts.footer) {
        label(column, FOOTER, fonts.footer);
    }
}

static void show_seconds(void)
{
    int left = confirm_seconds_left(s_ask, now_ms());
    if (left == s_shown_seconds || (panel_display_is_epd() && s_shown_seconds >= 0)) {
        return;   /* e-paper: one number, not a refresh a second */
    }
    s_shown_seconds = left;
    lv_label_set_text_fmt(s_countdown, panel_display_is_epd() ? "%d s" : "%d", left);
}

/* The panel's running counts: frames flushed, touch samples answered, touch reads failed. */
static void counters(confirm_counters_t *out)
{
    panel_perf_t performance;
    panel_perf_read(&performance);
    out->frames = performance.flushes;
    panel_touch_counts(&out->touch_samples, &out->touch_errors);
}

/* @req HW-40. The fourth tap lifted: its counts are the press's average now; the fit keeps the test or reverts it. */
static void fit_taps(void)
{
    int x[CONFIRM_CORNERS], y[CONFIRM_CORNERS], raw_x[CONFIRM_CORNERS], raw_y[CONFIRM_CORNERS], fit[5] = {-1, -1, -1, -1, -1};
    if (!confirm_ask_taps(s_ask, x, y, raw_x, raw_y)) {
        return;
    }
    bool fitted = panel_touch_calibrate(x, y, raw_x, raw_y, fit);
    confirm_ask_fitted(s_ask, fitted ? fit : NULL);
    printf("{\"t\":\"confirm\",\"state\":\"fitted\",\"ok\":%s,\"tcal\":\"%d,%d,%d,%d,%d\"}\n", fitted ? "true" : "false",
           fit[0], fit[1], fit[2], fit[3], fit[4]);
    fflush(stdout);
}

static void on_input(lv_event_t *event)
{
    lv_indev_t *indev = (lv_indev_t *) lv_event_get_target(event);
    if (!s_root || !indev) {
        return;
    }
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER && lv_event_get_code(event) == LV_EVENT_RELEASED) {
        int raw_x, raw_y, strength;
        if (s_ask->fitting && panel_touch_raw(&raw_x, &raw_y, &strength)) {
            confirm_ask_raw(s_ask, raw_x, raw_y, strength);   /* averaged over the whole press */
        }
        confirm_ask_release(s_ask, now_ms());
        fit_taps();
        return;
    }
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        int corner = confirm_ask_touch(s_ask, (int) point.x, (int) point.y, &s_geometry, now_ms());
        int raw_x, raw_y, strength;
        if (panel_touch_raw(&raw_x, &raw_y, &strength)) {
            confirm_ask_raw(s_ask, raw_x, raw_y, strength);
        }
        if (corner >= 0) {
            paint_targets();
            lv_obj_set_hidden(s_miss, true);
            printf("{\"t\":\"confirm\",\"state\":\"reached\",\"corner\":\"%s\",\"next\":\"%s\"}\n",
                   confirm_corner_name((confirm_corner_t) corner), confirm_corner_name(confirm_ask_target(s_ask)));
        } else if (s_ask->input == CONFIRM_TOUCH) {
            lv_obj_set_pos(s_miss, point.x - 5, point.y - 5);
            lv_obj_set_hidden(s_miss, false);
            lv_label_set_text_fmt(s_hint, "Missed: touch the square shown (%d of %d).", s_ask->misses, CONFIRM_MISSES);
            printf("{\"t\":\"confirm\",\"state\":\"missed\",\"misses\":%d,\"of\":%d}\n", s_ask->misses, CONFIRM_MISSES);
        }
        fflush(stdout);
    } else if (lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED) {
        confirm_ask_key(s_ask);
    }
}

static void listen(bool on)
{
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev; indev = lv_indev_get_next(indev)) {
        lv_indev_type_t type = lv_indev_get_type(indev);
        lv_event_code_t code = type == LV_INDEV_TYPE_KEYPAD ? LV_EVENT_KEY : LV_EVENT_PRESSED;
        if (on) {
            lv_indev_add_event_cb(indev, on_input, code, NULL);
            if (type == LV_INDEV_TYPE_POINTER) {
                lv_indev_add_event_cb(indev, on_input, LV_EVENT_RELEASED, NULL);
            }
        } else {
            lv_indev_remove_event_cb_with_user_data(indev, on_input, NULL);
        }
    }
}

static void begin(void)
{
    lv_display_t *display = lv_display_get_default();
    s_geometry.width = lv_display_get_horizontal_resolution(display);
    s_geometry.height = lv_display_get_vertical_resolution(display);
    s_geometry.round = !strcmp(lumilang_screen().shape, "round");
    s_geometry.dpi_x = lumilang_dpi_x();
    s_geometry.dpi_y = lumilang_dpi_y();
    s_geometry.target = confirm_target_pixels(s_geometry.dpi_y, s_geometry.width, s_geometry.height);
    s_geometry.target_x = confirm_target_pixels(s_geometry.dpi_x, s_geometry.width, s_geometry.height);
    board_io_orientation_t turned;
    s_geometry.rotation = panel_orient_state(&turned) ? turned.degrees : 0;
    counters(&s_counted);
    char digits[3];
    snprintf(digits, sizeof(digits), "%02u", (unsigned) (10 + esp_random() % 90));
    confirm_ask_begin(s_ask, input_here(), now_ms(), digits, esp_random());
    panel_config_t config;
    if (panel_config_load(&config) == ESP_OK && confirm_needs_fit(&config)) {
        confirm_ask_fitting(s_ask);   /* @req HW-40 */
    }
    screen_confirm_asking(s_ask->input);
    s_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_root, false);
    lv_obj_set_clickable(s_root, true);   /* nothing under it is pressed meanwhile */
    lv_obj_set_user_data(s_root, (void *) "confirm");  /* the name a tree dump and a scenario tap use */
    if (s_ask->input == CONFIRM_TOUCH) {
        build_targets();
    }
    build_text();
    s_shown_seconds = -1;
    show_seconds();
    panel_gesture_enable(false);
    listen(true);
    panel_display_full_next();
    printf("{\"t\":\"confirm\",\"state\":\"asking\",\"input\":\"%s\",\"seconds\":%d,\"target_px\":%d,\"target\":\"%s\","
           "\"fitting\":%s,\"target_x_px\":%d}\n", confirm_input_name(s_ask->input), CONFIRM_SECONDS, s_geometry.target,
           confirm_corner_name(confirm_ask_target(s_ask)), s_ask->fitting ? "true" : "false", s_geometry.target_x);
    fflush(stdout);
    ESP_LOGW(TAG, "board settings on trial: asking the glass (%s) for %d s", confirm_input_name(s_ask->input),
             CONFIRM_SECONDS);
}

static void finish(void)
{
    confirm_counters_t now;
    counters(&now);
    s_ask->counters = (confirm_counters_t) {now.frames - s_counted.frames, now.touch_samples - s_counted.touch_samples,
                                            now.touch_errors - s_counted.touch_errors};
    s_ask->elapsed_ms = (int) (now_ms() - (s_ask->deadline_ms - CONFIRM_SECONDS * 1000));
    listen(false);
    panel_gesture_enable(true);
    lv_obj_delete(s_root);
    s_root = NULL;
    panel_display_full_next();
    lv_refr_now(NULL);
    screen_confirm_verdict(s_ask);   /* reverted: restarts */
    s_said = false;                   /* the new report goes out on the console */
}

/* ---- the console ---------------------------------------------------------------------------------------------- */

static bool say_report(const char *body, void *context)
{
    (void) context;
    const char *record = ctrl_fingerprint();
    size_t size = strlen(body) + (record ? strlen(record) : 4) + 64;
    char *line = malloc(size);
    if (line && confirm_report_body(line, size, body, record, "page") > 0) {
        printf("{\"t\":\"screen\",\"report\":%s}\n", line);
    }
    free(line);
    return true;
}

static void say_queue(void)
{
    flockfile(stdout);   /* the timer and the console may both list: one listing's lines must never interleave */
    int queued = screen_confirm_queued(say_report, NULL);
    printf("{\"t\":\"screen\",\"share\":%s,\"queued\":%d,\"asking\":%s}\n", screen_confirm_sharing() ? "true" : "false",
           queued, s_root ? "true" : "false");
    fflush(stdout);
    funlockfile(stdout);
    s_said = true;
}

/* On the console's task, up to 5 s: a report goes out with its record. */
static void await_fingerprint(void)
{
    for (int _ = 0; _ < 50 && !ctrl_fingerprint() && now_ms() - s_started_ms < 20000; _++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void panel_confirm_command(char *args)
{
    if (!args[0]) {
        await_fingerprint();
        say_queue();
    } else if (!strncmp(args, "ack ", 4)) {
        printf("{\"t\":\"screen\",\"acked\":%s}\n", screen_confirm_acknowledge(args + 4) ? "true" : "false");
    } else if (!strcmp(args, "keep")) {
        /* A lab bench answers for the glass: a hand-built (.dev) image only, never one CI published. */
        bool lab = store_url_dev_build(panel_confirm_firmware());
        s_bench_keep = lab;
        printf(lab ? "{\"t\":\"screen\",\"keep\":true,\"note\":\"kept for the bench; not reported\"}\n"
                   : "{\"t\":\"screen\",\"keep\":false,\"err\":\"a published image: only the glass keeps a setting\"}\n");
    } else if (!strcmp(args, "digits")) {
        s_to_digits = true;   /* the timer switches the test on its own task */
        printf("{\"t\":\"screen\",\"digits\":true}\n");
    } else if (!strncmp(args, "refused ", 8)) {
        screen_confirm_refused(args + 8);   /* counted on the next report */
        printf("{\"t\":\"screen\",\"refused\":true}\n");
    } else if (!strcmp(args, "share 0") || !strcmp(args, "share 1")) {
        screen_confirm_share(args[6] == '1');
        printf("{\"t\":\"screen\",\"share\":%s}\n", args[6] == '1' ? "true" : "false");
    } else if (!strncmp(args, "confirm ", 8) && strlen(args + 8) == 2) {
        portENTER_CRITICAL(&s_lock);
        memcpy(s_typed, args + 8, 3);
        portEXIT_CRITICAL(&s_lock);
        printf("{\"t\":\"screen\",\"typed\":true}\n");
    } else {
        printf("{\"t\":\"err\",\"msg\":\"screen [ack <id> | refused <id> | share 0|1 | confirm <digits> | digits | keep]\"}\n");
    }
    fflush(stdout);
}

/* ---- the timer ------------------------------------------------------------------------------------------------ */

static void take_digits(void)
{
    char typed[3];
    portENTER_CRITICAL(&s_lock);
    memcpy(typed, s_typed, sizeof(typed));
    s_typed[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    if (typed[0] && s_root) {
        bool right = confirm_ask_digits(s_ask, typed);
        printf("{\"t\":\"confirm\",\"state\":\"digits\",\"right\":%s,\"tries_left\":%d}\n", right ? "true" : "false",
               CONFIRM_DIGIT_TRIES - s_ask->wrong_digits);
        fflush(stdout);
    }
}

/* "Picture right, touch wrong": the targets go, the digits come, the presses so far stay as evidence. */
static void to_digits(void)
{
    if (s_ask->input != CONFIRM_TOUCH) {
        return;
    }
    confirm_ask_switch_digits(s_ask);
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        lv_obj_set_hidden(s_targets[corner], true);
    }
    lv_obj_set_hidden(s_miss, true);
    lv_label_set_text_fmt(s_hint, "Type %s on the setup page.", s_ask->digits);
    screen_confirm_asking(CONFIRM_DIGITS);
    printf("{\"t\":\"confirm\",\"state\":\"asking\",\"input\":\"digits\",\"seconds\":%d}\n",
           confirm_seconds_left(s_ask, now_ms()));
    fflush(stdout);
}

static void service(lv_timer_t *timer)
{
    (void) timer;
    if (s_wake && !s_root) {
        s_wake = false;
        begin();
        return;
    }
    if (s_root && s_bench_keep) {
        confirm_ask_bench(s_ask);
    }
    s_bench_keep = false;
    if (s_root && s_to_digits) {
        s_to_digits = false;
        to_digits();
    }
    if (s_root) {
        take_digits();
        confirm_ask_tick(s_ask, now_ms());
        if (s_ask->state != CONFIRM_ASKING) {
            finish();
            return;
        }
        show_seconds();
        lv_obj_move_foreground(s_root);   /* above a proof or a sheet that came up after it */
        return;
    }
    /* Queued reports, once a boot, for a page on the console: once the fingerprint is in, or after 20 s without one. */
    if (!s_said && (ctrl_fingerprint() || now_ms() - s_started_ms > 20000)) {
        if (screen_confirm_queued(NULL, NULL) > 0) {
            say_queue();
        }
        s_said = true;
    }
}

void panel_confirm_start(void)
{
    s_ask = heap_caps_malloc_prefer(sizeof(*s_ask), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
    if (!s_ask) {
        ESP_LOGE(TAG, "no memory for the board-settings test: a change on trial reverts at the next boot");
        return;
    }
    memset(s_ask, 0, sizeof(*s_ask));
    s_started_ms = now_ms();
    lv_timer_create(service, 100, NULL);
}

/* ---- HW-70's rotation, through the test ---------------------------------------------------------------------- */

static void rotation_keep(void)
{
    panel_orient_commit();
}

/* Back to the last committed rotation: unsaid is as mounted. */
static void rotation_undo(void)
{
    panel_config_t committed;
    if (panel_config_load(&committed) == ESP_OK) {
        int degrees = committed.rotation < 0 ? committed.rotation_mount : committed.rotation;
        panel_orient_apply(degrees < 0 ? 0 : degrees, committed.rotate_by[0] ? committed.rotate_by : NULL);
    }
}

esp_err_t panel_orient_confirm(const char *source)
{
    panel_config_t tried;
    board_io_orientation_t now;
    if (!s_ask || panel_config_load(&tried) != ESP_OK || !panel_orient_state(&now)) {
        return panel_orient_commit();   /* nothing stored to compare against, or no test: stored as before */
    }
    tried.rotation = now.degrees;
    strlcpy(tried.rotate_by, now.path, sizeof(tried.rotate_by));
    return panel_settings_try(&tried, source, rotation_keep, rotation_undo);
}
