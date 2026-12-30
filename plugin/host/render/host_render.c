/* @req PLG-21
 *
 * Tier 2: the real renderer, the real LVGL, no panel.
 *
 * What is different from the emulator is only the bottom of the stack. LVGL
 * is the copy in panel/managed_components, configured from the same
 * CONFIG_LV_* block the firmware was configured from (plugin/host/lvconf.py);
 * the renderer is lumilang/engine/lumilang.c unchanged; the runtime is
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
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_doc.h"
#include "lumilang_debug.h"
#include "lumilang_icons.h"
#include "lumilang_assets.h"   /* lumilang_image_want: --picture, @@IMAGE */
#include "lumilang_theme.h"
#include "images/icons_compiled.h"
#include "plug_doc.h"
#include "plug_view.h"
#include "navbar.h"
#include "lumilang_dump.h"
#include "lumilang_port_host.h"   /* lumilang_cache_psram: --psram-free */
#include "hostplug.h"
#include "png_write.h"
#include "fb_format.h"
#include "epd_frame.h"
#if LUMILANG_FRAME_LIST
#include "lumilang_frame_list.h"
#endif
#include "esp_timer.h"
#if LUMILANG_DENSITY
#endif

/* @req UI-37 - what the router did on this screen, after the frame: how
 * many lines are routed and which sides ran out of room. harness.py keeps
 * it as the dump's "routes"; uicheck.py grades it. */
static void route_line(void)
{
    lumilang_route_short_t s[16];
    int routed = lumilang_route_refresh();
    int n = lumilang_route_short(s, 16);
    printf("@@ROUTE {\"routes\":%d,\"short\":[", routed);
    for (int i = 0; i < n && i < 16; i++)
        printf("%s{\"id\":\"%s\",\"side\":\"%s\",\"routes\":%d,\"shortfall_px\":%d}",
               i ? "," : "", s[i].id, s[i].side, s[i].routes, s[i].shortfall_px);
    printf("]}\n");
}

static uint8_t *s_rgb;                 /* the "panel": w*h*3, top row first */
#if LUMILANG_EXACT_MOTION
static bool s_exact_motion;   /* --exact-motion: moving edges drawn as at rest, as the phone's wallpaper draws them (UI-205) */
#endif
static int s_ph_hash;           /* --phases-hash: flush into the panel and fold it after every frame */
static int s_w, s_h;

/* Zero for a command line: set by the resident entry point at the bottom of
 * this file, which renders many frames from one instance. `s_tick_base_ms` is
 * what `--tick` is measured from, which is zero unless a frame is resuming
 * the one before it. */
static int s_resident;
static int64_t s_tick_base_ms;

/* The board's colour format (fb_format.h): RGB565 unless `--color` names another. */
static lv_color_format_t s_cf = LV_COLOR_FORMAT_NATIVE;
static const char *s_ink;   /* --color epd-bwy / epd-bwr: the palette of a tri-colour board, drawn RGB565. @req UI-102 */
static bool s_epd;   /* --color epd: panel_display.c's e-paper frame (epd_frame.h), its L8 as --raw/--png. @req UI-96 */
static int s_fb;   /* --fb: an RGBA panel */

/* --fb's dirty rectangle: the union of what was flushed since lumilang_frame() cleared it. @req HA-1 */
static lv_area_t s_dirty = { 0, 0, -1, -1 };
#ifdef __WASMSIM__
static void ctx_flushed(const lv_area_t *area, int32_t x2);
#else
#define ctx_flushed(area, x2) ((void) 0)
#endif

/* The panel as RGB (--png, --raw) or as RGBA, a canvas ImageData's own layout (--fb). */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
#if LUMILANG_FRAME_LIST
    if (!frame_list_keeps())   /* the page draws the list: the CPU's frame holds its pieces alone */
#endif
    fb_flush(s_cf, area, px, s_rgb, s_w, s_fb ? 4 : 3);
    bool none = s_dirty.x1 > s_dirty.x2;
    s_dirty.x1 = none ? area->x1 : LV_MIN(s_dirty.x1, area->x1);
    s_dirty.y1 = none ? area->y1 : LV_MIN(s_dirty.y1, area->y1);
    int32_t x2 = LV_MIN(area->x2, s_w - 1);   /* an I1 area ends on a whole byte */
    s_dirty.x2 = none ? x2 : LV_MAX(s_dirty.x2, x2);
    s_dirty.y2 = none ? area->y2 : LV_MAX(s_dirty.y2, area->y2);
    ctx_flushed(area, x2);
    lv_display_flush_ready(disp);
}

static uint32_t tick_cb(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static lv_display_t *s_disp;
static void *s_buf;
#ifdef __WASMSIM__
static int ctx_surfaces(size_t fb_bytes, size_t band_bytes);
static void ctx_frame(int resume);
static int ctx_on(void);
static void ctx_display(lv_display_t *d);
#else
#define ctx_surfaces(fb, band) 0
#define ctx_on() 0
#define ctx_display(d) ((void) (d))
#endif

/* Bring up a display of this size. Called once per geometry; LVGL itself is
 * initialised once, because lv_init/lv_deinit round trips are not what this
 * harness is testing and a leak there would be blamed on the plugin. */
static const char *s_shape = "rect";
static const char *s_nav = "gesture";
static float s_scale = 1.0f;
/* --density (LUMILANG_DENSITY builds only, lumilang.h): device px per document px.
 * A heap, pool, cost or timing figure stands for a panel's only at d=1: at d=2
 * the frame is 4x the pixels and the faces 2x, so it is not printed at all. A
 * build without LUMILANG_DENSITY does not know the flag and refuses it. */
#if LUMILANG_DENSITY
static int s_density = 1;
#define MEASURED() (s_density == 1)
#define DEV(v) ((v) * s_density)
#else
#define MEASURED() 1
#define DEV(v) (v)
#endif

/* --icons DIR: a name the compiled icons lack is DIR/<name>.a8; in a browser, the Map of what the
 * document's `icons.provider` served (wasi.js). NULL: the compiled icons alone. */
static const char *s_icons_dir;
enum { ICON_SIDE_MAX = 48 };   /* a larger image is a picture (SPEC 5, `icon_store.max_icon`) */
static lumilang_icon_store_t s_icons;   /* lumilang's RAM store under host_icon_get(): render_cli() fills it */

static int s_partial;
static int s_band_lines = 40;   /* --band-lines: --partial's band height, 0 the whole frame */
static int s_inv;               /* --inval: host_inval.inc */
#if LUMILANG_FRAME_LIST
static int s_listed, s_list_kept;   /* --list: this call's, and what the display was last told. @req CAP-15 */

/* The display's draws go to the frame list or, after a call without --list, into its own frame again, the screen where it was. */
static void list_follow(bool display_is_new)
{
    enum { MODE_OFF, MODE_KEPT };
    if (s_listed != s_list_kept || (s_listed && display_is_new)) frame_list_start(s_listed ? MODE_KEPT : MODE_OFF, FRAME_TAKE_ALL);
    s_list_kept = s_listed;
}
#else
#define list_follow(display_is_new) ((void) 0)
#endif
static int s_board_loop;   /* --board-loop: panel/main/main.c's cadence */
static int s_resumed;      /* this call carried on the last one's tree and clock */
static void *s_buf2;   /* --partial only: the second of two banded buffers */

/* @req WEB-10 - the pointer a resumed frame drives, the same shape
 * plugin/host/board/host_board.c's g_board_pointer is: a position and a
 * pressed bit, read on LumiLang's pointer clock rather than by anything in
 * this file. `--touch`, `--tap` and `--drag` write it; nothing else does, so a document with no
 * touch never sees a state but RELEASED at 0,0 and renders exactly as it
 * always has. Started once, in engine_init(); it reads whichever display
 * display_open() created last - the clock outlives the display it reads
 * through, a resumed frame's whole reason to exist. */
static int32_t s_touch_x, s_touch_y;
static int s_touch_down;

/* #1705 - each press and release, with its own point, as panel_display.c's
 * edge ring keeps them: LumiLang reads on a 33 ms clock, so a first move that
 * lands before that read would otherwise be the press point, and a relative
 * drag would see no travel. Handed over before the live point. */
#define TOUCH_EDGES 8
static struct { int32_t x, y; int down; } s_edge[TOUCH_EDGES];
static unsigned s_edge_head, s_edge_tail;

static void touch_set(int32_t x, int32_t y, int down)
{
    if (down != s_touch_down && s_edge_head - s_edge_tail < TOUCH_EDGES) {
        s_edge[s_edge_head++ % TOUCH_EDGES] = (__typeof__(s_edge[0])) { x, y, down };
    }
    s_touch_x = x; s_touch_y = y; s_touch_down = down;
}

static void touch_read(void)
{
    if (!s_disp) return;   /* between displays: the edges wait for the next one */
    for (; s_edge_tail != s_edge_head; s_edge_tail++) {
        unsigned edge = s_edge_tail % TOUCH_EDGES;
        lumilang_input(s_edge[edge].x, s_edge[edge].y, s_edge[edge].down, lv_tick_get());   /* @req UI-113 */
    }
    lumilang_input(s_touch_x, s_touch_y, s_touch_down, lv_tick_get());
}

/* The display. @req WEB-10 */
static void display_close(void)
{
    lv_display_delete(s_disp);
    s_disp = NULL;
}

/* A band's lines: --partial's --band-lines, else (or 0) the whole frame. */
static int band_lines(int h)
{
    return s_partial && s_band_lines > 0 && s_band_lines < h ? s_band_lines : h;
}

/* --color epd-bwy / epd-bwr name the palette; plain epd none; anything else is not an e-paper colour. */
static bool epd_color_parse(const char *color, const char **ink)
{
    *ink = NULL;
    if (!color || strncmp(color, "epd-", 4)) return true;
    *ink = !strcmp(color, "epd-bwy") ? "bwy" : !strcmp(color, "epd-bwr") ? "bwr" : NULL;
    return *ink != NULL;
}

static void display_open(int w, int h, int dpi)
{
    /* A tree deleted under a running animation can leave the animation
     * behind - LVGL drops the ones whose `var` is the object being deleted,
     * and a renderer's own animation carries something else. The next
     * lv_timer_handler() then drives a callback at a freed widget. A process
     * that opened one display and exited never met it; a second --size and
     * every frame after the first of a resident instance do. */
    if (s_disp) lv_anim_delete_all();
    display_close();

    s_w = w;
    s_h = h;

    /* panel_display.c's own DRAW_BUFFER_LINES: two 40-line bands,
     * double-buffered, PARTIAL - not this rig's own FULL default (one
     * buffer sized to the whole screen). Decided once, so there is one
     * allocation per buffer rather than a full-screen one immediately
     * replaced by the real (smaller) band buffer under --partial. */
    size_t buf_bytes = fb_band_bytes(s_cf, w, band_lines(h));
    if (!ctx_surfaces((size_t) w * h * (s_fb ? 4 : 3), buf_bytes)) {
        free(s_rgb);
        free(s_buf);
        free(s_buf2);
        s_buf2 = NULL;
        s_rgb = calloc((size_t) w * h, s_fb ? 4 : 3);
        s_buf = malloc(buf_bytes);
        if (s_partial) s_buf2 = malloc(buf_bytes);
    }

#if LUMILANG_DENSITY
    /* At the panel's own size first, so LVGL's theme sizes itself for it. */
    s_disp = lv_display_create(w / s_density, h / s_density);
    if (s_density > 1) lv_display_set_resolution(s_disp, w, h);   /* created at the 1x size; LumiLang scales by LUMILANG_DENSITY */
#else
    s_disp = lv_display_create(w, h);
#endif
    lv_display_set_flush_cb(s_disp, flush_cb);
    if (s_ink) {
        epd_frame_attach_colour(s_disp, s_buf, buf_bytes);
    } else if (s_epd) {
        epd_frame_attach(s_disp, s_buf, buf_bytes);
    } else {
        lv_display_set_color_format(s_disp, s_cf);   /* panel_display.c's call, after create */
        lv_display_set_buffers(s_disp, s_buf, s_buf2, (uint32_t) buf_bytes,
                               s_partial ? LV_DISPLAY_RENDER_MODE_PARTIAL
                                         : LV_DISPLAY_RENDER_MODE_FULL);
    }
    lv_display_set_default(s_disp);
    ctx_display(s_disp);
#if LUMILANG_DENSITY
    lumilang_set_density(s_density);
#endif
#if LUMILANG_EXACT_MOTION
    lumilang_set_exact_motion(s_exact_motion);
#endif
    lumilang_icons_set(&s_icons);
    lumilang_set_dpi(dpi);
    /* The one panel property that cannot be derived from the framebuffer, and
     * the reason the `round` size class was dead code: 466x466 is a round
     * AMOLED or a square one and only a person knows which. On a device
     * nothing tells lumilang.c either - see lumilang.h. Here it is an argument,
     * which is the point of the tier. */
    lumilang_set_shape(s_shape);
    lumilang_set_scale(s_scale);
    /* The panel's layers, named once as main.c names them; the bar is drawn in
     * one of them, and the mode is applied with the shape, so a round panel
     * asked for buttons gets what a device would give it. @req UI-162 */
    static const char *const layer_names[] = { "sys_settings", "sys_nav", "sys_overlay", "sys_gesture", "sys_console", "sys_fps" };
    static bool named;
    named = named || lumilang_layers_name(layer_names, sizeof layer_names / sizeof layer_names[0]) == LUMILANG_OK;
    navbar_apply(navbar_mode_from(s_nav), !strcmp(s_shape, "round"));
}

static void report_draw(esp_err_t err, const lumilang_report_t *rep);

/* The renderer's own heap count, where it is kept (the wasm module, which
 * links lvglcmp's counting allocator); absent on a build that does not count. */
#ifdef __WASMSIM__
#include "cmp_heap.h"
static cmp_heap_t s_heap_at_mark;
static size_t s_theme_heap;   /* what the boot derivation left live: counted as when it ran in the build */
static void heap_mark(void)
{
    /* From the cold frame on: a resumed frame starts with its document already live. @req WEB-8 */
    if (s_resumed) return;
    if (!MEASURED()) return;
    (void) getenv("");   /* wasi-libc copies the environment into the heap at the first getenv(): before the mark, or each document is charged it */
    cmp_heap_read(&s_heap_at_mark);
    cmp_heap_mark();
}
static void heap_print(void)
{
    if (!MEASURED()) return;
    cmp_heap_t now;
    cmp_heap_read(&now);
    size_t base = s_heap_at_mark.live;
    printf(",\"heap_peak\":%zu,\"heap_live\":%zu", now.peak - base + s_theme_heap,
           (now.live > base ? now.live - base : 0) + s_theme_heap);
}
#else
#define heap_mark()  ((void) 0)
#define heap_print() ((void) 0)
#endif

/* The render hook plug.c calls. Same shape as render() in main.c. */
static void draw(const plug_entry_t *app, const char *state_json)
{
    if (!app || !app->api->view) return;
    lumilang_report_t rep = { 0 };
    const char *doc = app->api->view();
    if (doc == plug_view_boot) return;   /* @req UI-210: the panel's boot screen stays, and this tier has none */
    esp_err_t err = doc == plug_view_keep ? lumilang_patch_view(state_json, &rep)
                                          : lumilang_render_view(doc, state_json, &rep);
    report_draw(err, &rep);
}

/* plug_patch()'s hook, as patch() in main.c: no view() while a document of
 * ours is up. @req DEV-3 */
static void draw_patch(const plug_entry_t *app, const char *state_json)
{
    lumilang_report_t rep = { 0 };
    esp_err_t err = lumilang_patch_view(state_json, &rep);
    if (err == ESP_ERR_INVALID_STATE) {
        draw(app, state_json);
        return;
    }
    report_draw(err, &rep);
}

static void report_draw(esp_err_t err, const lumilang_report_t *rep)
{
    if (err != ESP_OK) {
        printf("@@LUMILANG {\"ok\":false,\"err\":\"%s\",\"line\":%d,\"col\":%d}\n",
               esp_err_to_name(err), rep->err_line, rep->err_col);
        fflush(stdout);
        return;
    }
#if LUMILANG_DENSITY
    if (!MEASURED()) {
        printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"classes\":\"%s\",\"unknown_types\":%d,"
               "\"ignored_props\":%d,\"image_placeholders\":%d,\"motion_declared\":%d,\"layers\":%d,\"truncated\":%d,\"depth\":%d}\n",
               rep->nodes, rep->classes, rep->unknown_types, rep->ignored_props, rep->image_placeholders,
               rep->motion_declared, rep->layers, rep->truncated, rep->depth);
        fflush(stdout);
        return;
    }
#endif
    printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"build_us\":0,"
           "\"classes\":\"%s\",\"unknown_types\":%d,\"ignored_props\":%d,\"image_placeholders\":%d,"
           "\"motion_declared\":%d,"
           "\"layers\":%d,\"truncated\":%d,\"depth\":%d}\n",
           rep->nodes, rep->classes, rep->unknown_types, rep->ignored_props, rep->image_placeholders,
           rep->motion_declared, rep->layers, rep->truncated, rep->depth);
    fflush(stdout);
}

