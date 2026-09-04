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
#include "navbar.h"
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
static const char *s_nav = "gesture";
static float s_scale = 1.0f;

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
    lumilang_set_scale(s_scale);
    /* After the display, because the bar lives on its top layer - and the
     * mode is applied with the shape, so a round panel asked for buttons
     * gets what a device would give it. */
    navbar_apply(navbar_mode_from(s_nav), !strcmp(s_shape, "round"));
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
           "\"classes\":\"%s\",\"unknown_types\":%d,\"ignored_props\":%d,"
           "\"motion_declared\":%d,"
           "\"layers\":%d,\"truncated\":%d,\"ids\":[",
           rep.nodes, rep.classes, rep.unknown_types, rep.ignored_props,
           rep.motion_declared, rep.layers, rep.truncated);
    for (int i = 0; i < rep.n_ids; i++) printf("%s\"%s\"", i ? "," : "", rep.ids[i]);
    printf("]}\n");
    fflush(stdout);
}

extern void (*hp_render_hook)(const plug_entry_t *app, const char *state_json);

/* A document straight off the disk, with no plugin behind it.
 *
 * The tier renders a *plugin*, because that is what a panel runs and what a
 * regression is about. But a layout question is often about a document rather
 * than about the code that produced it - a document another branch owns, or
 * one written to try an idea - and building a throwaway plugin to look at one
 * is a tax on exactly the loop this harness exists to make cheap. So: --doc
 * renders a file through the same lumilang_render() the plugin path uses, with
 * the same dump and the same PNG out the other end. */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *buf = malloc((size_t) n + 1);
    if (!buf || fread(buf, 1, (size_t) n, f) != (size_t) n) { free(buf); fclose(f); return NULL; }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* --scroll ID=PX: put a named scrolling container at an offset before the
 * screenshot is taken. A scrolling view has more than one visible state and
 * "what does the second screenful look like" is a question about the layout,
 * not about the input stack, so it is answered here rather than by
 * synthesising a drag. */
static lv_obj_t *find_by_id(lv_obj_t *o, const char *id)
{
    const char *name = (const char *) lv_obj_get_user_data(o);
    if (name && !strcmp(name, id)) return o;
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = find_by_id(lv_obj_get_child(o, i), id);
        if (hit) return hit;
    }
    return NULL;
}

/* The pool at a named moment, so a document's real cost can be read off
 * instead of estimated.
 *
 * `max_used` is LVGL's own high-water mark and is the only honest way to see
 * a *peak* from outside the allocator: what a render holds for the length of
 * one call - both trees, when it replaces a screen it cannot put back - is
 * gone by the time anything after the call can sample it. Every figure is
 * bytes of LV_MEM, which on this tier is the target's pool size out of the
 * same sdkconfig the firmware uses. */
static void mem_at(const char *tag)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    printf("@@MEM {\"tag\":\"%s\",\"used\":%u,\"free\":%u,\"max_used\":%u,"
           "\"biggest\":%u,\"total\":%u,\"frag_pct\":%u,\"used_cnt\":%u}\n",
           tag, (unsigned) (m.total_size - m.free_size), (unsigned) m.free_size,
           (unsigned) m.max_used, (unsigned) m.free_biggest_size,
           (unsigned) m.total_size, (unsigned) m.frag_pct,
           (unsigned) m.used_cnt);
    fflush(stdout);
}

/* ---------------------------------------------------------------- driver */

static void usage(void)
{
    fprintf(stderr,
        "usage: render --size WxH[,WxH...] [--dpi N] [--shape rect|round]\n"
        "              [--nav gesture|buttons|edge] [--scale F]\n"
        "              [--app ID] [--png PREFIX] [--ticks N] [--emit VERB]...\n"
        "              [--tick MS] [--seed N]\n"
        "              [--state JSON] [--no-tree] [--doc FILE] [--scroll ID=PX]\n"
        "              [--again] [--again-state JSON] [--again-doc FILE]\n");
}

