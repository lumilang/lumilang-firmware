/*
 * Simulator control channel.
 *
 * QEMU gives the host the display (via QMP screendump) but no way to poke the
 * touch panel — there is no emulated touch controller. So the firmware itself
 * exposes a tiny line protocol on the console UART: the host writes commands,
 * the firmware drives the same board_pointer_t that a real CST816S driver
 * would drive, and LVGL cannot tell the difference.
 *
 * The same channel answers TREE, which dumps the live widget tree with
 * absolute coordinates. That is what lets an agent tap a button by name
 * instead of guessing pixel positions out of a screenshot.
 *
 * Replies are prefixed with "@@" so the host can pick them out of the log
 * stream that shares this UART. A command prefixed with "!" is answered
 * silently — the VNC pointer bridge sends a MOVE every 20 ms while dragging,
 * and acknowledging those would bury the log.
 */
#include "sim_control.h"
#include "net_console.h"

/* Whoever a composed set gave the spare verbs to. Weak, so an image with no
 * such plugin still links and simply has a smaller control channel: the core
 * offers a line it does not recognise to the registry, and knows nothing at
 * all about who might be on the other side. */
__attribute__((weak)) bool cap_control_dispatch(const char *line)
{
    (void) line;
    return false;
}
#include "lumilang.h"
#include "lumilang_dump.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "app.h"
#include "board.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "sim";

/* The console UART. Commands arrive here; logs go out the same way. */
#define CTRL_UART       UART_NUM_0
#define RX_BUF_SIZE     8192
/* The longest line the control channel can carry, from the target via plugc.
 * A device property, not a plugin's: the reader is core, and a reader too
 * small for a command carrying a payload would discard its tail rather than
 * fail - the silent-truncation class of bug this channel has produced once
 * already. 6144 is the floor, which is what a LumiLang document wants. */
#ifndef SIM_LINE_MAX
#define SIM_LINE_MAX    6144
#endif

/* How long a TAP holds the pointer down. LVGL samples the input device on its
 * own timer (~30 ms), so the press has to outlive at least two reads for the
 * click to register as press-then-release. */
#define TAP_HOLD_MS     150

static esp_timer_handle_t s_release_timer;

/* A stroke, stepped on the device's own clock. @req UI-3
 *
 * DOWN/MOVE/UP already exist and can draw a line, but the time between them is
 * host latency plus a console round trip - anywhere from a millisecond to a
 * second, decided by something outside the image. A gesture is a decision
 * about *speed*: it claims a stroke only inside a 300 ms window and commits
 * short only on a fling. Driving one over three round trips does not test the
 * recogniser, it tests the network, and it fails differently on a loaded node.
 * So the harness says where the finger goes and how long it takes, and the
 * device does the stepping. @req UI-2 */
#define SWIPE_STEP_MS 20
static esp_timer_handle_t s_swipe_timer;
static struct {
    int x0, y0, x1, y1;
    int steps, at;
    /* Hold at the far end before releasing. A gesture in progress cannot be
     * photographed otherwise: the overlay exists only between the claim and
     * the release, and a swipe fast enough to be claimed - 4 mm inward inside
     * 300 ms - is over long before a screenshot comes back. Holding is also
     * the honest way to test the threshold, because it separates "how far"
     * from "how fast", which are two different decisions in gesture.c. */
    int hold_ms;
} s_swipe;
static volatile bool s_tree_requested;
static volatile bool s_next_app;
static char s_doc[SIM_LINE_MAX];
static char s_state_json[1024];
static volatile bool s_doc_ready;

/* SCROLL ID PX: put a named scrolling container at a pixel offset, the same
 * thing plugin/host/render/host_render.c's `--scroll ID=PX` does for the
 * host tier - so a virtualised container's window can be driven to a
 * specific offset on a real boot the same deterministic way it is in the
 * harness, rather than through touch/gesture arbitration this channel does
 * not otherwise need to model. Deferred to sim_control_service() like TREE
 * and LUMILANG above it: this line is read on the UART task and LVGL is not
 * thread-safe from there. @req UI-15 */