extern void (*hp_render_hook)(const plug_entry_t *app, const char *state_json);
extern void (*hp_patch_hook)(const plug_entry_t *app, const char *state_json);
int lumilang_builds_debug(void);   /* lumilang.c: the screens built so far (LUMILANG_TEST_COUNTERS), which a patch leaves alone */

/* A document straight off the disk, with no plugin behind it.
 *
 * The tier renders a *plugin*, because that is what a panel runs and what a
 * regression is about. But a layout question is often about a document rather
 * than about the code that produced it - a document another branch owns, or
 * one written to try an idea - and building a throwaway plugin to look at one
 * is a tax on exactly the loop this harness exists to make cheap. So: --doc
 * renders a file through the same lumilang_load() the plugin path uses, with
 * the same dump and the same PNG out the other end. */
static char *slurp_len(const char *path, long *len)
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
    if (len) *len = n;
    return buf;
}

/* lumilang.schema.json's `icon_name`: nothing else names a file or is asked of a provider. */
static bool icon_name_ok(const char *s, size_t n)
{
    if (!n || n > 64 || strchr(":_.-", s[0])) return false;
    for (size_t i = 0; i < n; i++)
        if (!s[i] || !strchr("abcdefghijklmnopqrstuvwxyz0123456789:_.-", s[i])) return false;
    return true;
}

/* `path`'s image in lumilang's RAM store, PINNED so it goes with its last widget: the directory is the cache. */
static const lv_image_dsc_t *icon_from_file(const char *path, size_t len, lumilang_icon_t *held)
{
    long bytes = 0;
    char *file = slurp_len(path, &bytes);
    if (!file) return NULL;
    lumilang_icon_t put = lumilang_icons_ram.put_begin(path, len, (size_t) bytes, LUMILANG_ICON_PINNED);
    bool whole = put && lumilang_icons_ram.put_write(put, (const uint8_t *) file, (size_t) bytes);
    if (put && !whole) lumilang_icons_ram.put_abort(put);
    free(file);
    if (!whole || !lumilang_icons_ram.put_end(put)) return NULL;
    const lv_image_dsc_t *pic = lumilang_icons_ram.get(path, len, held);
    lumilang_icons_ram.release(put);
    return pic;
}

/* The compiled icons, then --icons' directory; a name neither has is said, for the host to fetch. @req UI-85 */
static const lv_image_dsc_t *host_icon_get(const char *name, size_t n, lumilang_icon_t *held)
{
    const lv_image_dsc_t *pic = icons_compiled.get(name, n, held);
    if (pic || !s_icons_dir || !icon_name_ok(name, n)) return pic;
    char path[512];
    int len = snprintf(path, sizeof path, "%s/%.*s.a8", s_icons_dir, (int) n, name);
    if (len < 0 || (size_t) len >= sizeof path) return NULL;
    pic = lumilang_icons_ram.get(path, (size_t) len, held);
    if (!pic) pic = icon_from_file(path, (size_t) len, held);
    if (!pic) {
        printf("@@ICON {\"want\":\"%.*s\"}\n", (int) n, name);
        return NULL;
    }
    if (pic->header.cf == LV_COLOR_FORMAT_A8 && pic->header.w <= ICON_SIDE_MAX && pic->header.h <= ICON_SIDE_MAX)
        return pic;
    fprintf(stderr, "icon '%.*s' is %ux%u, format %u: not an A8 of at most %d px a side; placeholder\n", (int) n, name,
            (unsigned) pic->header.w, (unsigned) pic->header.h, (unsigned) pic->header.cf, ICON_SIDE_MAX);
    lumilang_icons_ram.release(*held);
    *held = 0;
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
    if (!MEASURED() || ctx_on()) return;   /* a pool contexts share and grow is no panel's */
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

/* The line point compiles the documents up hold (UI-44) at a named moment, and those of `source`: general heap, not the
 * LVGL pool @@MEM reports. plugin/host/render/test_expr_pool_dedup.py reads it. */
static void expr_compiles_at(const char *source, const char *tag)
{
    if (!MEASURED()) return;
    printf("@@EXPRS {\"tag\":\"%s\",\"entries\":%d}\n", tag, lumilang_expr_debug_count());
    if (source) {
        printf("@@EXPRREF {\"tag\":\"%s\",\"src\":\"%s\",\"compiles\":%d}\n", tag, source,
               lumilang_expr_debug_compiles_of(source, (unsigned) strlen(source)));
    }
    fflush(stdout);
}

/* ---------------------------------------------------------------- driver */

static void usage(void)
{
    fprintf(stderr,
        "usage: render --size WxH[,WxH...] [--dpi N] [--shape rect|round]\n"
        "              [--nav gesture|buttons|edge] [--scale F]\n"
        "              [--exact-motion]  (LUMILANG_EXACT_MOTION builds: moving edges drawn\n"
        "                            as at rest, as the phone's wallpaper draws them)\n"
        "              [--app ID] [--png PREFIX] [--raw PREFIX] [--ticks N]\n"
        "              [--emit VERB]...\n"
        "              [--tick MS] [--seed N]\n"
        "              [--state JSON] [--no-tree] [--doc FILE] [--scroll ID=PX]\n"
        "              [--picture SLOT=FILE]...  (the LVGL binary image FILE, put through the link slot SLOT as a\n"
        "                            plugin's fetch does; the slots after a frame are named on @@IMAGE lines)\n"
        "              [--icons DIR]  (an icon the build lacks is DIR/<name>.a8;\n"
        "                            one not there is named on an @@ICON line)\n"
        "              [--globals JSON] [--again-globals JSON]  (UI-89: the host's\n"
        "                            globals before the render; after it, set and\n"
        "                            applied as a panel's host does)\n"
        "              [--globals-declared KEYS]  (each comma-separated key, fed\n"
        "                            by --globals, is declared by the built view,\n"
        "                            or no frame)\n"
        "              [--resume]   (resident hosts only: keep the tree and the\n"
        "                            clock, so --tick is time since the last\n"
        "                            frame and a `state` transition can ease)\n"
        "              [--same-doc] (with --resume: --doc is the document already\n"
        "                            shown, so only the state is patched)\n"
        "              [--touch X,Y,DOWN]  (resident hosts only: one pointer\n"
        "                            sample, read by LVGL's indev at this\n"
        "                            frame's tick - a drag is several resumed\n"
        "                            frames, each with its own --touch)\n"
        "              [--again] [--again-state JSON] [--again-doc FILE]\n"
        "              [--theme-msg JSON] [--again-theme-msg JSON]  (UI-61)\n"
        "              [--patch JSON] [--again-patch JSON]  (--state read in\n"
        "                            640-byte pieces and each patch merged in\n"
        "                            as trees, as lumilang-remote does - CAP-6)\n"
        "              [--again2-state JSON --again2-ms N] [--again2-doc FILE] [--anim-count]  (with --phases: a\n"
        "                            second patch N ms into the settle frames)\n"
        "              [--then-state JSON]...  (with --phases: up to 8 more patches, in turn,\n"
        "                            each timed with the heap after it and its 30 settle frames)\n"
        "              [--flow-state ID]  (a flow line's own phase_ms/loop_ms,\n"
        "                            after the tick advance below - @req UI-36)\n"
        "              [--bracket-ms N]  (isolated cost of one retarget + N ms)\n"
        "              [--phases N]  (parse, build, draw, patch and N frames, timed, for rendercost)\n"
        "              [--inval]  (with --phases, native: each refresh's invalidated areas against\n"
        "                            the pixels it changed, on stderr - host_inval.inc)\n"
        "              [--inval-script FILE]  (with --phases, native: events a line, each one's\n"
        "                            invalidation summed and stale-checked - invalscan)\n"
        "              [--band-lines N]  (--partial's band height, 40; 0 the whole frame)\n"
        "              [--join-slack N]  (px a band costs: areas apart join to save a band; 0 only areas that overlap)\n"
        "              [--scaled-cache BYTES]  (the cache policy's budget for scaled images; 0 turns them off)\n"
        "              [--phases-hash]  (and a hash of every frame's whole panel: a drawing change that\n"
        "                            keeps every pixel keeps it; never with a timing or Ir figure)\n"
        "              [--scene-counts]  (native: the 3D scene's test counters, @@S3 and @@S3PLACES/@@S3STALE)\n"
        "              [--partial]  (board-representative RENDER_MODE_PARTIAL,\n"
        "                            two 40-line bands, instead of this rig's\n"
        "                            default RENDER_MODE_FULL)\n"
        "              [--color rgb565|rgb565-swapped|i1|l8|epd|epd-bwy|epd-bwr]  (the board's colour format, rgb565;\n"
        "                            i1 is LVGL's threshold; epd the e-paper board's L8\n"
        "                            frame, antialiasing off, drawn FULL, themed mono light)\n"
        "              [--fb]  (an RGBA panel read through lumilang_fb() and\n"
        "                            lumilang_fb_dirty(), not --raw or --png)\n"
#if LUMILANG_FRAME_LIST
        "              [--list]  (every draw into the frame list, read through\n"
        "                            lumilang_frame_list_frame(); needs FULL,\n"
        "                            so no --partial)\n"
#endif
        "              [--board-loop]  (step the clock as panel/main/main.c's\n"
        "                            loop does, so a 33 ms refresh draws every\n"
        "                            33 ms rather than every third 16 ms step;\n"
        "                            with --resume the picture is the last\n"
        "                            refresh's, not one more draw at --tick)\n"
        "              [--scene-moving -1|0|1|2]  (a 3D scene's face edges: cheap\n"
        "                            while it turns, -1; always full quality, 0;\n"
        "                            whole pixels, 1; quarter-step blends, 2)\n");
}

/* Advance the simulated clock to `target_ms` (absolute, the same clock
 * host_clock_set_us() sets), running LVGL's own timers at each step - the
 * one place every caller in this file drives time forward. Fixed 16 ms steps
 * draw a 33 ms refresh every 48 ms; --board-loop steps as main.c's loop does
 * (the wait lv_timer_handler() returns, at most 10 ms), so it draws every 33. */
static void pump_clock_ms(int64_t target_ms)
{
    int64_t t = esp_timer_get_time() / 1000;
    for (uint32_t wait = 16; t < target_ms; wait = lv_timer_handler()) {
        int64_t step = !s_board_loop ? 16 : wait > 10 ? 10 : wait ? wait : 5;
        t = t + step < target_ms ? t + step : target_ms;
        host_clock_set_us(t * 1000);
    }
}

/* Deliberately noinline and its own symbol, so `valgrind --tool=callgrind
 * --toggle-collect=tick_bracket` counts exactly this - one new state against
 * the document up (fast_patch(), never a build), as a board takes a state
 * with no document text, plus the frames LVGL's own animation timer drives
 * in the following `ms` - and nothing before or after it, including the
 * first render's real widget-tree BUILD. */
static void __attribute__((noinline))
tick_bracket(const char *state_json, int ms)
{
    lumilang_report_t rep = { 0 };
    lumilang_patch(state_json, &rep);
    pump_clock_ms(esp_timer_get_time() / 1000 + ms);
}

/* The device's esp-mqtt piece: mqtt-link's MQTT_LINK_IN_BUFFER. */
#define DOC_PIECE 640

/* The core reader ended, NULL-safe; `err` is no_memory when there was none. */
static plug_doc_t *reader_end(plug_doc_reader_t *r, plug_doc_err_t *err)
{
    *err = (plug_doc_err_t) { "no_memory", 0, 0 };
    return r ? plug_doc_luminode_ops.end(r, err) : NULL;
}

/* A document file read and parsed in the pieces a board's broker hands it
 * over in, with no copy of its text - the path a streamed document takes on
 * the device (CAP-6) - then put on the glass. @req CAP-6 */
/* The root's `id`, as lumilang-remote's s_id names it in every report and emit. @req WEB-17 */
static char s_doc_name[40];

/* `path` read in the device's pieces; NULL with `err` said when refused or unreadable. */
static __attribute__((noinline)) plug_doc_t *ph_parse(const char *path, plug_doc_err_t *err)
{
    *err = (plug_doc_err_t) { "not_found", 0, 0 };
    int fd = open(path, O_RDONLY);   /* not stdio: its buffer would count as the document's */
    if (fd < 0) return NULL;
    char piece[DOC_PIECE];
    ssize_t n = 0;
    plug_doc_reader_t *r = plug_doc_luminode_ops.begin(true);   /* a document file @req FMT-29 */
    bool going = r != NULL;
    while (going && (n = read(fd, piece, sizeof piece)) > 0) going = plug_doc_luminode_ops.feed(r, piece, (size_t) n);
    close(fd);
    plug_doc_t *doc = reader_end(r, err);
    if (n < 0 && doc) {   /* a short read can still parse; it is not the file */
        plug_doc_luminode_ops.free_doc(doc);
        doc = NULL;
        *err = (plug_doc_err_t) { "read_failed", 0, 0 };
    }
    return doc;
}

static __attribute__((noinline)) esp_err_t ph_build(plug_doc_t *doc, const char *state, lumilang_report_t *rep)
{
    uint64_t fp;
    size_t len;
    luminode_doc_t *tree = plug_doc_unwrap(doc, &fp, &len);
    return lumilang_load_parsed(tree, fp, len, state, rep);
}

static esp_err_t render_file(const char *path, const char *state_json, lumilang_report_t *rep)
{
    plug_doc_err_t err;
    plug_doc_t *doc = ph_parse(path, &err);
    if (!doc && !strcmp(err.why, "not_found")) return ESP_ERR_NOT_FOUND;
    if (!doc) {
        rep->err_line = (int) err.line;
        rep->err_col = (int) err.col;
        fprintf(stderr, "document refused (%s) at line %u, column %u\n", err.why, err.line, err.col);
        return ESP_ERR_INVALID_ARG;
    }
    if (!plug_doc_luminode_ops.name(doc, s_doc_name, sizeof s_doc_name)) s_doc_name[0] = '\0';
    return ph_build(doc, state_json, rep);
}

/* JSON read through the core's reader in the device's pieces; exits when refused. */
static plug_doc_t *read_pieces(const char *json)
{
    plug_doc_reader_t *r = plug_doc_luminode_ops.begin(false);
    size_t n = strlen(json);
    for (size_t at = 0; r && at < n; at += DOC_PIECE)
        plug_doc_luminode_ops.feed(r, json + at, n - at < DOC_PIECE ? n - at : DOC_PIECE);
    plug_doc_err_t err;
    plug_doc_t *doc = reader_end(r, &err);
    if (!doc) { fprintf(stderr, "state refused (%s) at %u:%u\n", err.why, err.line, err.col); exit(3); }
    return doc;
}

/* A server's theme message, as lumilang-remote hands it over, before or after
 * the first screen; "null" is a cleared retain. @req UI-61 */
static void apply_theme(const char *json, const char *when)
{
    char report[1536];
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    lumilang_theme_view(strcmp(json, "null") ? read_pieces(json) : NULL, report, sizeof report);
    clock_gettime(CLOCK_MONOTONIC, &t1);
#if LUMILANG_DENSITY
    if (!MEASURED()) {
        printf("@@THEME {\"when\":\"%s\",\"report\":%s}\n", when, report);
        return;
    }
#endif
    printf("@@THEME {\"when\":\"%s\",\"host_us\":%ld,\"report\":%s}\n", when,
           (long) ((t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000), report);
}

/* The state as lumilang-remote keeps it: read in pieces, each patch merged in
 * as trees. Given to the renderer as a copy, since it takes what it gets. */
static plug_doc_t *s_tree_state;

static const char *tree_state(const char *state, const char *patch)
{
    plug_doc_err_t err = { "", 0, 0 };
    plug_doc_t *over = read_pieces(patch ? patch : "{}");
    plug_doc_t *base = s_tree_state ? s_tree_state : state ? read_pieces(state) : NULL;
    plug_doc_t *merged = plug_doc_luminode_ops.merge(base, over, false, &err);
    plug_doc_t *given = merged ? plug_doc_luminode_ops.merge(merged, NULL, false, &err) : NULL;
    plug_doc_luminode_ops.free_doc(over);
    if (base) plug_doc_luminode_ops.free_doc(base);
    if (!given) { fprintf(stderr, "merge refused (%s)\n", err.why); exit(3); }
    s_tree_state = merged;
    uint64_t fp;
    size_t len;
    lumilang_state_give(plug_doc_unwrap(given, &fp, &len));
    return lumilang_state_tree;
}

/* @req UI-28 - one struct instead of a dozen main() locals. Argument
 * parsing and the "again" retarget logic below both need to reach most of
 * these, and threading a struct through several small functions is what
 * lets each one stay small enough for complexcheck's own gate - a single
 * function carrying every flag and every branch could not. */
typedef struct {
    const char *sizes;
    const char *png_prefix;
    const char *raw_prefix;
    const char *app_id;
    const char *state;
    const char *globals, *again_globals;   /* UI-89: the host keys a document declares */
    const char *globals_declared;          /* comma-separated --globals keys the built view must declare */
    const char *emits[16];
    int n_emits;
    const char *doc_path;
    const char *again_state;
    const char *patch;
    const char *again_patch;
    const char *again_doc;
    const char *theme, *again_theme;
    int again;
    const char *again2_state, *again2_doc;
    int again2_ms;
    const char *then_states[8];
    int then_count;
    int anim_count;
    const char *expr_ref;
    const char *flow_state_id;
    int bracket_ms;
    int partial;
    int board_loop;
#if LUMILANG_FRAME_LIST
    int listed;
#endif
    int fb;
    const char *color;   /* --color: fb_format.h */
    int resume;
    int same_doc;
    const char *scrolls[8];
    int n_scrolls;
    const char *pictures[8];   /* --picture SLOT=FILE */
    int n_pictures;
    int redraw, keys, scene_counts;
#ifndef __WASMSIM__
    int gesture_drag;
    const char *gesture;   /* --tap X,Y | --drag X,Y0,Y1,FRAMES[,SETTLE_MS], several joined by ';' */
    const char *sweep;     /* --sweep ID=FROM:TO:STEP */
    const char *audit;     /* --carry-audit LEG|LEG...: ID=FROM:TO:STEP walks and state=JSON patches */
#endif
    int touch_have, touch_x, touch_y, touch_down;
    int dpi, ticks, want_tree;
    int tick_ms;
    unsigned seed;
    int phases;
    const char *inval_script;   /* --inval-script: host_inval.inc */
} render_opts_t;

#if LUMILANG_FRAMEBENCH
/* --frame PATCH [--back PATCH] [--repeat N] [--warm W] [--no-flush]: the chip's FRAME verb on this harness (a private repository's
 * framebench module), the same JSON line. Only a build made with the switch has it. @req MEA-10 */
static const char *s_frame_patch, *s_frame_back;
static int s_frame_repeat = 1, s_frame_warm = 3;
static bool s_frame_flush = true;
int framebench_run_host(const char *patch, const char *back, int repeat, int warm, bool flush);
/* --bench-add "NAME FRAME-WORDS" (up to 8) [--bench-sessions N]: the chip's BENCH verb, one answer for all cases. @req MEA-16 */
static const char *s_bench_add[8];
static int s_bench_adds, s_bench_sessions = 1;
int framebench_suite_host(const char *const *adds, int count, int sessions);
#endif

static void opts_defaults(render_opts_t *o)
{
    memset(o, 0, sizeof *o);
    o->sizes = "320x240";
    o->dpi = 150;
    o->ticks = 2;
    o->want_tree = 1;
    o->again2_ms = -1;
    o->bracket_ms = -1;
    /* SPEC.md section 9: the picture is taken at a tick, not "after a
     * while". `--tick` is the millisecond on the LVGL clock at which it is
     * taken, with every transition advanced deterministically to that
     * point. The default is settled: 1000 ms, past the end of any
     * transition a document may declare (the schema caps `ms` at 1000),
     * which is what uicheck grades. `--seed` fixes the renderer's PRNG so
     * an ambient `motion` gives the same frame at the same tick on every
     * run. @req UI-9 */
    o->tick_ms = 1000;
    o->seed = 1;
}

/* Six small dispatchers rather than one long chain: lizard (this tree's
 * complexity gate, tools/complexcheck.py) counts each `&&` as its own
 * branch, so the "does this flag take a value" check inside every
 * `--foo VALUE` arm costs as much CCN as the flag itself. Splitting by
 * group keeps every one of them well under GATE_CCN=15 for the same
 * total behaviour - each still returns 1 the instant it recognises `a`,
 * so the net effect is the same left-to-right "first match wins" as one
 * chain would have been. */
static int parse_geom_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--size") && *i + 1 < argc)  { o->sizes = argv[++*i]; return 1; }
    if (!strcmp(a, "--dpi") && *i + 1 < argc)   { o->dpi = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "--shape") && *i + 1 < argc) { s_shape = argv[++*i]; return 1; }
    if (!strcmp(a, "--nav") && *i + 1 < argc)   { s_nav = argv[++*i]; return 1; }
    return 0;
}