int main(int argc, char **argv)
{
    const char *sizes = "320x240";
    const char *png_prefix = NULL;
    const char *app_id = NULL;
    const char *state = NULL;
    const char *emits[16];
    const char *doc_path = NULL;
    const char *again_state = NULL;
    const char *again_doc = NULL;
    int again = 0;
    int first_nodes = -1;        /* what the first --doc render put up */
    const char *scrolls[8];
    int n_scrolls = 0;
    int n_emits = 0, dpi = 150, ticks = 2, want_tree = 1;
    /* SPEC.md section 9: the picture is taken at a tick, not "after a
     * while". `--tick` is the millisecond on the LVGL clock at which it is
     * taken, with every transition advanced deterministically to that point.
     * The default is settled: 1000 ms, past the end of any transition a
     * document may declare (the schema caps `ms` at 1000), which is what
     * uicheck grades - a target that is still easing into place is not yet
     * where a finger will find it. `--seed` fixes the renderer's PRNG so an
     * ambient `motion`, once one is drawn, gives the same frame at the same
     * tick on every run. @req UI-9 */
    int tick_ms = 1000;
    unsigned seed = 1;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--size") && i + 1 < argc)       sizes = argv[++i];
        else if (!strcmp(a, "--dpi") && i + 1 < argc)   dpi = atoi(argv[++i]);
        else if (!strcmp(a, "--shape") && i + 1 < argc) s_shape = argv[++i];
        else if (!strcmp(a, "--nav") && i + 1 < argc)   s_nav = argv[++i];
        else if (!strcmp(a, "--scale") && i + 1 < argc) s_scale = (float) atof(argv[++i]);
        else if (!strcmp(a, "--png") && i + 1 < argc)   png_prefix = argv[++i];
        else if (!strcmp(a, "--app") && i + 1 < argc)   app_id = argv[++i];
        else if (!strcmp(a, "--state") && i + 1 < argc) state = argv[++i];
        else if (!strcmp(a, "--ticks") && i + 1 < argc) ticks = atoi(argv[++i]);
        else if (!strcmp(a, "--tick") && i + 1 < argc)  tick_ms = atoi(argv[++i]);
        else if (!strcmp(a, "--seed") && i + 1 < argc)  seed = (unsigned) strtoul(argv[++i], NULL, 10);
        else if (!strcmp(a, "--no-tree"))               want_tree = 0;
        else if (!strcmp(a, "--doc") && i + 1 < argc)   doc_path = argv[++i];
        else if (!strcmp(a, "--again"))                 again = 1;
        else if (!strcmp(a, "--again-state") && i + 1 < argc) {
            again_state = argv[++i];
            again = 1;
        }
        else if (!strcmp(a, "--again-doc") && i + 1 < argc) {
            again_doc = argv[++i];
            again = 1;
        }
        else if (!strcmp(a, "--scroll") && i + 1 < argc && n_scrolls < 8)
            scrolls[n_scrolls++] = argv[++i];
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
        lumilang_set_seed(seed);
        mem_at("boot");

        host_clock_set_us(0);
        if (doc_path) {
            char *doc = slurp(doc_path);
            if (!doc) { fprintf(stderr, "cannot read %s\n", doc_path); return 3; }
            lumilang_report_t rep;
            esp_err_t err = lumilang_render(doc, state, &rep);
            free(doc);
            if (err != ESP_OK) {
                fprintf(stderr, "lumilang_render: %s\n", esp_err_to_name(err));
                return 3;
            }
            first_nodes = rep.nodes;
            printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"classes\":\"%s\","
                   "\"unknown_types\":%d,\"ignored_props\":%d,\"layers\":%d,"
                   "\"truncated\":%d,\"motion_declared\":%d}\n",
                   rep.nodes, rep.classes, rep.unknown_types, rep.ignored_props,
                   rep.layers, rep.truncated, rep.motion_declared);
            mem_at("open");
        } else {
            hp_boot();
            const plug_entry_t *app = app_id ? hp_open(app_id) : hp_home();
            if (!app) {
                fprintf(stderr, "no app %s in this set\n", app_id ? app_id : "(home)");
                return 3;
            }
            for (int i = 0; i < ticks; i++) hp_tick();
            for (int i = 0; i < n_emits; i++) { hp_emit(emits[i]); hp_tick(); }
            if (state) plug_refresh(state);
            mem_at("open");
        }

        for (int i = 0; i < n_scrolls; i++) {
            char id[64];
            int px = 0;
            const char *eq = strchr(scrolls[i], '=');
            if (!eq || (size_t) (eq - scrolls[i]) >= sizeof(id)) {
                fprintf(stderr, "not an ID=PX: %s\n", scrolls[i]);
                return 2;
            }
            snprintf(id, sizeof(id), "%.*s", (int) (eq - scrolls[i]), scrolls[i]);
            px = atoi(eq + 1);
            lv_obj_t *o = find_by_id(lv_screen_active(), id);
            if (!o) { fprintf(stderr, "no node with id %s\n", id); return 3; }
            lv_obj_scroll_to_y(o, px, LV_ANIM_OFF);
        }

        /* Render the same document a second time, the way a plugin
         * republishing on a timer does. `rebuilt` is the question the Sonos
         * work asked: a rebuild between a press and its release loses the
         * tap, so a refresh that changed nothing had better not be one. The
         * screen object's identity is the honest test - a rebuild replaces
         * it, a skip does not - and the tree dumped afterwards shows whether
         * a list that was scrolled stayed where the person left it. */
        if (again && doc_path) {
            lv_obj_t *before = lv_screen_active();
            /* `--again-doc` is a *different* document for the second render,
             * and it exists for one question: what is left on the glass when
             * the second one is refused. A refusal has to leave the first
             * document up - its widgets and the layers it declared - and
             * nothing at tier 2 could ask that before, because the second
             * render was always the same document as the first and a document
             * that opened would open again. So a refusal here is a result and
             * not an error: it is reported and the tree is dumped, which is
             * what the answer is read out of. @req CAP-1 @req DEV-9 */
            const char *second = again_doc ? again_doc : doc_path;
            char *doc = slurp(second);
            if (!doc) { fprintf(stderr, "cannot read %s\n", second); return 3; }
            lumilang_report_t rep;
            esp_err_t err = lumilang_render(doc, again_state ? again_state : state, &rep);
            free(doc);
            if (err != ESP_OK) {
                fprintf(stderr, "lumilang_render (again): %s\n", esp_err_to_name(err));
                if (!again_doc) return 3;
                /* `rebuilt` is the screen object's identity and is no longer
                 * the answer to DEV-9's question: lumilang_render() deletes a
                 * screen it can put back before building the replacement,
                 * so a refusal now comes back on a *new* screen object that
                 * carries the *first* document. `restored` is that document
                 * being what the renderer reports on the glass; the tree
                 * dump that follows is the proof. */
                const lumilang_report_t *now = lumilang_last_report();
                printf("@@AGAIN {\"rebuilt\":%s,\"refused\":\"%s\","
                       "\"restored\":%s,\"nodes_now\":%d}\n",
                       lv_screen_active() == before ? "false" : "true",
                       esp_err_to_name(err),
                       now && now->nodes == first_nodes ? "true" : "false",
                       now ? now->nodes : -1);
                mem_at("refused");
            } else {
                printf("@@AGAIN {\"rebuilt\":%s,\"state_changed\":%s}\n",
                       lv_screen_active() == before ? "false" : "true",
                       again_state ? "true" : "false");
                mem_at("again");
            }
        }

        /* Advance the clock to the requested tick in refresh-sized steps,
         * running LVGL's timers at each: an animation stepped once by 1000
         * ms and one stepped sixty times by 16 ms end at the same value,
         * but only the second passes through the frames a device would
         * draw, and a path callback that clamps per step would differ. The
         * plugin path has already moved the clock by hp_tick(); the tick is
         * absolute, so a document is not asked to travel backwards. */
        {
            int64_t now_ms = esp_timer_get_time() / 1000;
            for (int64_t t = now_ms; t < tick_ms; t += 16) {
                host_clock_set_us((t + 16 < tick_ms ? t + 16 : tick_ms) * 1000);
                lv_timer_handler();
            }
            printf("@@TICK {\"ms\":%d,\"seed\":%u}\n", tick_ms, seed);
        }
        lv_refr_now(s_disp);
        mem_at("drawn");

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
