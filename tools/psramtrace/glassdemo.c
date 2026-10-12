/* Glass test image for tools/psramtrace.py (`glass-doc`), linked only through PANEL_DEBUG_MODULES. Ten seconds
 * after the first screen it renders glassdemo_doc.c's document and cycles on its own: idle 5 s, orbit 10 s (`yaw`
 * patched each frame), repaint 5 s. A frame is the change plus lv_refr_now(); per phase it shows and logs fps and
 * frame ms min/median/p95, tagged with which image this is. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "lvgl.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "panel_gesture.h"

static const char *TAG = "psrtg";
extern const char psrtg_doc[], psrtg_state[], psrtg_name[];

#if CONFIG_ESP32S3_INSTRUCTION_CACHE_32KB
#define IMAGE "fixed: icache 32K"
#elif CONFIG_SPIRAM_FETCH_INSTRUCTIONS
#define IMAGE "PSRAM-code"
#else
#define IMAGE "flash-code"
#endif

enum { P_WAIT, P_IDLE, P_ORBIT, P_REPAINT };
static const char *const PNAME[] = { "wait", "idle", "orbit", "repaint" };
static const uint32_t PLEN_MS[] = { 10000, 5000, 10000, 5000 };

#define MAXS 512
static uint32_t s_us[MAXS];
static int s_n, s_rendered, s_phase = P_WAIT, s_cycle, s_yaw;
static int64_t s_phase_t0, s_step_t0;
static bool s_render_seen;
static lv_obj_t *s_label, *s_screen;
static char s_line[3][96];

static int cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *) a, y = *(const uint32_t *) b;
    return (x > y) - (x < y);
}

static void refr_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_RENDER_START) {
        s_render_seen = true;
        return;
    }
    if (c != LV_EVENT_REFR_READY || !s_render_seen) return;
    s_render_seen = false;
    s_rendered++;
}

static void phase_end(int64_t now)
{
    uint32_t ms = (uint32_t) ((now - s_phase_t0) / 1000);
    char *out = s_line[s_phase == P_IDLE ? 0 : s_phase == P_ORBIT ? 1 : 2];
    if (s_phase == P_IDLE) {
        snprintf(out, 96, "idle   %d frames drawn in %lu ms", s_rendered, (unsigned long) ms);
    } else if (s_n) {
        qsort(s_us, (size_t) s_n, sizeof s_us[0], cmp);
        uint32_t p95 = s_us[(s_n * 95) / 100 < s_n ? (s_n * 95) / 100 : s_n - 1];
        snprintf(out, 96, "%-7s %d.%d fps  ms min %lu.%lu med %lu.%lu p95 %lu.%lu  n=%d", PNAME[s_phase],
                 (int) (s_n * 10000L / (long) (ms ? ms : 1)) / 10, (int) (s_n * 10000L / (long) (ms ? ms : 1)) % 10,
                 (unsigned long) s_us[0] / 1000, (unsigned long) s_us[0] / 100 % 10,
                 (unsigned long) s_us[s_n / 2] / 1000, (unsigned long) s_us[s_n / 2] / 100 % 10,
                 (unsigned long) p95 / 1000, (unsigned long) p95 / 100 % 10, s_n);
    } else {
        snprintf(out, 96, "%-7s no frames", PNAME[s_phase]);
    }
    ESP_LOGI(TAG, "[%s] %s cycle %d: %s", IMAGE, psrtg_name, s_cycle, out);
    if (s_label) lv_label_set_text_fmt(s_label, "%s  %s  cycle %d\n%s\n%s\n%s", IMAGE, psrtg_name, s_cycle,
                                       s_line[0], s_line[1], s_line[2]);
}

static void open_doc(void)
{
    lumilang_report_t rep = { 0 };
    char *st = malloc(strlen(psrtg_state) + 24);
    sprintf(st, "%.*s,\"yaw\":%d}", (int) strlen(psrtg_state) - 1, psrtg_state, s_yaw);
    esp_err_t e = lumilang_load(psrtg_doc, st, &rep);
    free(st);
    s_screen = lv_screen_active();
    ESP_LOGI(TAG, "[%s] %s rendered: %s, %d nodes", IMAGE, psrtg_name, esp_err_to_name(e), rep.nodes);
}

static void step(lv_timer_t *t)
{
    (void) t;
    int64_t now = esp_timer_get_time();
    if (now - s_phase_t0 >= (int64_t) PLEN_MS[s_phase] * 1000) {
        if (s_phase != P_WAIT) phase_end(now);
        s_phase = s_phase == P_REPAINT ? P_IDLE : s_phase + 1;
        if (s_phase == P_IDLE) {
            s_cycle++;
            if (lv_screen_active() != s_screen) open_doc();   /* something else took the screen: take it back */
        }
        s_phase_t0 = esp_timer_get_time();
        s_n = s_rendered = 0;
        panel_idle_start(24u * 3600u * 1000u, 24u * 3600u * 1000u, false);   /* no dimming while it runs */
        return;
    }
    if (s_phase == P_WAIT || s_phase == P_IDLE) return;
    s_step_t0 = esp_timer_get_time();
    if (s_phase == P_ORBIT) {
        s_yaw = (s_yaw + 30) % 3600;
        char *st = malloc(strlen(psrtg_state) + 24);
        sprintf(st, "%.*s,\"yaw\":%d}", (int) strlen(psrtg_state) - 1, psrtg_state, s_yaw);
        lumilang_report_t rep = { 0 };
        lumilang_patch(st, &rep);
        free(st);
    } else {
        lv_obj_invalidate(lv_screen_active());
    }
    int before = s_rendered;
    lv_refr_now(NULL);   /* the frame, synchronously: its time is the change plus render plus the last flush */
    if (s_rendered != before && s_n < MAXS) s_us[s_n++] = (uint32_t) (esp_timer_get_time() - s_step_t0);
}

static void first_screen(void)
{
    static bool started;
    if (started) return;
    started = true;
    lv_display_t *d = lv_display_get_default();
    lv_display_add_event_cb(d, refr_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(d, refr_cb, LV_EVENT_REFR_READY, NULL);
    s_label = lv_label_create(lv_layer_top());
    lv_obj_set_style_bg_color(s_label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_label, LV_OPA_70, 0);
    lv_obj_set_style_text_color(s_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_label, LV_FONT_DEFAULT, 0);
    lv_obj_align(s_label, LV_ALIGN_TOP_LEFT, 2, 2);
    lv_label_set_text_fmt(s_label, "%s  %s  starting", IMAGE, psrtg_name);
    s_phase_t0 = esp_timer_get_time();
    lv_timer_create(step, 1, NULL);
    ESP_LOGI(TAG, "[%s] %s: demo starts in %lu s", IMAGE, psrtg_name, (unsigned long) PLEN_MS[P_WAIT] / 1000);
}

static void built(void)
{
    first_screen();
}

/* Kept by the -u glassdemo_register the panel's CMake adds for every PANEL_DEBUG_MODULES source. */
__attribute__((constructor)) void glassdemo_register(void)
{
    lumilang_built_hook = built;
}