static int parse_display_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--scale") && *i + 1 < argc) { s_scale = (float) atof(argv[++*i]); return 1; }
    if (!strcmp(a, "--fb")) { o->fb = 1; return 1; }
#if LUMILANG_FRAME_LIST
    if (!strcmp(a, "--list")) { o->listed = 1; return 1; }
#endif
#if LUMILANG_EXACT_MOTION
    if (!strcmp(a, "--exact-motion")) { s_exact_motion = true; return 1; }
#endif
#if LUMILANG_DENSITY
    if (!strcmp(a, "--density") && *i + 1 < argc) { s_density = atoi(argv[++*i]) == 2 ? 2 : 1; return 1; }
#endif
    const struct { const char *flag; const char **to; } str[] = {
        { "--png", &o->png_prefix }, { "--raw", &o->raw_prefix }, { "--app", &o->app_id }, { "--state", &o->state },
        { "--globals", &o->globals }, { "--again-globals", &o->again_globals },
        { "--globals-declared", &o->globals_declared },
    };
    for (size_t k = 0; k < sizeof str / sizeof *str; k++)
        if (!strcmp(a, str[k].flag) && *i + 1 < argc) { *str[k].to = argv[++*i]; return 1; }
    return 0;
}

#if LUMILANG_FRAMEBENCH
static int parse_frame_argument(int argc, char **argv, int *index)
{
    const char *option = argv[*index];
    if (!strcmp(option, "--frame") && *index + 1 < argc)  { s_frame_patch = argv[++*index]; return 1; }
    if (!strcmp(option, "--back") && *index + 1 < argc)   { s_frame_back = argv[++*index]; return 1; }   /* the patch that puts the screen back: each patch frame is followed by it */
    if (!strcmp(option, "--repeat") && *index + 1 < argc) { s_frame_repeat = atoi(argv[++*index]); return 1; }
    if (!strcmp(option, "--warm") && *index + 1 < argc)   { s_frame_warm = atoi(argv[++*index]); return 1; }
    if (!strcmp(option, "--no-flush"))                { s_frame_flush = false; return 1; }
    if (!strcmp(option, "--bench-add") && *index + 1 < argc && s_bench_adds < 8) { s_bench_add[s_bench_adds++] = argv[++*index]; return 1; }
    if (!strcmp(option, "--bench-sessions") && *index + 1 < argc) { s_bench_sessions = atoi(argv[++*index]); return 1; }
    return 0;
}
#endif

static int parse_run_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--ticks") && *i + 1 < argc) { o->ticks = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "--tick") && *i + 1 < argc)  { o->tick_ms = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "--seed") && *i + 1 < argc)  { o->seed = (unsigned) strtoul(argv[++*i], NULL, 10); return 1; }
    if (!strcmp(a, "--no-tree"))                { o->want_tree = 0; return 1; }
    if (!strcmp(a, "--same-doc"))               { o->same_doc = 1; return 1; }
    if (!strcmp(a, "--resume"))                 { o->resume = 1; return 1; }
    if (!strcmp(a, "--phases") && *i + 1 < argc) { o->phases = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "--phases-hash")) { s_ph_hash = 1; return 1; }
#if LUMILANG_FRAMEBENCH
    return parse_frame_argument(argc, argv, i);
#else
    return 0;
#endif
}

static int parse_theme_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (*i + 1 >= argc) return 0;
    if (!strcmp(a, "--theme-msg"))       { o->theme = argv[++*i]; return 1; }
    if (!strcmp(a, "--again-theme-msg")) { o->again_theme = argv[++*i]; return 1; }
    return 0;
}

static int parse_doc_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--doc") && *i + 1 < argc) { o->doc_path = argv[++*i]; return 1; }
    if (!strcmp(a, "--icons") && *i + 1 < argc) { s_icons_dir = argv[++*i]; return 1; }
    if (!strcmp(a, "--again")) { o->again = 1; return 1; }
    if (!strcmp(a, "--patch") && *i + 1 < argc) { o->patch = argv[++*i]; return 1; }
    if (!strcmp(a, "--again-patch") && *i + 1 < argc) { o->again_patch = argv[++*i]; return 1; }
    if (!strcmp(a, "--again-state") && *i + 1 < argc) {
        o->again_state = argv[++*i];
        o->again = 1;
        return 1;
    }
    if (!strcmp(a, "--again-doc") && *i + 1 < argc) {
        o->again_doc = argv[++*i];
        o->again = 1;
        return 1;
    }
    return 0;
}

/* @req UI-28 - the retarget/measurement flags this requirement added. */
static int parse_anim_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--anim-count")) { o->anim_count = 1; return 1; }
    if (*i + 1 >= argc) return 0;
    const char *value = argv[*i + 1];
    if (!strcmp(a, "--again2-state"))     o->again2_state = value;
    else if (!strcmp(a, "--again2-ms"))   o->again2_ms = atoi(value);
    else if (!strcmp(a, "--again2-doc"))  o->again2_doc = value;
    else if (!strcmp(a, "--then-state") && o->then_count < 8) o->then_states[o->then_count++] = value;
    else if (!strcmp(a, "--expr-ref"))    o->expr_ref = value;
    else if (!strcmp(a, "--flow-state"))  o->flow_state_id = value;
    else if (!strcmp(a, "--bracket-ms"))  o->bracket_ms = atoi(value);
    else return 0;
    ++*i;
    return 1;
}

