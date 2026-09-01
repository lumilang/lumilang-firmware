/* @req PLG-21
 *
 * Tier 2: the real renderer, the real LVGL, no panel.
 *
 * What is different from the emulator is only the bottom of the stack. LVGL
 * is the copy in panel/managed_components, configured from the same
 * CONFIG_LV_* block the firmware was configured from (plugin/host/lvconf.py);
 * the renderer is panel/main/lumilang.c unchanged; the runtime is
 * panel/components/plug/plug.c unchanged; the set table came out of plugc.
 * The display is a lump of memory, and the "flush" is a memcpy.
 *
 * Because there is no hardware underneath, the geometry is an argument rather
 * than a fact. The same document can be drawn at 320x240, 480x320 and
 * 466x466 in one process, which is not a faster version of something the
 * emulator does - the emulator has one machine with one panel and to see a
 * second geometry you compose a second image. This is the capability that
 * pays for the tier.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "lumilang.h"
#include "lumilang_dump.h"
#include "hostplug.h"
#include "png_write.h"
#include "esp_timer.h"

static uint8_t *s_rgb;                 /* the "panel": w*h*3, top row first */
static int s_w, s_h;

/* LVGL hands back whatever LV_COLOR_DEPTH says, and on this project that is
 * 16. Converting here rather than configuring the host for 32 is deliberate:
 * a host rendering at a colour depth the panel does not have would round
 * every gradient differently and quietly invalidate the screenshots. */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    int aw = (int) lv_area_get_width(area);
    for (int y = area->y1; y <= area->y2; y++) {
        const uint16_t *src = (const uint16_t *) px + (size_t) (y - area->y1) * aw;
        for (int x = area->x1; x <= area->x2; x++) {
            uint16_t v = src[x - area->x1];
            uint8_t r = (uint8_t) ((v >> 11) & 0x1f);
            uint8_t g = (uint8_t) ((v >> 5) & 0x3f);
            uint8_t b = (uint8_t) (v & 0x1f);
            uint8_t *o = s_rgb + ((size_t) y * s_w + x) * 3;
            /* 5/6-bit to 8-bit by replicating the high bits, which is what
             * a panel's own expansion does; a plain shift would darken every
             * screenshot by up to three levels. */
            o[0] = (uint8_t) ((r << 3) | (r >> 2));
            o[1] = (uint8_t) ((g << 2) | (g >> 4));
            o[2] = (uint8_t) ((b << 3) | (b >> 2));
        }
    }
    lv_display_flush_ready(disp);
}