static char s_scroll_id[64];
static int32_t s_scroll_px;
static volatile bool s_scroll_pending;

/* SCROLLTO ID: the same mechanism aimed at a widget instead of at an offset -
 * scroll whatever contains it until it is on the glass, and say whether it
 * got there. SCROLL above asks "what does this container look like at 120 px",
 * which is a question about a viewport; this asks "put set_light where a
 * finger can reach it", which is what somebody driving a booted panel actually
 * wants, and the offset that answers it is a fact about how tall the document
 * is today. The host tier's scenario runner grew the same step for the same
 * reason (plugin/host/os/host_scenario.c, `scroll_to`), and both call LVGL's
 * own lv_obj_scroll_to_view_recursive() rather than either of them working out
 * a distance. @req LAB-1 @req UI-15 @req LAB-13 */
static volatile bool s_scroll_to_view;

/* Set while handling a "!"-prefixed command. */
static bool s_quiet;

static void reply(const char *fmt, ...)
{
    if (s_quiet) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

static bool s_tap_quiet;

/* @req LAB-9 */
static void release_cb(void *arg)
{
    (void) arg;
    g_board_pointer.pressed = false;
    if (!s_tap_quiet) {
        printf("@@TAPEND\n");
        fflush(stdout);
    }
}

static void swipe_cb(void *arg)
{
    (void) arg;
    s_swipe.at++;
    if (s_swipe.at > s_swipe.steps) {
        if (s_swipe.hold_ms > 0) {
            int hold = s_swipe.hold_ms;
            s_swipe.hold_ms = 0;
            printf("@@SWIPEHOLD\n");
            fflush(stdout);
            esp_timer_start_once(s_swipe_timer, (uint64_t) hold * 1000);
            return;
        }
        g_board_pointer.pressed = false;
        printf("@@SWIPEEND\n");
        fflush(stdout);
        return;
    }
    g_board_pointer.x = s_swipe.x0 +
        (s_swipe.x1 - s_swipe.x0) * s_swipe.at / s_swipe.steps;
    g_board_pointer.y = s_swipe.y0 +
        (s_swipe.y1 - s_swipe.y0) * s_swipe.at / s_swipe.steps;
    esp_timer_start_once(s_swipe_timer, SWIPE_STEP_MS * 1000);
}

static void run_lumilang(void)
{
    s_doc_ready = false;
    lumilang_report_t r;
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = lumilang_render(s_doc, s_state_json[0] ? s_state_json : NULL, &r);
    int64_t us = esp_timer_get_time() - t0;

    if (err != ESP_OK) {
        printf("@@LUMILANG {\"ok\":false,\"err\":\"%s\"}\n", esp_err_to_name(err));
        fflush(stdout);
        return;
    }
    printf("@@LUMILANG {\"ok\":true,\"nodes\":%d,\"build_us\":%lld,"
           "\"classes\":\"%s\",\"unknown_types\":%d,\"ids\":[",
           r.nodes, (long long) us, r.classes, r.unknown_types);
    for (int i = 0; i < r.n_ids; i++) printf("%s\"%s\"", i ? "," : "", r.ids[i]);
    printf("]}\n");
    fflush(stdout);
}

/* Depth-first search by the name build() gave the node - the same lookup
 * host_render.c's find_by_id() does, kept here rather than shared because
 * one is a handful of lines against lv_screen_active() and the other
 * against a caller-supplied root. */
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

static void run_scroll(void)
{
    s_scroll_pending = false;
    /* The screen, then the top layer - the same order host_scenario.c's
     * find_target() looks in and for the same reason: the settings sheet and
     * the navigation bar live on the top layer (panel_gesture.h says why), and
     * the sheet is the one scrolling view this panel has. An id on the screen
     * resolves exactly as it did before. */
    lv_obj_t *o = find_by_id(lv_screen_active(), s_scroll_id);
    if (!o) {
        o = find_by_id(lv_layer_top(), s_scroll_id);
    }
    if (!o) {
        printf("@@ERR no node with id %s\n", s_scroll_id);
        fflush(stdout);
        return;
    }
    if (!s_scroll_to_view) {
        lv_obj_scroll_to_y(o, s_scroll_px, LV_ANIM_OFF);
        fflush(stdout);
        return;
    }

    /* SCROLLTO: move whatever contains it, then say whether it arrived.
     * Reporting "visible" rather than assuming it is the whole value of the
     * command - a scroll that reveals nothing looks identical to a scroll that
     * worked, from the other end of a UART. The test is the point a TAP would
     * press: the widget's centre, against the part of it lv_obj_area_is_visible()
     * says survives every ancestor's clipping. */
    lv_obj_scroll_to_view_recursive(o, LV_ANIM_OFF);
    lv_obj_update_layout(o);

    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int32_t cx = (int32_t) ((a.x1 + a.x2) / 2);
    int32_t cy = (int32_t) ((a.y1 + a.y2) / 2);
    lv_area_t vis = a;
    bool ok = lv_obj_area_is_visible(o, &vis);
    ok = ok && cx >= vis.x1 && cx <= vis.x2 && cy >= vis.y1 && cy <= vis.y2;

    printf("@@SCROLLTO {\"id\":\"%s\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,"
           "\"tap_x\":%d,\"tap_y\":%d,\"visible\":%s}\n",
           s_scroll_id, (int) a.x1, (int) a.y1,
           (int) (a.x2 - a.x1 + 1), (int) (a.y2 - a.y1 + 1),
           (int) cx, (int) cy, ok ? "true" : "false");
    if (!ok) {
        printf("@@ERR %s cannot be brought into view: it is at y %d..%d and "
               "the centre a tap would press (%d,%d) is not on the visible "
               "part of it\n",
               s_scroll_id, (int) a.y1, (int) a.y2, (int) cx, (int) cy);
    }
    fflush(stdout);
}

void sim_control_service(void)
{
    /* Here rather than in whoever wrote the line, because this is the LVGL
     * task and a plugin's code is not. Nothing that draws may be called from
     * there. */
    net_console_service();

    if (s_doc_ready) {
        run_lumilang();
    }

    if (s_next_app) {
        s_next_app = false;
        app_show_next();
    }

    if (s_scroll_pending) {
        run_scroll();
    }

    if (!s_tree_requested) {
        return;
    }
    s_tree_requested = false;
    lumilang_dump_tree(lv_screen_active());
}

/* ---------- command parsing ---------- */

static void handle_line(char *line)
{
    int x = 0, y = 0;

    s_quiet = (line[0] == '!');
    if (s_quiet) {
        line++;
    }

    if (strncmp(line, "PING", 4) == 0) {
        reply("@@PONG\n");
    } else if (sscanf(line, "TAP %d %d", &x, &y) == 2) {
        g_board_pointer.x = x;
        g_board_pointer.y = y;
        g_board_pointer.pressed = true;
        s_tap_quiet = s_quiet;
        esp_timer_stop(s_release_timer);
        esp_timer_start_once(s_release_timer, TAP_HOLD_MS * 1000);
        reply("@@OK TAP %d %d\n", x, y);
    } else if (sscanf(line, "DOWN %d %d", &x, &y) == 2) {
        g_board_pointer.x = x;
        g_board_pointer.y = y;
        g_board_pointer.pressed = true;
        reply("@@OK DOWN %d %d\n", x, y);
    } else if (sscanf(line, "MOVE %d %d", &x, &y) == 2) {
        g_board_pointer.x = x;
        g_board_pointer.y = y;
        reply("@@OK MOVE %d %d\n", x, y);
    } else if (sscanf(line, "SWIPE %d %d %d %d %d %d",
                      &x, &y, &s_swipe.x1, &s_swipe.y1, &s_swipe.steps,
                      &s_swipe.hold_ms) >= 5) {
        /* SWIPE x0 y0 x1 y1 ms [hold_ms] */
        if (sscanf(line, "SWIPE %d %d %d %d %d %d", &x, &y, &s_swipe.x1,
                   &s_swipe.y1, &s_swipe.steps, &s_swipe.hold_ms) == 5) {
            s_swipe.hold_ms = 0;
        }
        s_swipe.x0 = x; s_swipe.y0 = y;
        int ms = s_swipe.steps;
        s_swipe.steps = ms / SWIPE_STEP_MS;
        if (s_swipe.steps < 2) {
            s_swipe.steps = 2;
        }
        s_swipe.at = 0;
        g_board_pointer.x = x;
        g_board_pointer.y = y;
        g_board_pointer.pressed = true;
        esp_timer_stop(s_swipe_timer);
        esp_timer_start_once(s_swipe_timer, SWIPE_STEP_MS * 1000);
        reply("@@OK SWIPE %d %d %d %d %d %d\n", x, y, s_swipe.x1, s_swipe.y1,
              ms, s_swipe.hold_ms);
    } else if (strncmp(line, "UP", 2) == 0) {
        g_board_pointer.pressed = false;
        reply("@@OK UP\n");
    } else if (strncmp(line, "FSTATE ", 7) == 0) {
        snprintf(s_state_json, sizeof(s_state_json), "%s", line + 7);
        reply("@@OK FSTATE\n");
    } else if (strncmp(line, "LUMILANG ", 6) == 0) {
        snprintf(s_doc, sizeof(s_doc), "%s", line + 6);
        s_doc_ready = true;
    } else if (strncmp(line, "NEXTAPP", 7) == 0) {
        /* Apps are opened and closed, so the harness needs a way to open the
         * next one and check that the screen changed hands completely. */
        s_next_app = true;
        reply("@@OK NEXTAPP\n");
    } else if (strncmp(line, "TREE", 4) == 0) {
        s_tree_requested = true;
    } else if (sscanf(line, "SCROLLTO %63s", s_scroll_id) == 1) {
        /* Before SCROLL, because the one is a prefix of the other. */
        s_scroll_to_view = true;
        s_scroll_pending = true;
        reply("@@OK SCROLLTO %s\n", s_scroll_id);
    } else if (sscanf(line, "SCROLL %63s %d", s_scroll_id, &x) == 2) {
        s_scroll_px = x;
        s_scroll_to_view = false;
        s_scroll_pending = true;
        reply("@@OK SCROLL %s %d\n", s_scroll_id, x);
    } else if (strncmp(line, "DEBUG ", 6) == 0) {
        /* The console carries data as well as diagnostics, so it starts quiet
         * and this is how somebody turns it up. A channel concern, not a
         * plugin's: an image with no network still has a log level. */
        const char *lvl = line + 6;
        esp_log_level_t l = ESP_LOG_WARN;
        if (!strcasecmp(lvl, "on") || !strcasecmp(lvl, "debug")) {
            l = ESP_LOG_DEBUG;
        } else if (!strcasecmp(lvl, "info")) {
            l = ESP_LOG_INFO;
        } else if (!strcasecmp(lvl, "verbose")) {
            l = ESP_LOG_VERBOSE;
        } else if (!strcasecmp(lvl, "none")) {
            l = ESP_LOG_NONE;
        }
        esp_log_level_set("*", l);
        reply("@@DEBUG {\"level\":\"%s\"}\n", lvl);
    } else if (strncmp(line, "INFO", 4) == 0) {
        reply("@@INFO {\"w\":%d,\"h\":%d,\"heap\":%u}\n",
               BOARD_LCD_H_RES, BOARD_LCD_V_RES,
               (unsigned) esp_get_free_heap_size());
    } else if (strncmp(line, "MEM", 3) == 0) {
        /* The LVGL pool, not the ESP heap INFO already reports: CAP-1 and
         * UI-15 are both about what lumilang.c's widgets cost, which on this
         * target is a slab lv_mem_monitor() owns, not the general allocator.
         * Same field names as host_render.c's own @@MEM, so one number is
         * read the same way whether it came from a QEMU boot or a host
         * render - plus the two node-count budget figures CAP-1's ceiling
         * and CI-6's fit check are actually stated in, which a byte count
         * alone cannot answer for a caller deciding whether to evict. */
        lv_mem_monitor_t m;
        lv_mem_monitor(&m);
        reply("@@MEM {\"used\":%u,\"free\":%u,\"max_used\":%u,"
              "\"biggest\":%u,\"total\":%u,\"frag_pct\":%u,\"used_cnt\":%u,"
              "\"max_nodes\":%d,\"fit_nodes\":%d}\n",
              (unsigned) (m.total_size - m.free_size), (unsigned) m.free_size,
              (unsigned) m.max_used, (unsigned) m.free_biggest_size,
              (unsigned) m.total_size, (unsigned) m.frag_pct,
              (unsigned) m.used_cnt,
              lumilang_max_nodes(), lumilang_fit_nodes());
    /* Verbs a plugin claimed. They print their own replies, so there is
     * nothing to do here but stop looking - and nothing in this file names
     * any of them. */
    } else if (cap_control_dispatch(line)) {
    } else if (line[0] != '\0') {
        reply("@@ERR unknown command: %s\n", line);
    }
    if (!s_quiet) {
        fflush(stdout);
    }
}

/* @req LAB-1 */
static void reader_task(void *arg)
{
    (void) arg;
    static char line[SIM_LINE_MAX];
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        int n = uart_read_bytes(CTRL_UART, &ch, 1, portMAX_DELAY);
        if (n != 1) {
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            if (len < SIM_LINE_MAX) {
                line[len] = '\0';
                handle_line(line);
            }
            len = 0;
        } else if (len < SIM_LINE_MAX - 1) {
            line[len++] = (char) ch;
        } else if (len == SIM_LINE_MAX - 1) {
            /* Dropping the rest in silence would deliver a shorter command
             * than was sent, which for a base64 payload is a shorter payload -
             * the exact failure a payload-carrying verb must not suffer. Say so,
             * and poison the line so it cannot be acted on. */
            printf("@@ERR line over %d characters, discarded\n", SIM_LINE_MAX - 1);
            line[0] = '\0';
            len = SIM_LINE_MAX;   /* swallow the remainder until newline */
        }
    }
}

