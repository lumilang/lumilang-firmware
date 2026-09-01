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
static volatile bool s_tree_requested;
static volatile bool s_next_app;
static char s_doc[SIM_LINE_MAX];
static char s_state_json[1024];
static volatile bool s_doc_ready;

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

/* ---------- widget tree ---------- */

static const char *widget_type(lv_obj_t *obj)
{
    if (lv_obj_check_type(obj, &lv_label_class))  return "label";
    if (lv_obj_check_type(obj, &lv_button_class)) return "button";
    if (lv_obj_check_type(obj, &lv_slider_class)) return "slider";
    if (lv_obj_check_type(obj, &lv_arc_class))    return "arc";
    if (lv_obj_check_type(obj, &lv_bar_class))    return "bar";
    if (lv_obj_check_type(obj, &lv_switch_class)) return "switch";
    if (lv_obj_check_type(obj, &lv_chart_class))  return "chart";
    return "obj";
}

/* Best-effort text for a widget: its own label text, or the text of the first
 * label child (which is how a button carries its caption). */
static const char *widget_text(lv_obj_t *obj)
{
    if (lv_obj_check_type(obj, &lv_label_class)) {
        return lv_label_get_text(obj);
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *child = lv_obj_get_child(obj, i);
        if (lv_obj_check_type(child, &lv_label_class)) {
            return lv_label_get_text(child);
        }
    }
    return "";
}

static void dump_obj(lv_obj_t *obj, int depth)
{
    lv_area_t a;
    lv_obj_get_coords(obj, &a);

    const char *name = (const char *) lv_obj_get_user_data(obj);
    const char *text = widget_text(obj);
    bool hidden = lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);

    /* One JSON object per line — trivial for the host to parse incrementally. */
    printf("@@W {\"name\":\"%s\",\"type\":\"%s\",\"depth\":%d,"
           "\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"cx\":%d,\"cy\":%d,"
           "\"text\":\"%s\",\"hidden\":%s}\n",
           name ? name : "",
           widget_type(obj), depth,
           (int) a.x1, (int) a.y1,
           (int) lv_area_get_width(&a), (int) lv_area_get_height(&a),
           (int) ((a.x1 + a.x2) / 2), (int) ((a.y1 + a.y2) / 2),
           text ? text : "",
           hidden ? "true" : "false");

    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        dump_obj(lv_obj_get_child(obj, i), depth + 1);
    }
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

    if (!s_tree_requested) {
        return;
    }
    s_tree_requested = false;
    printf("@@TREE_BEGIN\n");
    dump_obj(lv_screen_active(), 0);
    printf("@@TREE_END\n");
    fflush(stdout);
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
    ESP_LOGI(TAG, "control channel ready (TAP/DOWN/MOVE/UP/TREE/INFO/PING)");
    return ESP_OK;
}