static uint32_t tick_cb(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static lv_display_t *s_disp;
static void *s_buf;

/* Bring up a display of this size. Called once per geometry; LVGL itself is
 * initialised once, because lv_init/lv_deinit round trips are not what this
 * harness is testing and a leak there would be blamed on the plugin. */
static const char *s_shape = "rect";

static void display_open(int w, int h, int dpi)
{
    free(s_rgb);
    free(s_buf);
    s_w = w;
    s_h = h;
    s_rgb = calloc((size_t) w * h, 3);
    s_buf = malloc((size_t) w * h * 2);

    if (s_disp) {
        lv_display_delete(s_disp);
    }
    s_disp = lv_display_create(w, h);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_set_buffers(s_disp, s_buf, NULL, (uint32_t) w * h * 2,
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_default(s_disp);
    lumilang_set_dpi(dpi);
    /* The one panel property that cannot be derived from the framebuffer, and
     * the reason the `round` size class was dead code: 466x466 is a round
     * AMOLED or a square one and only a person knows which. On a device
     * nothing tells lumilang.c either - see lumilang.h. Here it is an argument,
     * which is the point of the tier. */
    lumilang_set_shape(s_shape);
}

/* The render hook plug.c calls. Same shape as app_render() in main.c. */
static void draw(const plug_entry_t *app, const char *state_json)
{
    if (!app || !app->api->view) return;
    lumilang_report_t rep;
    esp_err_t err = lumilang_render(app->api->view(), state_json, &rep);
    if (err != ESP_OK) {
        printf("@@LUMILANG {\"ok\":false,\"err\":\"%s\"}\n", esp_err_to_name(err));
        fflush(stdout);
        return;
    }
    printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"build_us\":0,"
           "\"classes\":\"%s\",\"unknown_types\":%d,\"ids\":[",
           rep.nodes, rep.classes, rep.unknown_types);
    for (int i = 0; i < rep.n_ids; i++) printf("%s\"%s\"", i ? "," : "", rep.ids[i]);
    printf("]}\n");
    fflush(stdout);
}

extern void (*hp_render_hook)(const plug_entry_t *app, const char *state_json);

/* ---------------------------------------------------------------- driver */

static void usage(void)
{
    fprintf(stderr,
        "usage: render --size WxH[,WxH...] [--dpi N] [--shape rect|round]\n"
        "              [--app ID] [--png PREFIX] [--ticks N] [--emit VERB]...\n"
        "              [--state JSON] [--no-tree]\n");
}

int main(int argc, char **argv)
{
    const char *sizes = "320x240";
    const char *png_prefix = NULL;
    const char *app_id = NULL;
    const char *state = NULL;
    const char *emits[16];
    int n_emits = 0, dpi = 150, ticks = 2, want_tree = 1;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--size") && i + 1 < argc)       sizes = argv[++i];
        else if (!strcmp(a, "--dpi") && i + 1 < argc)   dpi = atoi(argv[++i]);
        else if (!strcmp(a, "--shape") && i + 1 < argc) s_shape = argv[++i];
        else if (!strcmp(a, "--png") && i + 1 < argc)   png_prefix = argv[++i];
        else if (!strcmp(a, "--app") && i + 1 < argc)   app_id = argv[++i];
        else if (!strcmp(a, "--state") && i + 1 < argc) state = argv[++i];
        else if (!strcmp(a, "--ticks") && i + 1 < argc) ticks = atoi(argv[++i]);
        else if (!strcmp(a, "--no-tree"))               want_tree = 0;
        else if (!strcmp(a, "--emit") && i + 1 < argc && n_emits < 16)
            emits[n_emits++] = argv[++i];
        else { usage(); return 2; }
    }

    lv_init();
    lv_tick_set_cb(tick_cb);
    hp_render_hook = draw;

    /* Each geometry is a fresh boot of the same set: init() runs again, the
     * plugin starts from whatever state it starts from on a panel, and the
     * document is laid out for a display it has never seen. Reusing one boot
     * across sizes would let the second render inherit the first's state and
     * hide exactly the bug this is for. */
    char list[256];
    snprintf(list, sizeof(list), "%s", sizes);
    for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) {
        int w = 0, h = 0;
        if (sscanf(tok, "%dx%d", &w, &h) != 2 || w < 32 || h < 32) {
            fprintf(stderr, "not a geometry: %s\n", tok);
            return 2;
        }
        display_open(w, h, dpi);

        host_clock_set_us(0);
        hp_boot();
        const plug_entry_t *app = app_id ? hp_open(app_id) : hp_home();
        if (!app) {
            fprintf(stderr, "no app %s in this set\n", app_id ? app_id : "(home)");
            return 3;
        }
        for (int i = 0; i < ticks; i++) hp_tick();
        for (int i = 0; i < n_emits; i++) { hp_emit(emits[i]); hp_tick(); }
        if (state) plug_refresh(state);

        lv_refr_now(s_disp);

        if (want_tree) {
            lumilang_dump_tree(lv_screen_active());
        } else {
            lumilang_dump_panel();
        }
        if (png_prefix) {
            char path[512];
            snprintf(path, sizeof(path), "%s-%dx%d.png", png_prefix, w, h);
            if (!png_write_rgb(path, s_rgb, w, h)) {
                fprintf(stderr, "could not write %s\n", path);
                return 4;
            }
            printf("@@PNG {\"path\":\"%s\",\"w\":%d,\"h\":%d}\n", path, w, h);
        }
        fflush(stdout);
    }
    return 0;
}