/* @req UI-28 - --partial alongside the two repeatable array flags, so
 * every flag this requirement did not add stays in the four groups above
 * unchanged. */
/* --inval and --inval-script: host_inval.inc; --join-slack: lumilang_set_join_slack(), which joins what is invalidated. */
static int parse_inval_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    if (!strcmp(argv[*i], "--inval")) { s_inv = 1; return 1; }
    if (!strcmp(argv[*i], "--join-slack") && *i + 1 < argc) {   /* @req UI-127 */
        lumilang_set_join_slack((uint32_t) atoi(argv[++*i]));
        return 1;
    }
    if (strcmp(argv[*i], "--inval-script") || *i + 1 >= argc) return 0;
    s_inv = 1;
    o->inval_script = argv[++*i];
    return 1;
}

/* --scaled-cache BYTES: the cache policy's budget for scaled images; 0 turns them off. @req UI-94 */
static int parse_cache_arg(int argc, char **argv, int *i)
{
    if (strcmp(argv[*i], "--scaled-cache") || *i + 1 >= argc) return 0;
    long budget = atol(argv[++*i]);
    lumilang_set_cache_policy(&(lumilang_cache_policy_t) { .enabled = budget > 0, .budget_bytes = (size_t) budget,
                                                     .memory_class = LUMILANG_MEM_CACHE });
    return 1;
}

static int parse_list_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--partial")) { o->partial = 1; return 1; }
    if (!strcmp(a, "--band-lines") && *i + 1 < argc) { s_band_lines = atoi(argv[++*i]); return 1; }
    if (!strcmp(a, "--board-loop")) { o->board_loop = 1; return 1; }
    if (!strcmp(a, "--color") && *i + 1 < argc) { o->color = argv[++*i]; return 1; }
    if (!strcmp(a, "--scroll") && *i + 1 < argc && o->n_scrolls < 8) {
        o->scrolls[o->n_scrolls++] = argv[++*i];
        return 1;
    }
    if (!strcmp(a, "--emit") && *i + 1 < argc && o->n_emits < 16) {
        o->emits[o->n_emits++] = argv[++*i];
        return 1;
    }
    return 0;
}

/* @req WEB-10 - `--touch X,Y,DOWN`, its own dispatcher rather than folded
 * into parse_run_arg: same reasoning as parse_anim_arg's own comment, one
 * more `&&` chain there would cost CCN this flag did not need to spend. */
static int parse_touch_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--picture") && *i + 1 < argc) {   /* a link's frame, put through its slot after the frame is built */
        if (o->n_pictures < 8) o->pictures[o->n_pictures++] = argv[*i + 1];
        (*i)++;
        return 1;
    }
    if (!strcmp(a, "--touch") && *i + 1 < argc) {
        int x, y, d;
        if (sscanf(argv[++*i], "%d,%d,%d", &x, &y, &d) == 3) {
            o->touch_have = 1;
            o->touch_x = x;
            o->touch_y = y;
            o->touch_down = d;
        }
        return 1;
    }
    return 0;
}

/* ---- Bench flags: rotbench.py's --redraw, scroll.py's --sweep/--tap/--drag.
 * Native only: render.wasm (__WASMSIM__, served by the docs site) gets the
 * no-op stubs below, so no shipped build carries them. --redraw counts what
 * LVGL asked to flush; --keys-verify (UI-57) reads what a finger's write
 * passed over: @@KEYS; --scene-counts prints the 3D scene's counters
 * (@@S3, @@S3PLACES, @@S3STALE), which a plain render never does. */
#ifndef __WASMSIM__
static uint64_t s_flushed_px;
static uint32_t s_flushes;

static void flush_counted(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    s_flushed_px += (uint64_t) lv_area_get_size(area);
    s_flushes++;
    flush_cb(disp, area, px);
}

/* The bench flags that take the next argument as their text: --sweep and --carry-audit. */
static int bench_text_option(int argc, char **argv, int *at, render_opts_t *options)
{
    const char **into = !strcmp(argv[*at], "--sweep") ? &options->sweep : !strcmp(argv[*at], "--carry-audit") ? &options->audit : NULL;
    if (!into || *at + 1 >= argc) return 0;
    *into = argv[++*at];
    return 1;
}

static int bench_arg(int argc, char **argv, int *i, render_opts_t *o)
{
    if (strcmp(argv[*i], "--redraw") == 0) return o->redraw = 1;
    if (strcmp(argv[*i], "--keys-verify") == 0) return o->keys = 1;
    if (strcmp(argv[*i], "--scene-counts") == 0) return o->scene_counts = 1;
    if ((!strcmp(argv[*i], "--tap") || !strcmp(argv[*i], "--drag") || !strcmp(argv[*i], "--drag-xy")) && *i + 1 < argc) {
        o->gesture = argv[*i + 1];
        o->gesture_drag = argv[*i][2] != 'd' ? 0 : argv[*i][6] ? 2 : 1;
        (*i)++;
        return 1;
    }
    if (bench_text_option(argc, argv, i, o)) return 1;
    if (strcmp(argv[*i], "--psram-free") == 0 && *i + 1 < argc) { lumilang_cache_psram = strtoull(argv[++*i], NULL, 10); return 1; }
    if (strcmp(argv[*i], "--scene-moving") == 0 && *i + 1 < argc) { lumilang_s3_moving = atoi(argv[++*i]); return 1; }
    return 0;
}

/* A bad bench flag is the caller's mistake: say which, and stop (2 usage, 3 nothing found, 4 a write failed). */
static void __attribute__((noreturn)) bench_die(int code, const char *why, const char *what)
{
    fprintf(stderr, "%s: %s\n", why, what);
    exit(code);
}

/* Board cadence: the refresh timer fires every 33 ms. */
#define FRAME_MS_BENCH 33

/* One scroll position and the frame after it, the scroller's last offset returned; own symbol for callgrind --toggle-collect=sweep_step. */
/* @lv-obj-del RH1 sweep_step.arm: lv_obj_get_scroll_dir lv_obj_scroll_to_x lv_obj_scroll_to_y -> lumilang_tree_scroll_debug */
static int32_t __attribute__((noinline)) sweep_step(void *scroller, int px, const lumilang_virt_t **window)
{
    int32_t end = lumilang_tree_scroll_debug(scroller, DEV(px), window);
    pump_clock_ms(esp_timer_get_time() / 1000 + FRAME_MS_BENCH);
    return end;
}

/* One finger move and the frame after it; own symbol for callgrind --toggle-collect=drag_frame. */
static void __attribute__((noinline)) drag_frame(int x, int y, int64_t t)
{
    s_touch_x = DEV(x); s_touch_y = DEV(y);
    pump_clock_ms(t);
}

/* With --raw, a drag's every frame, the one before the first move first, appended to <raw>-drag.rgb. */
static FILE *drag_raw_open(const render_opts_t *o)
{
    char path[512];
    if (!o->gesture_drag || !o->raw_prefix) return NULL;
    snprintf(path, sizeof(path), "%s-drag.rgb", o->raw_prefix);
    FILE *f = fopen(path, "wb");
    if (!f) bench_die(4, "--raw: could not write", path);
    return f;
}

static void drag_raw_frame(FILE *f)
{
    if (f && fwrite(s_rgb, 1, (size_t) s_w * s_h * 3, f) != (size_t) s_w * s_h * 3) bench_die(4, "--raw: short write of", "a drag frame");
}

/* --tap X,Y, --drag X,Y0,Y1,FRAMES[,SETTLE_MS] or --drag-xy X0,Y0,X1,Y1,FRAMES[,SETTLE_MS[,BACK]] through the indev,
 * in document px, BACK more frames returning to X0,Y0 before the lift. */
static void bench_stroke(const render_opts_t *o, const char *stroke)
{
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, frames = 0, settle = 400, back = 0, got;
    if (o->gesture_drag == 2)
        got = sscanf(stroke, "%d,%d,%d,%d,%d,%d,%d", &x0, &y0, &x1, &y1, &frames, &settle, &back) - 1;
    else {
        got = sscanf(stroke, o->gesture_drag ? "%d,%d,%d,%d,%d" : "%d,%d", &x0, &y0, &y1, &frames, &settle);
        x1 = x0;
    }
    if (got < (o->gesture_drag ? 4 : 2))
        bench_die(2, "--tap wants X,Y, --drag X,Y0,Y1,FRAMES and --drag-xy X0,Y0,X1,Y1,FRAMES, got", stroke);
    if (!o->gesture_drag) y1 = y0;
    int64_t t = esp_timer_get_time() / 1000;
    s_touch_x = DEV(x0); s_touch_y = DEV(y0); s_touch_down = 1;
    pump_clock_ms(t += 2 * FRAME_MS_BENCH);
    FILE *raw = drag_raw_open(o);
    drag_raw_frame(raw);
    for (int f = 1; f <= frames; f++) {
        drag_frame(x0 + (x1 - x0) * f / frames, y0 + (y1 - y0) * f / frames, t += FRAME_MS_BENCH);
        drag_raw_frame(raw);
    }
    for (int f = 1; f <= back; f++) {
        drag_frame(x1 + (x0 - x1) * f / back, y1 + (y0 - y1) * f / back, t += FRAME_MS_BENCH);
        drag_raw_frame(raw);
    }
    if (raw) fclose(raw);
    s_touch_down = 0;
    pump_clock_ms(t += settle);
}

/* Each ';'-joined stroke of the gesture in turn; own symbol for --toggle-collect=bench_gesture. */
static void __attribute__((noinline)) bench_gesture(const render_opts_t *o)
{
    for (const char *stroke = o->gesture; stroke; stroke = strchr(stroke, ';')) {
        if (*stroke == ';') stroke++;
        bench_stroke(o, stroke);
    }
}

typedef struct { uint32_t steps, moves, records; uint64_t fnv; } sweep_stat_t;

/* Whether the virtual window differs from the last sample, which it becomes. */
static int window_moved(const lumilang_virt_t *vt, int *first, int *n)
{
    int moved = vt && (vt->real_first != *first || vt->real_n != *n);
    if (vt) { *first = vt->real_first; *n = vt->real_n; }
    return moved;
}

/* One position on from `*px` toward `to`, STEP px at most; false once it stands there. */
static bool sweep_advance(int *px, int to, int step)
{
    if (*px == to) return false;
    *px = LV_ABS(to - *px) <= step ? to : *px + (to > *px ? step : -step);
    return true;
}

/* STEP px a frame from FROM to TO, the records and the virtual window sampled after each. */
static void sweep_walk(void *scroller, const lumilang_virt_t *window, int from, int to, int step, sweep_stat_t *stats)
{
    int last_first = window ? window->real_first : 0, last_n = window ? window->real_n : 0;
    for (int px = from; sweep_advance(&px, to, step);) {
        sweep_step(scroller, px, &window);
        stats->steps++;
        /* @lv-obj-del RH1 sweep_walk.arm,tree_nodes: lv_obj_get_child_count*2 lv_obj_get_child -> lumilang_tree_records_debug */
        uint32_t records = lumilang_tree_records_debug();
        if (records > stats->records) stats->records = records;
        stats->moves += window_moved(window, &last_first, &last_n);
        if (s_ph_hash)   /* --phases-hash: every step's whole panel folded in */
            for (size_t byte = 0, bytes = (size_t) s_w * s_h * 3; byte < bytes; byte++) stats->fnv = (stats->fnv ^ s_rgb[byte]) * 1099511628211ULL;
    }
}

/* --sweep ID=FROM:TO:STEP: TO -1 is the end of the range. Prints what was flushed, the records and the pool. */
static void bench_sweep(const render_opts_t *o)
{
    char id[64];
    int from = 0, to = 0, step = 0;
    const char *eq = strchr(o->sweep, '=');
    if (!eq || (size_t) (eq - o->sweep) >= sizeof id || sscanf(eq + 1, "%d:%d:%d", &from, &to, &step) < 3 || step <= 0)
        bench_die(2, "--sweep wants ID=FROM:TO:STEP, STEP above 0, got", o->sweep);
    snprintf(id, sizeof id, "%.*s", (int) (eq - o->sweep), o->sweep);
    void *scroller = lumilang_tree_scroller_debug(id, strlen(id));
    if (!scroller) bench_die(3, "--sweep: no scroller with id", id);
    const lumilang_virt_t *window;
    /* @lv-obj-del RH1 bench_sweep.arm: lv_obj_get_scroll_bottom -> sweep_step */
    int32_t end = sweep_step(scroller, from, &window);
    if (to < 0) to = (int) (end / DEV(1));
    s_flushed_px = 0; s_flushes = 0;
    if (!o->redraw) lv_display_set_flush_cb(s_disp, flush_counted);
    sweep_stat_t st = { .fnv = 14695981039346656037ULL };
    uint32_t fills = lumilang_cache_fills, blits = lumilang_cache_blits;
    sweep_walk(scroller, window, from, to, step, &st);
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    printf("@@SWEEP {\"steps\":%u,\"moves\":%u,\"px\":%llu,\"flushes\":%u,\"records\":%u,"
           "\"pool_used\":%u,\"pool_max_used\":%u,\"pool_total\":%u,"
           "\"cache_fills\":%u,\"cache_blits\":%u,\"hash\":\"%016llx\"}\n",
           st.steps, st.moves, (unsigned long long) s_flushed_px, (unsigned) s_flushes,
           st.records ? st.records : lumilang_tree_records_debug(),
           (unsigned) (m.total_size - m.free_size), (unsigned) m.max_used, (unsigned) m.total_size,
           (unsigned) (lumilang_cache_fills - fills), (unsigned) (lumilang_cache_blits - blits), (unsigned long long) st.fnv);
    fflush(stdout);
}

typedef struct { uint32_t steps, off_steps, off_boxes, patches, patch_off, moved, glides, drags; } audit_stat_t;

/* One checked position of a scroller: its boxes against a full layout of the same state, and whether its offset moved since `*last`. */
static void audit_one(void *scroller, int32_t *last, audit_stat_t *stats)
{
    int32_t off = lumilang_tree_carry_audit_debug(), at;
    lumilang_tree_sweep_debug(scroller, INT32_MIN, &at);
    stats->steps++;
    stats->off_steps += off != 0;
    stats->off_boxes += off > 0 ? (uint32_t) off : 0;
    stats->moved += at != *last;
    *last = at;
}

