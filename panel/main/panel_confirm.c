/* @req HW-73 @req HW-72 @req HW-75 @req HW-106
 * The glass's half of a board-settings trial: a full-screen pattern on the top layer with four corner targets (or a
 * key, or two digits; an unfitted resistive panel's four taps, HW-40), a countdown, and the verdict handed to
 * screen_confirm.c. Also the console's `screen` verb, the
 * page's way to read and acknowledge reports and set sharing. */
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
#include "panel.h"
#include "panel_outputs_esp.h"
#include "board_io_orient.h"
#include "confirm_pattern.h"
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
static volatile bool s_skip;           /* `screen skip`: the person keeps it unverified */
static confirm_counters_t s_counted;   /* the counts when the test began */
static confirm_geometry_t s_geometry;
static lv_obj_t *s_root;               /* the pattern, NULL when nothing is asked */
static confirm_pattern_t s_pattern;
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

/* @req HW-191 */
const char *panel_confirm_shown(void)
{
    confirm_corner_t corner = s_root ? confirm_ask_target(s_ask) : CONFIRM_CORNERS;
    return corner < CONFIRM_CORNERS ? confirm_corner_name(corner) : NULL;
}

/* @req HW-191. A touch test of the configuration in force: either outcome leaves it as it is, but three misses may derive the touch setting. */
static void test_ended(void)
{
}

/* A touch, a stored configuration to ask about (loaded into `config`) and this test's own timer. */
static bool testable(panel_config_t *config)
{
    bool pointer;
    int keypads;
    panel_input_devices(&pointer, &keypads);
    return s_ask && pointer && config && panel_config_load(config) == ESP_OK;
}

bool panel_touch_test_available(void)
{
    panel_config_t *config = malloc(sizeof(*config));
    bool available = testable(config);
    free(config);
    return available;
}

esp_err_t panel_touch_test(void)
{
    panel_config_t *config = malloc(sizeof(*config));
    esp_err_t outcome = !config ? ESP_ERR_NO_MEM : !testable(config) ? ESP_ERR_NOT_SUPPORTED
                      : s_root || s_wake ? ESP_ERR_INVALID_STATE   /* a second wake would ask again the moment the first ends */
                      : panel_settings_try(config, "touch", test_ended, test_ended);
    free(config);
    return outcome;
}

bool panel_touch_test_event(const char *verb)
{
    bool ours = verb && !strcmp(verb, TOUCH_TEST_VERB);
    if (ours && panel_touch_test() != ESP_OK) {
        ESP_LOGW(TAG, "touch test: refused");
    }
    return ours;
}

void panel_confirm_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));   /* the verdict line reaches the console first */
    panel_restart_planned();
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

static void show_seconds(void)
{
    int left = confirm_seconds_left(s_ask, now_ms());
    if (left == s_shown_seconds || (panel_display_is_epd() && s_shown_seconds >= 0)) {
        return;   /* e-paper: one number, not a refresh a second */
    }
    s_shown_seconds = left;
    confirm_pattern_seconds(&s_pattern, s_ask, left, panel_display_is_epd());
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
        confirm_corner_t aimed = confirm_ask_target(s_ask);   /* the third miss ends the test: nothing is shown after it */
        int corner = confirm_ask_touch(s_ask, (int) point.x, (int) point.y, &s_geometry, now_ms());
        int raw_x, raw_y, strength;
        if (panel_touch_raw(&raw_x, &raw_y, &strength)) {
            confirm_ask_raw(s_ask, raw_x, raw_y, strength);
        }
        if (corner >= 0) {
            confirm_pattern_paint(&s_pattern, s_ask);
            lv_obj_set_hidden(s_pattern.miss, true);
            printf("{\"t\":\"confirm\",\"state\":\"reached\",\"corner\":\"%s\",\"next\":\"%s\"}\n",
                   confirm_corner_name((confirm_corner_t) corner), confirm_corner_name(confirm_ask_target(s_ask)));
        } else if (s_ask->input == CONFIRM_TOUCH) {
            confirm_pattern_paint(&s_pattern, s_ask);   /* a miss moves the target on */
            lv_obj_set_pos(s_pattern.miss, point.x - 5, point.y - 5);
            lv_obj_set_hidden(s_pattern.miss, false);
            lumilang_text_format(s_pattern.hint, "Missed: touch the square shown (%d of %d).", s_ask->misses, CONFIRM_MISSES);
            printf("{\"t\":\"confirm\",\"state\":\"missed\",\"misses\":%d,\"of\":%d,\"shown\":\"%s\",\"raw\":[%d,%d],\"read\":[%d,%d]}\n",
                   s_ask->misses, CONFIRM_MISSES, confirm_corner_name(aimed), raw_x, raw_y, (int) point.x, (int) point.y);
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
    s_geometry.target = confirm_target_pixels(lumilang_screen().dpi, s_geometry.width, s_geometry.height);
    s_geometry.dpi = lumilang_screen().dpi;
    board_io_orientation_t turned;
    s_geometry.rotation = panel_orient_state(&turned) ? turned.degrees : 0;
    counters(&s_counted);
    char digits[3];
    snprintf(digits, sizeof(digits), "%02u", (unsigned) (10 + esp_random() % 90));
    confirm_ask_begin(s_ask, input_here(), now_ms(), digits, esp_random());
    int seconds = panel_display_is_epd() ? 0 : CONFIRM_SECONDS;   /* @req HW-134 0: no deadline, the page says so */
    if (!seconds) {
        s_ask->deadline_ms = CONFIRM_NO_DEADLINE;
    }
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
    confirm_pattern_build(&s_pattern, s_root, &s_geometry, s_ask, panel_display_is_epd());
    s_shown_seconds = -1;
    show_seconds();
    panel_gesture_enable(false);
    listen(true);
    panel_display_full_next();
    printf("{\"t\":\"confirm\",\"state\":\"asking\",\"input\":\"%s\",\"seconds\":%d,\"target_px\":%d,\"target\":\"%s\","
           "\"fitting\":%s,\"paper\":%s}\n", confirm_input_name(s_ask->input), seconds, s_geometry.target,
           confirm_corner_name(confirm_ask_target(s_ask)), s_ask->fitting ? "true" : "false",
           panel_display_is_epd() ? "true" : "false");
    fflush(stdout);
    ESP_LOGW(TAG, "board settings on trial: asking the glass (%s) %s", confirm_input_name(s_ask->input),
             seconds ? "for 30 s" : "until the owner answers");
}

static void finish(void)
{
    confirm_counters_t now;
    counters(&now);
    s_ask->counters = (confirm_counters_t) {now.frames - s_counted.frames, now.touch_samples - s_counted.touch_samples,
                                            now.touch_errors - s_counted.touch_errors};
    s_ask->elapsed_ms = (int) (now_ms() - s_ask->started_ms);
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
    } else if (!strcmp(args, "skip")) {
        s_skip = true;   /* @req HW-106: the page's "Skip the check" and "Install anyway" */
        printf("{\"t\":\"screen\",\"skip\":true}\n");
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
        printf("{\"t\":\"err\",\"msg\":\"screen [ack <id> | refused <id> | share 0|1 | confirm <digits> | digits | skip | keep]\"}\n");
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
        lv_obj_set_hidden(s_pattern.targets[corner], true);
    }
    lv_obj_set_hidden(s_pattern.miss, true);
    lumilang_text_format(s_pattern.hint, "Type %s on the setup page.", s_ask->digits);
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
    if (s_root && s_skip) {
        confirm_ask_skip(s_ask);
    }
    s_skip = false;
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
        ui_settings_turned();   /* @req UI-115 */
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