esp_err_t sim_control_init(void)
{
    const esp_timer_create_args_t targs = {
        .callback = release_cb,
        .name = "tap_release",
    };
    esp_err_t err = esp_timer_create(&targs, &s_release_timer);
    if (err != ESP_OK) {
        return err;
    }

    const esp_timer_create_args_t sargs = {
        .callback = swipe_cb,
        .name = "swipe_step",
    };
    err = esp_timer_create(&sargs, &s_swipe_timer);
    if (err != ESP_OK) {
        return err;
    }

    /* Attach the driver to the console UART for RX. Log output keeps going
     * through the VFS path, so both directions share the one serial socket. */
    err = uart_driver_install(CTRL_UART, RX_BUF_SIZE, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }

    /* 6 KB is comfortable for the harness verbs, which touch nothing deeper
     * than the widget tree. The network verbs call into lwIP on this stack -
     * getaddrinfo and connect() are not shallow - so a set carrying them gets
     * more. Measured the hard way: 6 KB overflowed on the first TCPOPEN. */
#ifdef PLUG_AGENT_NET
    const uint32_t stack = 10240;
#else
    const uint32_t stack = 6144;
#endif
    if (xTaskCreate(reader_task, "sim_ctrl", stack, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "control channel ready (TAP/SWIPE/DOWN/MOVE/UP/TREE/INFO/PING)");
    return ESP_OK;
}