static void *audit_scroller(const char *id, size_t length)
{
    char name[64];
    snprintf(name, sizeof name, "%.*s", (int) length, id);
    void *scroller = lumilang_tree_scroller_debug(name, strlen(name));
    if (!scroller) bench_die(3, "--carry-audit: no scroller with id", name);
    return scroller;
}

/* `ID=FROM:TO:STEP` walks a scroller by hand; each step's boxes checked against a full layout of the same state. */
static void audit_walk(const char *part, audit_stat_t *stats)
{
    int from = 0, to = 0, step = 0;
    const char *equals = strchr(part, '=');
    if (!equals || sscanf(equals + 1, "%d:%d:%d", &from, &to, &step) < 3 || step <= 0)
        bench_die(2, "--carry-audit wants ID=FROM:TO:STEP, glide=ID:TO, ticks=ID:N, drag=ID:X0,Y0,X1,Y1,FRAMES,SETTLE, state=JSON or scale=F, got", part);
    void *scroller = audit_scroller(part, (size_t) (equals - part));
    const lumilang_virt_t *window;
    int32_t last = 0;
    sweep_step(scroller, from, &window);
    lumilang_tree_sweep_debug(scroller, INT32_MIN, &last);
    for (int px = from; sweep_advance(&px, to, step);) {
        sweep_step(scroller, px, &window);
        audit_one(scroller, &last, stats);
    }
}

/* The timer's ticks of `ms` ms, 16 ms each, each one checked: the sweeps LVGL's animation timer runs on its own. */
static void audit_ticks(void *scroller, int ms, audit_stat_t *stats)
{
    int32_t last;
    lumilang_tree_sweep_debug(scroller, INT32_MIN, &last);
    for (int done = 0; done < ms; done += 16) {
        pump_clock_ms(esp_timer_get_time() / 1000 + 16);
        audit_one(scroller, &last, stats);
    }
}

/* `glide=ID:TO` starts the sweep a lift or a focus starts (document px); `ticks=ID:MS` lets the timer run it. */
static void audit_glide(const char *part, audit_stat_t *stats)
{
    char id[64];
    int to = 0, ms = 0;
    const char *equals = strchr(part, '='), *colon = equals ? strchr(equals, ':') : NULL;
    bool start = !strncmp(part, "glide=", 6);
    if (!colon || (size_t) (colon - equals - 1) >= sizeof id || sscanf(colon + 1, "%d", start ? &to : &ms) < 1)
        bench_die(2, "--carry-audit: glide=ID:TO or ticks=ID:MS, got", part);
    snprintf(id, sizeof id, "%.*s", (int) (colon - equals - 1), equals + 1);
    void *scroller = audit_scroller(id, strlen(id));
    if (!start) { audit_ticks(scroller, ms, stats); return; }
    lumilang_tree_sweep_debug(scroller, DEV(to), NULL);
    stats->glides++;
}

/* `drag=ID:X0,Y0,X1,Y1,FRAMES,SETTLE_MS`: a finger down, moved FRAMES frames, lifted, the lift's sweep (snap, overshoot) run for
 * SETTLE_MS; every frame and tick checked. */
static void audit_drag(const char *part, audit_stat_t *stats)
{
    int x0, y0, x1, y1, frames, settle;
    const char *colon = strchr(part, ':');
    if (!colon || sscanf(colon + 1, "%d,%d,%d,%d,%d,%d", &x0, &y0, &x1, &y1, &frames, &settle) < 6 || frames <= 0)
        bench_die(2, "--carry-audit: drag=ID:X0,Y0,X1,Y1,FRAMES,SETTLE_MS, got", part);
    void *scroller = audit_scroller(part + 5, (size_t) (colon - part - 5));
    int32_t last;
    lumilang_tree_sweep_debug(scroller, INT32_MIN, &last);
    int64_t clock_ms = esp_timer_get_time() / 1000;
    s_touch_x = DEV(x0); s_touch_y = DEV(y0); s_touch_down = 1;
    pump_clock_ms(clock_ms += 2 * FRAME_MS_BENCH);
    for (int frame = 1; frame <= frames; frame++) {
        drag_frame(x0 + (x1 - x0) * frame / frames, y0 + (y1 - y0) * frame / frames, clock_ms += FRAME_MS_BENCH);
        audit_one(scroller, &last, stats);
    }
    s_touch_down = 0;
    audit_ticks(scroller, settle, stats);
    stats->drags++;
}

/* --carry-audit LEG|LEG: each part checks the boxes against a full layout (the carry's premise): ID=FROM:TO:STEP a walk, glide=ID:TO and
 * ticks=ID:MS a timer's sweep, drag=ID:... a finger and its lift, state=JSON a patch, scale=F a rebuild. */
static void __attribute__((noinline)) bench_audit(const render_opts_t *options)
{
    if (!options->audit) return;
    char script[2048];
    snprintf(script, sizeof script, "%s", options->audit);
    audit_stat_t stats = { 0 };
    char *save = NULL;
    const char *state = options->again_state ? options->again_state : options->state;
    for (char *part = strtok_r(script, "|", &save); part; part = strtok_r(NULL, "|", &save)) {
        bool patch = !strncmp(part, "state=", 6), scale = !strncmp(part, "scale=", 6);
        if (!patch && !scale) {
            if (!strncmp(part, "glide=", 6) || !strncmp(part, "ticks=", 6)) audit_glide(part, &stats);
            else if (!strncmp(part, "drag=", 5)) audit_drag(part, &stats);
            else audit_walk(part, &stats);
            continue;
        }
        if (patch) state = part + 6;
        else lumilang_set_scale(strtof(part + 6, NULL));   /* a scale takes the full rebuild, the scroll kept */
        lumilang_report_t report = { 0 };
        if (render_file(options->doc_path, state, &report) != ESP_OK) bench_die(3, "--carry-audit: the document was refused for", part);
        pump_clock_ms(esp_timer_get_time() / 1000 + 2 * FRAME_MS_BENCH);
        int32_t off = lumilang_tree_carry_audit_debug();
        stats.patches++;
        stats.patch_off += off != 0;
    }
    printf("@@CARRY {\"steps\":%u,\"off_steps\":%u,\"off_boxes\":%u,\"patches\":%u,\"patch_off\":%u,\"moved\":%u,\"glides\":%u,\"drags\":%u}\n",
           stats.steps, stats.off_steps, stats.off_boxes, stats.patches, stats.patch_off, stats.moved, stats.glides, stats.drags);
    fflush(stdout);
}

static void bench_setup(const render_opts_t *o)
{
    s_flushed_px = 0;
    s_flushes = 0;
    if (o->redraw) lv_display_set_flush_cb(s_disp, flush_counted);
    lumilang_keys_debug_verify(o->keys);
    if (o->sweep) bench_sweep(o);
    if (o->gesture) bench_gesture(o);
    if (o->scene_counts)
        printf("@@S3 {\"settles\":%u,\"moving_fills\":%u}\n", (unsigned) lumilang_s3_settles, (unsigned) lumilang_s3_moving_fills);
    uint32_t skipped, missed;
    lumilang_keys_debug_counts(&skipped, &missed);
    if (o->keys) printf("@@KEYS {\"skipped\":%u,\"missed\":%u}\n", (unsigned) skipped, (unsigned) missed);
}

static void bench_report(const render_opts_t *o)
{
    if (o->scene_counts)
        printf("@@S3PLACES %u\n@@S3STALE %u\n", (unsigned) lumilang_scene_placed_again, (unsigned) lumilang_scene_placed_stale);
    if (!o->redraw) return;
    if (!MEASURED()) return;
    printf("@@REDRAW {\"px\":%llu,\"flushes\":%u}\n",
           (unsigned long long) s_flushed_px, (unsigned) s_flushes);
}
#else
#define bench_arg(argc, argv, i, o) 0
#define bench_setup(o)  ((void) (o))
#define bench_audit(o)  ((void) (o))
#define bench_report(o) ((void) (o))
#endif

static int parse_args(int argc, char **argv, render_opts_t *o)
{
    for (int i = 1; i < argc; i++) {
        if (parse_geom_arg(argc, argv, &i, o))    continue;
        if (parse_display_arg(argc, argv, &i, o)) continue;
        if (parse_run_arg(argc, argv, &i, o))     continue;
        if (parse_doc_arg(argc, argv, &i, o))     continue;
        if (parse_theme_arg(argc, argv, &i, o))   continue;
        if (parse_anim_arg(argc, argv, &i, o))    continue;
        if (parse_list_arg(argc, argv, &i, o))    continue;
        if (parse_cache_arg(argc, argv, &i))      continue;
        if (parse_inval_arg(argc, argv, &i, o))   continue;
        if (parse_touch_arg(argc, argv, &i, o))   continue;
        if (bench_arg(argc, argv, &i, o))         continue;
        usage();
        return 2;
    }
    return 0;
}

/* The `--bracket-ms` measurement shortcut: render once, bracket one
 * retarget plus its frames, report, and this geometry is done - the
 * ordinary scroll/again/tick/dump work below is not reached at all,
 * which is `tick_bracket()`'s point (only the retarget is measured, not
 * a screenshot of it). */
static void run_bracket(const render_opts_t *o)
{
    tick_bracket(o->again_state, o->bracket_ms);
    printf("@@BRACKET {\"ms\":%d}\n", o->bracket_ms);
}

/* The document this instance shows is not re-read, as a board patches after one parse. @req WEB-10 */
static esp_err_t open_doc(const render_opts_t *o, const char *state, lumilang_report_t *rep)
{
    if (s_resumed && o->same_doc) {
        esp_err_t err = lumilang_patch(state, rep);
        if (err != ESP_ERR_INVALID_STATE) return err;
    }
    return render_file(o->doc_path, state, rep);
}

/* The first render of this geometry: either a document directly
 * (`--doc`), or the plugin/set path (`hp_boot()`/`hp_open()`/ticks/
 * emits). Returns the node count a `--doc` render put up (for
 * `do_again()`'s `restored` check below), or -1 for the plugin path,
 * which does not carry that question. Exits the process directly on any
 * error, matching what main() always did for these two branches. */
static int open_screen(render_opts_t *o)
{
    if (o->doc_path) {
        lumilang_report_t rep = { 0 };
        heap_mark();
        const char *state = o->patch || o->again_patch ? tree_state(o->state, o->patch) : o->state;
        esp_err_t err = open_doc(o, state, &rep);
        if (err != ESP_OK && s_resumed) {   /* the live tree stays up, as on a board */
            printf("@@LUMILANG {\"ok\":false,\"err\":\"%s\"}\n", esp_err_to_name(err));
            return -1;
        }
        if (err != ESP_OK) {
            fprintf(stderr, "lumilang_load: %s\n", esp_err_to_name(err));
            exit(3);
        }
        char id[sizeof s_doc_name * 6];
        lumilang_json_escape(id, sizeof id, s_doc_name);
        printf("@@LUMILANG {\"ok\":true,\"id\":\"%s\",\"nodes\":%d,\"classes\":\"%s\","
               "\"unknown_types\":%d,\"ignored_props\":%d,\"layers\":%d,"
               "\"truncated\":%d,\"motion_declared\":%d,\"image_placeholders\":%d,"
               "\"piece\":%d",
               id, rep.nodes, rep.classes, rep.unknown_types, rep.ignored_props,
               rep.layers, rep.truncated, rep.motion_declared, rep.image_placeholders, DOC_PIECE);
        heap_print();
        printf("}\n");
        mem_at("open");
        expr_compiles_at(o->expr_ref, "open");
        return rep.nodes;
    }
    hp_boot();
    const plug_entry_t *app = o->app_id ? hp_open(o->app_id) : hp_home();
    if (!app) {
        fprintf(stderr, "no app %s in this set\n", o->app_id ? o->app_id : "(home)");
        exit(3);
    }
    for (int i = 0; i < o->ticks; i++) hp_tick();
    for (int i = 0; i < o->n_emits; i++) { hp_emit(o->emits[i]); hp_tick(); }
    if (o->state) plug_refresh(o->state);
    mem_at("open");
    expr_compiles_at(o->expr_ref, "open");
    return -1;
}

/* `--scroll ID=PX`, one scroller at a time, held to its content: a document scrolled to where a test wants it before
 * the second render below checks it stayed put. */
static void do_scrolls(const render_opts_t *o)
{
    for (int i = 0; i < o->n_scrolls; i++) {
        char id[64];
        int px = 0;
        const char *eq = strchr(o->scrolls[i], '=');
        if (!eq || (size_t) (eq - o->scrolls[i]) >= sizeof(id)) {
            fprintf(stderr, "not an ID=PX: %s\n", o->scrolls[i]);
            exit(2);
        }
        snprintf(id, sizeof(id), "%.*s", (int) (eq - o->scrolls[i]), o->scrolls[i]);
        px = atoi(eq + 1);
        /* @lv-obj-del RH1 do_scrolls.arm: lv_obj_get_scroll_dir lv_obj_scroll_to_x lv_obj_scroll_to_y -> lumilang_tree_scroll_debug */
        void *scroller = lumilang_tree_scroller_debug(id, strlen(id));
        if (!scroller) { fprintf(stderr, "no scroller with id %s\n", id); exit(3); }
        lumilang_tree_scroll_debug(scroller, DEV(px), NULL);
    }
}

/* The second retarget, `--again2-state`, applied mid-flight into the
 * first's own 1000ms sweep rather than at the same instant - see the
 * @req UI-28 comment on the CLI flags themselves for why that is the
 * shape this needs. */
static void do_again2(const render_opts_t *o, const char *doc_path)
{
    pump_clock_ms(esp_timer_get_time() / 1000
                  + (o->again2_ms >= 0 ? o->again2_ms : 0));
    lumilang_report_t report = { 0 };
    esp_err_t result = render_file(o->again2_doc ? o->again2_doc : doc_path, o->again2_state, &report);
    if (result != ESP_OK) {
        fprintf(stderr, "lumilang_load (again2): %s\n", esp_err_to_name(result));
        exit(3);
    }
    printf("@@AGAIN2 {\"ms\":%d}\n", o->again2_ms);
    if (o->anim_count) {
        printf("@@ANIM {\"after\":\"again2\",\"running\":%u}\n",
               (unsigned) lv_anim_count_running());
    }
}

/* Render the same document a second time, the way a plugin republishing
 * on a timer does. `rebuilt` is the question the Sonos work asked: a
 * rebuild between a press and its release loses the tap, so a refresh
 * that changed nothing had better not be one. The screen object's
 * identity is the honest test - a rebuild replaces it, a skip does not -
 * and the tree dumped afterwards shows whether a list that was scrolled
 * stayed where the person left it. Called only when `o->again &&
 * o->doc_path`, which main() still checks - the condition is not
 * repeated here. */
static void do_again(const render_opts_t *o, int first_nodes)
{
    int before = lumilang_builds_debug();
    /* `--again-doc` is a *different* document for the second render, and
     * it exists for one question: what is left on the glass when the
     * second one is refused. A refusal has to leave the first document
     * up - its widgets and the layers it declared - and nothing at tier 2
     * could ask that before, because the second render was always the
     * same document as the first and a document that opened would open
     * again. So a refusal here is a result and not an error: it is
     * reported and the tree is dumped, which is what the answer is read
     * out of. @req CAP-1 @req DEV-9 */
    const char *second = o->again_doc ? o->again_doc : o->doc_path;
    lumilang_report_t rep = { 0 };
    const char *state = o->again_patch ? tree_state(NULL, o->again_patch)
                      : o->again_state ? o->again_state : o->state;
    esp_err_t err = render_file(second, state, &rep);
    if (err != ESP_OK) {
        fprintf(stderr, "lumilang_load (again): %s\n", esp_err_to_name(err));
        if (!o->again_doc) exit(3);
        /* `rebuilt` is not DEV-9's answer: lumilang_load() drops a screen it
         * can put back before building the replacement, so a refusal
         * builds the *first* document again. `restored` is that document
         * being what the renderer reports on the glass; the tree dump
         * that follows is the proof. */
        const lumilang_report_t *now = lumilang_last_report();
        printf("@@AGAIN {\"rebuilt\":%s,\"refused\":\"%s\","
               "\"restored\":%s,\"nodes_now\":%d}\n",
               lumilang_builds_debug() == before ? "false" : "true",
               esp_err_to_name(err),
               now && now->nodes == first_nodes ? "true" : "false",
               now ? now->nodes : -1);
        mem_at("refused");
        expr_compiles_at(o->expr_ref, "refused");
        return;
    }
    printf("@@AGAIN {\"rebuilt\":%s,\"state_changed\":%s}\n",
           lumilang_builds_debug() == before ? "false" : "true",
           o->again_state || o->again_patch ? "true" : "false");
    mem_at("again");
    expr_compiles_at(o->expr_ref, "again");
    if (o->anim_count) {
        printf("@@ANIM {\"after\":\"again\",\"running\":%u}\n",
               (unsigned) lv_anim_count_running());
    }
    if (o->again2_state) do_again2(o, second);
}

/* Advance to `--tick`, draw, and dump the result - the same three steps
 * for every geometry, regardless of which of the two `open_screen()`
 * paths put the screen up. */
/* --picture SLOT=FILE: each frame a link's image node wants, from a file the host wrote, put through its slot as
 * lumilang_remote.c's fetch does (PLG-95). One @@PICTURE line each: whether the engine took it. `SLOT=` with no file
 * says the link answered "unchanged". @req WEB-133 */
static void pictures_put(const render_opts_t *o)
{
    for (int i = 0; i < o->n_pictures; i++) {
        unsigned slot = 0;
        int at = 0;
        bool shown = false;
        if (sscanf(o->pictures[i], "%u=%n", &slot, &at) == 1 && at > 0 && !o->pictures[i][at]) {   /* no file: a 304 */
            lumilang_image_unchanged(slot);
            continue;
        }
        if (at > 0) {
            FILE *file = fopen(o->pictures[i] + at, "rb");
            long size = file && !fseek(file, 0, SEEK_END) ? ftell(file) : -1;
            void *image = size > 0 && !fseek(file, 0, SEEK_SET) ? lumilang_image_begin((size_t) size) : NULL;
            if (image && fread(image, 1, (size_t) size, file) == (size_t) size) shown = lumilang_image_put(slot, image, (size_t) size);
            else if (image) lumilang_image_abandon(image);
            if (file) fclose(file);
        }
        printf("@@PICTURE {\"slot\":%u,\"ok\":%s}\n", slot, shown ? "true" : "false");
    }
}

/* The link slots on the glass, one @@IMAGE line each: what a host fetches and the box it is drawn in. The nodes of a
 * layer that is not built have none. */
static void pictures_want(void)
{
    lumilang_image_want_t want;
    for (size_t i = 0; lumilang_image_want(i, &want); i++) {
        char src[1024];
        lumilang_json_escape(src, sizeof src, want.src);
        printf("@@IMAGE {\"slot\":%u,\"src\":\"%s\",\"w\":%u,\"h\":%u,\"full\":%s}\n", (unsigned) want.slot, src,
               (unsigned) want.w, (unsigned) want.h, want.full ? "true" : "false");
    }
}

static void draw_and_dump(const render_opts_t *o, int w, int h)
{
    /* An animation stepped once by 1000ms and one stepped sixty times by
     * 16ms end at the same value, but only the second passes through the
     * frames a device would draw, and a path callback that clamps per
     * step would differ. The plugin path has already moved the clock by
     * hp_tick(); the tick is absolute, so a document is not asked to
     * travel backwards. */
    pump_clock_ms(s_tick_base_ms + o->tick_ms);
    printf("@@TICK {\"ms\":%d,\"seed\":%u}\n", o->tick_ms, o->seed);
    /* Resumed on the board's loop, the last refresh is the picture: one more draw is no board frame. */
    if (!(s_board_loop && s_resumed)) lumilang_refresh_now();
    mem_at("drawn");
    bench_report(o);
    if (o->flow_state_id) {
        /* @lv-obj-del FS1 draw_and_dump.arm: lv_obj_get_child_count lv_obj_get_child -> lumilang_line_debug_state */
        uint32_t phase_ms = 0, loop_ms = 0;
        bool ok = lumilang_line_debug_state(o->flow_state_id, &phase_ms, &loop_ms);
        printf("@@FLOW {\"id\":\"%s\",\"ok\":%s,\"phase_ms\":%u,\"loop_ms\":%u}\n",
               o->flow_state_id, ok ? "true" : "false", phase_ms, loop_ms);
    }

    if (o->want_tree) {
        lumilang_dump_tree();
        route_line();
    } else {
        lumilang_dump_panel();
    }
    if (o->png_prefix) {
        char path[512];
        snprintf(path, sizeof(path), "%s-%dx%d.png", o->png_prefix, w, h);
        if (!png_write_rgb(path, s_rgb, w, h)) {
            fprintf(stderr, "could not write %s\n", path);
            exit(4);
        }
        printf("@@PNG {\"path\":\"%s\",\"w\":%d,\"h\":%d}\n", path, w, h);
    }
    /* @req UI-30 - a numeric regression check (test_needle_anim.py) needs
     * the exact pixels a mid-sweep frame drew, not a human looking at a
     * PNG: `--raw` dumps the same s_rgb buffer png_write_rgb() encodes,
     * uninterpreted (w*h*3 bytes, top row first, RGB888) - a plain `open(...,
     * "rb").read()` in Python reads it back with no image-format decoder
     * (PNG or otherwise) needed on either end, the same reasoning
     * CLAUDE.md's tools note gives for not adding a dependency this
     * environment does not already carry (verified: no PIL/Pillow in a
     * tinylab's python3). */
    if (o->raw_prefix) {
        char path[512];
        snprintf(path, sizeof(path), "%s-%dx%d.rgb", o->raw_prefix, w, h);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(s_rgb, 1, (size_t) w * h * 3, f) != (size_t) w * h * 3) {
            fprintf(stderr, "could not write %s\n", path);
            exit(4);
        }
        fclose(f);
        printf("@@RAW {\"path\":\"%s\",\"w\":%d,\"h\":%d}\n", path, w, h);
    }
    fflush(stdout);
}

/* LVGL, the tick source and the render hook: once, and the only state this
 * file keeps between renders that a fresh process would not have. @req WEB-7 */
static int s_engine_up;

/* The theme a panel derives at boot, before its first page: no measured phase pays it (ph_ for wasmmeter's scope). */
static __attribute__((noinline)) void ph_theme(void)
{
#ifdef __WASMSIM__
    cmp_heap_t before, after;
    (void) getenv("");   /* libc copies the environment into the heap here, so it is not counted as the theme's */
    cmp_heap_read(&before);
#endif
    (void) lumilang_theme_cfg();
#ifdef __WASMSIM__
    cmp_heap_read(&after);
    s_theme_heap = after.live > before.live ? after.live - before.live : 0;
#endif
}

static void engine_init(void)
{
    if (s_engine_up) return;
    s_engine_up = 1;
    ph_theme();
    if (!lv_is_initialized()) lv_init();   /* a context after the first finds LVGL up (lumilang_ctx_select) */
#if PANEL_PYTHON
    lumilang_python_up();   /* @req PLG-103: the virtual panel's bundle runs a document's script */
#endif
    lv_tick_set_cb(tick_cb);
    hp_render_hook = draw;
    plug_set_doc_ops(&plug_doc_luminode_ops);
    hp_patch_hook = draw_patch;
    /* @req WEB-10 - one pointer clock for the process's life, as s_engine_up:
     * a real board has one touch controller, not one per boot. */
    lumilang_pointer_start(touch_read);
}

/* Back to what a process holds before its first frame. LVGL schedules its
 * timers and its animations against absolute tick values, so an instance that
 * has already drawn carries timestamps a fresh one does not, and a frame drawn
 * against them is a different frame. The order is the point: the display and
 * the animations go first, so the rewind is absorbed by a lv_timer_handler()
 * that has nothing left to drive with it. @req WEB-7 */
static void engine_reset(void)
{
    lv_anim_delete_all();
    display_close();   /* @req WEB-10: touch_read() reads nothing until display_open() makes the next */
    host_clock_set_us(0);
    lv_timer_handler();
}

/* The display this frame draws on, and the clock `--tick` is measured from.
 *
 * `--resume` is the other kind of frame: the tree stays up and the clock goes
 * on, so lumilang_load() patches what moved and `motion`'s `state` role has a
 * value to ease FROM. A frame drawn from cold has no previous state, which is
 * not a degraded transition but no transition at all. Only a resident instance
 * can offer this, and only while the geometry holds. */
static void open_stage(render_opts_t *o, int w, int h)
{
    s_resumed = s_resident && o->resume && s_disp && w == s_w && h == s_h;
    if (s_resumed) {
        list_follow(false);
        s_tick_base_ms = esp_timer_get_time() / 1000;
        return;
    }
    if (s_resident) engine_reset();
    display_open(w, h, o->dpi);
    list_follow(true);
    lumilang_set_seed(o->seed);
    mem_at("boot");
    host_clock_set_us(0);
    s_tick_base_ms = 0;
}

/* `--phases N`: parse, build, first draw, one patch and N 33 ms frames, each timed and a noinline
 * symbol for callgrind; the flush is a no-op, a board's being DMA (rendercost). @req MEA-3 */
static uint32_t s_ph_flushes;
static uint64_t s_ph_px;
static volatile int s_ph_tag;

static uint64_t s_ph_fnv = 14695981039346656037ULL;

#include "host_inval.inc"

static void flush_none(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    s_ph_flushes++;
    s_ph_px += (uint64_t) lv_area_get_size(area);
    inv_band(area);
    if (s_ph_hash || s_inv) flush_cb(disp, area, px);   /* --phases-hash and --inval read the panel */
    else lv_display_flush_ready(disp);
}

static void ph_fold(void)
{
    if (!s_ph_hash) return;
    for (size_t i = 0, n = (size_t) s_w * s_h * 3; i < n; i++) s_ph_fnv = (s_ph_fnv ^ s_rgb[i]) * 1099511628211ULL;
}

static int64_t ph_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t) t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void ph_mem(const char *tag, int64_t ns)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    printf(",\"%s\":{\"ns\":%lld,\"pool_used\":%u,\"pool_max\":%u", tag, (long long) ns,
           (unsigned) (m.total_size - m.free_size), (unsigned) m.max_used);
#ifdef __WASMSIM__
    cmp_heap_t h;
    cmp_heap_read(&h);
    size_t base = s_heap_at_mark.live;
    printf(",\"heap_live\":%zu,\"heap_peak\":%zu", (h.live > base ? h.live - base : 0) + s_theme_heap,
           (h.peak > base ? h.peak - base : 0) + s_theme_heap);
#endif
    printf("}");
}

static __attribute__((noinline)) void ph_draw(void)
{
    lumilang_refresh_now();
}

/* A state as text, or with `patch` a board's patch message: read in pieces, merged into the state held and handed over
 * as a tree, as lumilang-remote does. */
static __attribute__((noinline)) void ph_patch(const char *state, const char *patch, lumilang_report_t *rep)
{
    lumilang_patch(patch ? tree_state(NULL, patch) : state, rep);
}

static int64_t s_ph_ms;
#if LUMILANG_PIXEL_METER
static lumilang_pixel_meter_draw_t s_patch_draw_pixels;   /* the pixel meter's draw of the patch's first redraw (MEA-8) */
static bool s_patch_draw_seen;
#endif

/* One board-loop pass 33 ms on; its time, negative when it drew nothing. */
static int64_t ph_frame(void)
{
    uint32_t was = s_ph_flushes;
    s_ph_ms += 33;
    host_clock_set_us(s_ph_ms * 1000);
    int64_t t0 = ph_ns();
    lv_timer_handler();
    int64_t ns = ph_ns() - t0;
#if LUMILANG_PIXEL_METER
    if (s_ph_tag == 2 && !s_patch_draw_seen && s_ph_flushes != was) {   /* the first settle frame that drew: the patch's redraw */
        s_patch_draw_pixels = lumilang_pixel_meter()->last;
        s_patch_draw_seen = true;
    }
#endif
    inv_frame(s_ph_tag, s_ph_flushes - was);
    ph_fold();
    return s_ph_flushes != was ? ns : -ns - 1;
}

enum { PH_MAX = 600 };

static int ph_cmp(const void *a, const void *b)
{
    int64_t x = *(const int64_t *) a, y = *(const int64_t *) b;
    return (x > y) - (x < y);
}

/* `n` frames: how many drew, and the median, max and sum of all of them. */
static void ph_frames_print(const char *tag, const int64_t *t, int n, uint64_t px)
{
    int64_t all[PH_MAX], drawn[PH_MAX], sum = 0, max = 0;
    int drew = 0;
    for (int i = 0; i < n; i++) {
        int64_t ns = t[i] >= 0 ? t[i] : -t[i] - 1;
        if (t[i] >= 0) drawn[drew++] = ns;
        sum += ns;
        max = ns > max ? ns : max;
        all[i] = ns;
    }
    qsort(all, (size_t) n, sizeof all[0], ph_cmp);
    qsort(drawn, (size_t) drew, sizeof drawn[0], ph_cmp);
    printf(",\"%s\":{\"n\":%d,\"drew\":%d,\"px\":%llu,\"sum_ns\":%lld,\"med_ns\":%lld,"
           "\"drew_med_ns\":%lld,\"max_ns\":%lld}",
           tag, n, drew, (unsigned long long) px, (long long) sum, (long long) (n ? all[n / 2] : 0),
           (long long) (drew ? drawn[drew / 2] : 0), (long long) max);
}

static __attribute__((noinline)) void ph_intro(int64_t *t, int n)
{
    s_ph_tag = 1;   /* three bodies, or -Os folds them into one symbol */
    for (int i = 0; i < n; i++) t[i] = ph_frame();
}

static __attribute__((noinline)) void ph_settle(int64_t *t, int n)
{
    s_ph_tag = 2;
    for (int i = 0; i < n; i++) t[i] = ph_frame();
}

static __attribute__((noinline)) void ph_steady(int64_t *t, int n)
{
    s_ph_tag = 3;
    for (int i = 0; i < n; i++) t[i] = ph_frame();
}

/* The whole glass marked dirty and drawn again: what a draw costs once nothing is new to it. */
static __attribute__((noinline)) void ph_redraw(void)
{
    lv_area_t glass = { 0, 0, lv_display_get_horizontal_resolution(s_disp) - 1, lv_display_get_vertical_resolution(s_disp) - 1 };
    lv_result_t lv_inv_area(lv_display_t *display, const lv_area_t *area);   /* lv_refr_private.h, included further down */
    lv_inv_area(s_disp, &glass);
    lumilang_refresh_now();
}

/* The first scroller put `to` px along and the frame after it, twice: there and one step on. False with no scroller that moves. */
static __attribute__((noinline)) bool ph_scroll(void *scroller)
{
    int32_t end = lumilang_tree_scroll_debug(scroller, 0, NULL);
    if (end <= 0) return false;
    for (int step = 1; step <= 2; step++) {
        lumilang_tree_scroll_debug(scroller, LV_MIN(end, 12 * step), NULL);
        ph_frame();
    }
    return true;
}

/* The two phases after the steady frames: the full redraw, then the scroll, each with the pixels it flushed. */
static void ph_again_whole(void)
{
    uint64_t px = s_ph_px;
    ph_redraw();
    printf(",\"redraw_px\":%llu", (unsigned long long) (s_ph_px - px));
    px = s_ph_px;
    void *scroller = lumilang_tree_first_scroller_debug();
    bool scrolled = scroller && ph_scroll(scroller);
    printf(",\"scrolled\":%s,\"scroll_px\":%llu", scrolled ? "true" : "false", (unsigned long long) (s_ph_px - px));
}

/* --again-state / --again-patch: the patch timed, then its settle frames (and --again2-state within them). */
static void ph_again(const render_opts_t *o, int64_t *t, lumilang_report_t *rep)
{
    int was = lumilang_builds_debug();
    if (o->again_patch && !s_tree_state) s_tree_state = read_pieces(o->state ? o->state : "{}");   /* the state held */
    int64_t t0 = ph_ns();
    ph_patch(o->again_state, o->again_patch, rep);
    int64_t t1 = ph_ns();
    ph_mem("patch", t1 - t0);
    printf(",\"patch_rebuilt\":%s", lumilang_builds_debug() == was ? "false" : "true");
    uint64_t px = s_ph_px;
    int k = o->again2_state && o->again2_ms >= 0 ? LV_MIN(o->again2_ms / 33, 30) : 30;
    ph_settle(t, k);
    if (k < 30) {   /* --again2-state: a second patch after again2_ms of the settle frames */
        ph_patch(o->again2_state, NULL, rep);
        ph_settle(t + k, 30 - k);
    }
    ph_frames_print("settle", t, 30, s_ph_px - px);
}

/* --then-state, each once the one before has settled: the patch timed, the heap after it, its settle frames. */
static void ph_then(const render_opts_t *o, int64_t *t, lumilang_report_t *rep)
{
    for (int step = 0; step < o->then_count; step++) {
        char tag[24];
        snprintf(tag, sizeof tag, "then%d", step + 1);
        int64_t t0 = ph_ns();
        ph_patch(o->then_states[step], NULL, rep);
        ph_mem(tag, ph_ns() - t0);
        uint64_t px = s_ph_px;
        ph_settle(t, 30);
        snprintf(tag, sizeof tag, "then%d_settle", step + 1);
        ph_frames_print(tag, t, 30, s_ph_px - px);
    }
}

/* Under --phases-hash: the fold of every frame, and with --png the last steady frame as the panel holds it; nonzero when the file cannot be written. */
static int finish_hash(const char *prefix)
{
    if (!s_ph_hash) return 0;
    printf(",\"hash\":\"%016llx\"", (unsigned long long) s_ph_fnv);
    if (!prefix) return 0;
    char path[512];
    snprintf(path, sizeof(path), "%s-%dx%d.png", prefix, s_w, s_h);
    if (png_write_rgb(path, s_rgb, s_w, s_h)) return 0;
    fprintf(stderr, "could not write %s\n", path);
    return 1;
}

static int run_phases(const render_opts_t *o)
{
    static int64_t t[PH_MAX];
    int n = o->phases < PH_MAX ? o->phases : PH_MAX;
    lumilang_report_t rep = { 0 };
    lv_display_set_flush_cb(s_disp, flush_none);
#if LUMILANG_PIXEL_METER
    s_patch_draw_seen = false;
#endif
    inv_open();
    heap_mark();
    lumilang_keys_debug_verify(o->keys);   /* --keys-verify: what each patch passed over, read anyway and counted */
    int64_t t0 = ph_ns();
    plug_doc_err_t why;
    plug_doc_t *doc = ph_parse(o->doc_path, &why);
    int64_t t1 = ph_ns();
    if (!doc) { fprintf(stderr, "--phases: document refused (%s)\n", why.why); return 3; }
    printf("@@PHASES {\"ok\":true,\"theme\":\"boot\"");
    ph_mem("parse", t1 - t0);
    t0 = ph_ns();
    esp_err_t err = ph_build(doc, o->state, &rep);
    t1 = ph_ns();
    if (err != ESP_OK) { printf(",\"err\":\"%s\"}\n", esp_err_to_name(err)); return 3; }
    ph_mem("build", t1 - t0);
    t0 = ph_ns();
    ph_draw();
    t1 = ph_ns();
    ph_mem("draw", t1 - t0);
    inv_frame(0, 1);
    /* @lv-obj-del RH3 ph_objs: lv_obj_get_child_count lv_obj_get_child -> lumilang_tree_records_debug */
    printf(",\"nodes\":%d,\"records\":%u,\"draw_px\":%llu", rep.nodes, (unsigned) lumilang_tree_records_debug(),
           (unsigned long long) s_ph_px);
    uint64_t px0 = s_ph_px;
    ph_intro(t, 30);
    ph_frames_print("intro", t, 30, s_ph_px - px0);
    if (o->inval_script) {
        int rc = inv_script(o->inval_script);
        printf("}\n");
        return rc;
    }
    if (o->again_state || o->again_patch) ph_again(o, t, &rep);
    ph_then(o, t, &rep);
    uint64_t px = s_ph_px;
    uint32_t drawn = lumilang_shapes_drawn;
    ph_steady(t, n);
    ph_frames_print("steady", t, n, s_ph_px - px);
    /* the caches: since boot, and held now */
    printf(",\"steady_shapes\":%u,\"cache_fills\":%u,\"cache_blits\":%u,\"cache_bytes\":%zu", (unsigned) (lumilang_shapes_drawn - drawn),
           (unsigned) lumilang_cache_fills, (unsigned) lumilang_cache_blits, lumilang_cache_debug_bytes());
    lumilang_cache_policy_t policy;
    lumilang_scaled_stats_t scaled;
    lumilang_get_cache_policy(&policy);
    lumilang_scaled_stats(&scaled);
    printf(",\"scaled\":{\"enabled\":%s,\"budget\":%u,\"bytes\":%u,\"hits\":%u,\"misses\":%u,\"dropped\":%u,\"refused\":%u,"
           "\"unsteady\":%u,\"oversized\":%u}",
           policy.enabled ? "true" : "false", (unsigned) policy.budget_bytes, (unsigned) scaled.bytes, (unsigned) scaled.hits,
           (unsigned) scaled.misses, (unsigned) scaled.dropped, (unsigned) scaled.refused, (unsigned) scaled.unsteady,
           (unsigned) scaled.oversized);   /* @req UI-94 */
    ph_again_whole();   /* after the counts above: a full redraw and a scroll would add to the shapes and fills the steady frames are judged by */
    ph_mem("end", 0);
    inv_stale();
    uint32_t skipped, missed;
    lumilang_keys_debug_counts(&skipped, &missed);
    if (o->keys) printf(",\"keys\":{\"skipped\":%u,\"missed\":%u}", (unsigned) skipped, (unsigned) missed);
#if LUMILANG_PIXEL_METER   /* the pixel meter: the draw, a patch's first redraw and the rest (lumilang_debug.h, MEA-8) */
    static char px_json[4096];
    if (lumilang_pixel_meter_json(lumilang_pixel_meter(), px_json, sizeof px_json)) printf(",\"pixel_meter\":%s", px_json);
    if (s_patch_draw_seen && lumilang_pixel_meter_draw_json(&s_patch_draw_pixels, lumilang_pixel_meter()->screen_px, 1, px_json, sizeof px_json))
        printf(",\"pixel_meter_patch\":%s", px_json);
#endif
    if (finish_hash(o->png_prefix)) return 4;
    printf("}\n");
    fflush(stdout);
    return 0;
}

/* One geometry, from the boot of its display to the frame it writes.
 * `*done` says --bracket-ms has answered and nothing further is rendered. */
/* UI-89: the host's globals before the first frame; a resumed frame of the same document applies
 * them to the live tree, as a panel's host does on its next pass. */
static bool feed_globals(const render_opts_t *o)
{
    if (!o->globals) return true;
    if (lumilang_values_set_json(o->globals) < 0) {
        fprintf(stderr, "--globals is not a JSON object: %s\n", o->globals);
        return false;
    }
    if (s_resumed && o->same_doc) lumilang_values_apply();
    return true;
}

/* UI-89: a fed key the built view does not declare would not change the picture; a plugin's view declares once built. */
static bool globals_declared(const render_opts_t *options)
{
    if (!options->globals_declared) return true;
    char *keys = strdup(options->globals_declared), *rest = NULL;
    bool all = keys != NULL;
    for (char *key = strtok_r(keys, ",", &rest); key; key = strtok_r(NULL, ",", &rest)) {
        if (lumilang_value_wanted(key)) continue;
        fprintf(stderr, "--globals: the view does not declare '%s' in `globals`, so it would not change the picture\n", key);
        all = false;
    }
    free(keys);
    return all;
}

static bool open_with_globals(render_opts_t *options, int *first_nodes)
{
    if (!feed_globals(options)) return false;
    *first_nodes = open_screen(options);
    return globals_declared(options);
}

/* UI-89: globals set and applied after the frame, as a panel's host does, and what that cost. */
static void again_globals(const char *json)
{
    int was = lumilang_builds_debug();
    int took = lumilang_values_set_json(json);
    int how = took < 0 ? -1 : lumilang_values_apply();
    lv_timer_handler();   /* a rebuild it queued runs here, as on the panel's next pass */
    printf("@@GLOBALS {\"took\":%d,\"apply\":%d,\"rebuilt\":%s}\n", took, how,
           lumilang_builds_debug() == was ? "false" : "true");
}

/* What the frame is drawn after: a second document, globals or theme, applied as a live panel would. */
static void after_first(render_opts_t *o, int first_nodes)
{
    if (o->again && o->doc_path) do_again(o, first_nodes);
    if (o->again_globals) again_globals(o->again_globals);
    if (o->again_theme) apply_theme(o->again_theme, "after");
}

#if LUMILANG_FRAMEBENCH
/* The document opened and drawn once, then the module's warm and measured frames of the patch; the flush is the harness's own (the dump's conversion). */
static int run_frame(render_opts_t *options)
{
    int first_nodes = 0;
    if (!open_with_globals(options, &first_nodes)) return 2;
    lumilang_refresh_now();
    return framebench_run_host(s_frame_patch, s_frame_back, s_frame_repeat, s_frame_warm, s_frame_flush);
}

static int run_bench(render_opts_t *options)
{
    int first_nodes = 0;
    if (!open_with_globals(options, &first_nodes)) return 2;
    lumilang_refresh_now();
    return framebench_suite_host(s_bench_add, s_bench_adds, s_bench_sessions);
}
#endif

/* The one-purpose runs a geometry may be asked for instead of its picture; -1 when it was asked for none. */
static int run_alternate(render_opts_t *options)
{
    if (options->phases > 0 && options->doc_path) return run_phases(options);
#if LUMILANG_FRAMEBENCH
    if (s_frame_patch && options->doc_path) return run_frame(options);
    if (s_bench_adds && options->doc_path) return run_bench(options);
#endif
    return -1;
}

static int render_geometry(render_opts_t *o, const char *tok, int *done)
{
    int w = 0, h = 0;
    if (sscanf(tok, "%dx%d", &w, &h) != 2 || w < 32 || h < 32) {
        fprintf(stderr, "not a geometry: %s\n", tok);
        return 2;
    }
#if LUMILANG_DENSITY
    w *= s_density;
    h *= s_density;
#endif
    open_stage(o, w, h);
    int alternate = run_alternate(o);
    if (alternate >= 0) {
        *done = 1;
        return alternate;
    }

    /* LumiLang's build count, as do_again() reads it: lumilang_load() builds to
     * rebuild and leaves it alone to patch. A document whose bindings are
     * structural rebuilds on every frame however little changed, and then
     * nothing can ease. */
    int before = lumilang_builds_debug();
    if (o->theme) apply_theme(o->theme, "before");
    int first_nodes = 0;
    if (!open_with_globals(o, &first_nodes)) return 2;
    printf("@@FRAME {\"rebuilt\":%s}\n",
           lumilang_builds_debug() == before ? "false" : "true");
    if (o->doc_path && o->bracket_ms >= 0 && o->again_state) {
        run_bracket(o);
        *done = 1;
        return 0;
    }

    do_scrolls(o);
    bench_setup(o);

    /* @req WEB-10 - written before the tick advance below reads it: this is
     * the one live sample LVGL's indev sees for the whole call (a press or
     * release also queues its own point, touch_set()), exactly as one
     * `--touch` on the command line is one point in a stroke, not the
     * stroke. A caller with no `--touch` at all leaves the pointer wherever
     * the LAST resumed call put it, which is why a caller driving a real
     * gesture sends an explicit release rather than just stopping. */
    if (o->touch_have)
        touch_set(DEV(o->touch_x), DEV(o->touch_y), o->touch_down);   /* --touch is in document px */

    after_first(o, first_nodes);
    bench_audit(o);
    pictures_put(o);
    draw_and_dump(o, w, h);
    pictures_want();
    return 0;
}

/* Each geometry is a fresh boot of the same set: init() runs again,
 * the plugin starts from whatever state it starts from on a panel,
 * and the document is laid out for a display it has never seen.
 * Reusing one boot across sizes would let the second render inherit
 * the first's state and hide exactly the bug this is for. */
static int render_all(render_opts_t *o)
{
    char list[256];
    snprintf(list, sizeof(list), "%s", o->sizes);
    for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) {
        int done = 0;
        int rc = render_geometry(o, tok, &done);
        if (rc || done) return rc;
    }
    return 0;
}

/* A command line, whichever entry point brought it. */
static int render_cli(int argc, char **argv)
{
    render_opts_t o;
    opts_defaults(&o);
    int rc = parse_args(argc, argv, &o);
    if (rc) return rc;

    if (o.fb && (o.png_prefix || o.raw_prefix || LV_COLOR_DEPTH != 16)) {
        fprintf(stderr, "--fb is RGBA from RGB565; --png and --raw write RGB\n");
        return 2;
    }
    s_epd = o.color && !strncmp(o.color, "epd", 3);
    if (!epd_color_parse(o.color, &s_ink) || !fb_format_from(s_ink ? "rgb565" : o.color, &s_cf)) {
        fprintf(stderr, "--color is rgb565, rgb565-swapped, i1, l8, epd, epd-bwy or epd-bwr, not %s\n", o.color);
        return 2;
    }
    if (s_epd) lumilang_theme_for_paper(s_ink);   /* main.c's theme_for_glass() */
    s_partial = o.partial && s_cf != LV_COLOR_FORMAT_I1 && !s_epd;   /* the e-paper board draws FULL, one whole frame */
    s_board_loop = o.board_loop;
#if LUMILANG_FRAME_LIST
    s_listed = o.listed;
#endif
    s_fb = o.fb;
    s_icons = lumilang_icons_ram;
    s_icons.get = host_icon_get;
    engine_init();
    return render_all(&o);
}

int main(int argc, char **argv)
{
    return render_cli(argc, argv);
}

#ifdef __WASMSIM__
/* The resident entry point: one instance, a frame per call, rather than a
 * wasip1 command that ends in proc_exit and buys LVGL, the theme, the fonts
 * and the display again. Not a cheaper frame - the display opens, the clock
 * winds back and the tree is built as a boot builds it. The command line
 * arrives as a file because a host cannot rewrite argv. @req WEB-7 */
enum { RES_ARGC_MAX = 64 };

/* s_shape and s_nav point into it, and display_open() reads them, so the
 * line outlives the call that brought it and goes when the next one does. */
static char *s_res_line;

__attribute__((export_name("lumilang_frame")))
int lumilang_frame(void)
{
    /* parse_geom_arg() aliases these into whatever line supplied them, and
     * only reassigns them when --shape/--nav are present on THIS call. A
     * command line was always one process's own argv, alive for its whole
     * life; a resident call's line is freed on the next call, so a caller
     * that omits either flag here would otherwise read a stale pointer into
     * memory this same function just freed. */
    s_shape = "rect";
    s_nav = "gesture";
    s_icons_dir = NULL;
#if LUMILANG_DENSITY
    s_density = 1;   /* a call that omits --density is d=1, as a process is */
#endif
#if LUMILANG_EXACT_MOTION
    s_exact_motion = false;   /* a call that omits --exact-motion draws as a panel, as a process does */
#endif

    long n = 0;
    char *line = slurp_len("/cmd", &n);
    if (!line) { fprintf(stderr, "no /cmd\n"); return 3; }
    free(s_res_line);
    s_res_line = line;

    /* NUL-separated, and already NUL-terminated in place: a document or a
     * state edited in a textarea carries newlines, an argument never carries
     * a NUL. */
    char *argv[RES_ARGC_MAX];
    int argc = 0;
    argv[argc++] = (char *) "render";
    for (long i = 0; i < n; i++) {
        if (argc >= RES_ARGC_MAX) {
            fprintf(stderr, "lumilang_frame: /cmd has more than %d arguments\n",
                    RES_ARGC_MAX - 1);
            return 2;
        }
        argv[argc++] = line + i;
        while (i < n && line[i]) i++;
    }

    s_resident = 1;
    s_dirty = (lv_area_t) { 0, 0, -1, -1 };
    int resume = 0;
    for (int i = 1; i < argc; i++) resume |= !strcmp(argv[i], "--resume");
    ctx_frame(resume);
    int rc = render_cli(argc, argv);
    fflush(stdout);
    return rc;
}

/* The laid-out tree of the frame just drawn, as @@W lines. @req HA-1 */
__attribute__((export_name("lumilang_tree")))
int lumilang_tree(void)
{
    lumilang_dump_tree();
    fflush(stdout);
    return 0;
}

/* --fb's panel, w*h RGBA, valid until the next call; and {x, y, w, h} of
 * what the last lumilang_frame() drew into it, w 0 when nothing. @req HA-1 */
__attribute__((export_name("lumilang_fb")))
uint8_t *lumilang_fb(void)
{
    return s_rgb;
}

#if LUMILANG_PIXEL_METER
/* The pixel meter as JSON (lumilang_pixel_meter_json(): the keys lumilang_debug.h names), NUL-terminated, valid until the next
 * call; for a page or the MCP server to forward as it is. @req MEA-8 */
__attribute__((export_name("lumilang_pixel_meter_text")))
const char *lumilang_pixel_meter_text(void)
{
    static char json[4096];
    return lumilang_pixel_meter_json(lumilang_pixel_meter(), json, sizeof json) ? json : "{}";
}
#endif

__attribute__((export_name("lumilang_fb_dirty")))
int32_t *lumilang_fb_dirty(void)
{
    static int32_t r[4];
    int32_t w = s_dirty.x2 - s_dirty.x1 + 1;
    r[0] = s_dirty.x1;
    r[1] = s_dirty.y1;
    r[2] = w > 0 ? w : 0;
    r[3] = w > 0 ? s_dirty.y2 - s_dirty.y1 + 1 : 0;
    return r;
}
#endif

#ifdef __WASMSIM__
#include "lvgl_private.h"

/* @req WEB-23 - several live documents in one instance: a context owns its LVGL displays, timers, animations, pointer
 * and default theme; the host swaps LumiLang's and this file's statics with it (render.ctx.json). The pool, caches,
 * fonts, LumiLang's theme and the pixels are shared: a frame is drawn into g_fb and read before the next call.
 * g_* are the host's to leave alone. */
enum { CTX_MAX = 65536, POOL_STEP = 64 * 1024, POOL_LOW = 64 * 1024 };
typedef struct {
    bool used;
    lv_ll_t disp_ll;
    lv_display_t *disp_default;
    lv_timer_state_t timer_state;
    lv_anim_state_t anim_state;
} g_ctx_t;
static g_ctx_t *g_ctx;
static int g_ctx_cur, g_ctx_cap;
static uint8_t *g_fb, *g_band[2];
static size_t g_fb_cap, g_band_cap;
static bool g_by_areas;   /* the host copies lumilang_fb_areas(), so what lies between them may be another context's */
static int32_t *g_area;
static int g_areas, g_area_cap;

/* What was flushed since lumilang_frame() began, {x, y, w, h} each; the bands of one area are one. @req WEB-23 */
static void ctx_flushed(const lv_area_t *area, int32_t x2)
{
    if (!g_by_areas) return;
    int32_t w = x2 - area->x1 + 1, h = area->y2 - area->y1 + 1;
    int32_t *last = g_areas ? &g_area[4 * (g_areas - 1)] : NULL;
    if (last && last[0] == area->x1 && last[2] == w && last[1] + last[3] == area->y1) {
        last[3] += h;
        return;
    }
    if (g_areas == g_area_cap) {
        int cap = g_area_cap ? 2 * g_area_cap : 32;
        int32_t *n = realloc(g_area, (size_t) cap * 4 * sizeof(*n));
        if (!n) abort();   /* an area the host never hears of is a wrong picture */
        g_area = n;
        g_area_cap = cap;
    }
    int32_t *a = &g_area[4 * g_areas++];
    a[0] = area->x1; a[1] = area->y1; a[2] = w; a[3] = h;
}

/* The areas the last frame drew; how many is lumilang_fb_area_count(). The first call, before any frame, turns them on:
 * from then on only they hold the frame, not lumilang_fb_dirty()'s rectangle around them. */
__attribute__((export_name("lumilang_fb_areas")))
int32_t *lumilang_fb_areas(void)
{
    g_by_areas = true;
    return g_area;
}

__attribute__((export_name("lumilang_fb_area_count")))
int lumilang_fb_area_count(void)
{
    return g_areas;
}

static int g_grow(uint8_t **p, size_t *cap, size_t need)
{
    if (need <= *cap) return 1;
    uint8_t *n = malloc(need);
    if (!n) return 0;
    free(*p);
    *p = n;
    *cap = need;
    return 1;
}

/* Contexts share one framebuffer and one pair of bands; each display is pointed at them before it draws. */
static int ctx_surfaces(size_t fb_bytes, size_t band_bytes)
{
    if (!g_ctx) return 0;
    if (!band_bytes) band_bytes = fb_band_bytes(s_cf, s_w, band_lines(s_h));
    size_t band_cap = g_band_cap;
    if (!g_grow(&g_fb, &g_fb_cap, fb_bytes) || !g_grow(&g_band[0], &band_cap, band_bytes)
        || !g_grow(&g_band[1], &g_band_cap, band_bytes)) return 0;
    s_rgb = g_fb;
    s_buf = g_band[0];
    s_buf2 = s_partial ? g_band[1] : NULL;
    if (s_disp) lv_display_set_buffers(s_disp, s_buf, s_buf2, (uint32_t) band_bytes,
                                       s_partial ? LV_DISPLAY_RENDER_MODE_PARTIAL : LV_DISPLAY_RENDER_MODE_FULL);
    return 1;
}

/* LVGL's pool is the panel's 96 KB (grown by lv_host_pool.h on 64-bit); a page of contexts adds to it, in steps TLSF can index (< LV_MEM_SIZE). */
static void ctx_pool(void)
{
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    if (mon.free_size >= POOL_LOW) return;
    void *more = malloc(POOL_STEP);
    if (more) lv_mem_add_pool(more, POOL_STEP);
}

static int ctx_on(void)
{
    return g_ctx != NULL;
}

/* For a host that copies the dirty rectangle: g_fb and the bands hold other contexts' pixels, which a frame of several areas, or of a second flush, leaves in its dirty rectangle: it draws the screen. */
static void ctx_one_area(lv_event_t *e)
{
    lv_display_t *d = lv_event_get_target(e);
    lv_area_t *a = lv_event_get_invalidated_area(e);
    if (g_by_areas || d->rendering_in_progress || (!d->inv_p && s_dirty.x1 > s_dirty.x2)) return;
    *a = (lv_area_t) { 0, 0, lv_display_get_horizontal_resolution(d) - 1, lv_display_get_vertical_resolution(d) - 1 };
}

static void ctx_display(lv_display_t *d)
{
    if (ctx_on()) lv_display_add_event_cb(d, ctx_one_area, LV_EVENT_INVALIDATE_AREA, NULL);
}

static void ctx_frame(int resume)
{
    g_areas = 0;
    if (!g_ctx) return;
    if (!resume) ctx_pool();   /* lv_mem_monitor() walks every block: not on a resumed frame */
    if (s_disp) ctx_surfaces((size_t) s_w * s_h * (s_fb ? 4 : 3), 0);
}

/* The next frame draws all of the current context's screen: its canvas lost its picture. */
__attribute__((export_name("lumilang_ctx_redraw")))
void lumilang_ctx_redraw(void)
{
    if (s_disp) lv_inv_area(s_disp, &(lv_area_t) { 0, 0, s_w - 1, s_h - 1 });
}

/* Make context `id` current, creating it empty on first use: 1 new, 0 switched, <0 refused. */
__attribute__((export_name("lumilang_ctx_select")))
int lumilang_ctx_select(int id)
{
    if (id < 0 || id >= CTX_MAX) return -1;
    if (id >= g_ctx_cap) {
        int cap = id < 16 ? 16 : id * 2;
        g_ctx_t *n = realloc(g_ctx, (size_t) cap * sizeof(*g_ctx));
        if (!n) return -2;
        memset(n + g_ctx_cap, 0, (size_t) (cap - g_ctx_cap) * sizeof(*g_ctx));
        g_ctx = n;
        g_ctx_cap = cap;
    }
    if (!lv_is_initialized()) lv_init();
    if (id == g_ctx_cur) return 0;
    lv_global_t *g = LV_GLOBAL_DEFAULT();
    g_ctx_t *o = &g_ctx[g_ctx_cur], *n = &g_ctx[id];
    *o = (g_ctx_t) { true, g->disp_ll, g->disp_default, g->timer_state, g->anim_state };
    g_ctx_cur = id;
    if (n->used) {
        g->disp_ll = n->disp_ll; g->disp_default = n->disp_default;
        g->timer_state = n->timer_state; g->anim_state = n->anim_state;
        return 0;
    }
    lv_ll_init(&g->disp_ll, sizeof(lv_display_t));
    g->disp_default = NULL;
    memset(&g->timer_state, 0, sizeof(g->timer_state));
    memset(&g->anim_state, 0, sizeof(g->anim_state));
    lv_timer_core_init();
    lv_anim_core_init();
    n->used = true;
    return 1;
}
#endif
