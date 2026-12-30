/*
 * The control channel: one line in, `@@` lines out.
 *
 * Everything here was the top half of sim_control.c and moved for one reason,
 * which ctrl_channel.h states: it was compiled only under PANEL_SIM, and
 * PANEL_SIM chooses the board backend. A Waveshare panel therefore had no
 * parser, no tree dump and no way to be asked anything — and LAB-13's third
 * acceptance line is written so that such an image fails rather than passing
 * by being out of scope. @req LAB-13
 *
 * Nothing in this file opens a wire. It is fed: by the console reader on the
 * bench (sim_control.c) and by a composed transport plugin on a board, which
 * arrives through cap_control_feed(). That asymmetry is the whole design. The
 * verbs are a property of the device — what a screen is, where a widget went —
 * and a way in with a credential is a decision about who may drive this panel,
 * which this tree composes rather than configures.
 *
 * Replies are prefixed with "@@" so a reader can pick them out of the log
 * stream that shares the console. A command prefixed with "!" is answered
 * silently — the VNC pointer bridge sends a MOVE every 20 ms while dragging,
 * and acknowledging those would bury the log.
 */
/* @req LAB-1 */
#include "ctrl_channel.h"
#include "crash_report.h"
#include "panel_wdog.h"
#include "device_info.h"
#include "epd_check.h"
#include "panel_time.h"

#include "app.h"
#include "board.h"
#include "ctrl_guest.h"
#include "ctrl_stroke.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_dump.h"
#include "net_console.h"
#include "nvs_usage.h"
#include "panel.h"
#include "panel_backlight.h"
#include "panel_outputs_esp.h"
#include "panel_gesture.h"
#include "panel_globals.h"
#include "screen_confirm.h"
#include "board_io_backlight.h"
#include "board_io_orient.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "board_io_display.h"
#endif
#include "reading.h"
#include "panel_ota_mqtt.h"
#include "panel_plug_mqtt.h"
#include "plug_bundle.h"
#include "plug.h"
#ifdef ESP_PLATFORM
#include "esp_task.h"
#endif
#include "sim_control.h"
#include "store_url.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "power_link.h"
#include "power_sleep.h"
#include "power_store.h"

#ifdef ESP_PLATFORM
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#endif
#if defined(CONFIG_HEAP_TRACING_STANDALONE) && CONFIG_HEAP_TRACING_STANDALONE
#include <stdlib.h>
#include "esp_app_desc.h"
#include "esp_heap_trace.h"
#endif
#if defined(CONFIG_HEAP_TASK_TRACKING) && CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif

static const char *TAG = "ctrl";

/* Whoever a composed set gave the spare verbs to. Weak, so an image with no
 * such plugin still links and simply has a smaller control channel: the core
 * offers a line it does not recognise to the registry, and knows nothing at
 * all about who might be on the other side. */
__attribute__((weak)) bool cap_control_dispatch(const char *line)
{
    (void) line;
    return false;
}

/* Where the replies of the task that fed this line are going, if a transport
 * bound a sink to it (cap_control_replies_to()). Weak for the same reason.
 *
 * This exists because of a hole the transport spike measured rather than
 * guessed: TREE and SCROLLTO defer their work to the LVGL task, and a sink
 * bound to the *feeding* task never sees what another task prints. So over a
 * broker every synchronous verb answered and the one verb this whole
 * requirement is about answered nothing. The fix is to carry the sink with the
 * deferral rather than to make the tee global — a global tee would cross two
 * drivers' traffic, which is the misattribution the tags below exist to
 * prevent. @req LAB-13 */
__attribute__((weak)) FILE *cap_control_sink(void)
{
    return NULL;
}

__attribute__((weak)) bool cap_control_replies_borrow(FILE *sink)
{
    (void) sink;
    return false;
}

__attribute__((weak)) void cap_control_replies_give_back(void) {}

/* Where a composed transport's link has got to, if the set carries one at all.
 * Weak for the same reason as the two above: an image with no such plugin
 * still links, and answers what is true of it - nothing has a link, so there
 * is nothing to say about one.
 *
 * Read by the settings sheet rather than painted on the console strip. A
 * transport used to write its whole lifecycle to the strip through
 * cap_control_note(), which put a four-line panel over whatever app was
 * showing for as long as a board could not reach whatever it dials. NET-3
 * puts the strip there for what is being done to a network *through* this
 * panel; a transport dialling out is the panel's own plumbing, and it is read
 * where a person goes to look. @req NET-3 */
__attribute__((weak)) const char *cap_control_link_get(void)
{
    return NULL;
}

const char *ctrl_link_state(void)
{
    return cap_control_link_get();
}

bool ctrl_confirm_image(char *reply, size_t size)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    panel_ota_confirm_by_hand(reply, size);
    return true;
}

static volatile bool s_broker_seen;   /* written by the transport's task, read by the LVGL task */

bool panel_broker_session_seen(void)
{
    return s_broker_seen;
}

/* The transport's link events, overriding cap_control.c's weak hook. @req OTA-20 */
void core_link_event(int event)
{
    if (event == POWER_LINK_UP) s_broker_seen = true;   /* cap_control_link_event_t's UP, the same order */
    power_link_event(event);
}

/* The bench's own verbs — LUMILANG and FSTATE, which push a whole LumiLang document
 * in. Weak, so a hardware image has neither them nor their two 6 KB buffers;
 * strong in sim_control.c, which main.c pulls into the link under PANEL_SIM. */
__attribute__((weak)) bool sim_control_verb(const char *line)
{
    (void) line;
    return false;
}

/* Deferred work those two verbs leave behind, run on the LVGL task. Weak for
 * the same reason and pulled in the same way. */
__attribute__((weak)) void sim_control_service(void)
{
}

/* Still defined for board_qemu.c and the host tier to link against; nothing
 * here writes it since LAB-23 - a stroke is played by ctrl_stroke.c. */
board_pointer_t g_board_pointer = { .x = 0, .y = 0, .pressed = false };

/* How the channel gets its finger onto whatever pointer the board reads.
 *
 * A LumiLang pointer filter, as panel_gesture.c's recogniser is: it sees the
 * board's sample and answers over the top of it. While a stroke is injected it
 * owns the pointer completely and the hardware is not looked at, so a
 * controller stuck on a press cannot swallow it; the board's sample is still
 * read, to notice that stuck press. Not a second pointer: two pointers
 * delivering the same press is two presses. @req LAB-23 */

static portMUX_TYPE s_stroke_lock = portMUX_INITIALIZER_UNLOCKED;
void stroke_lock(void)   { portENTER_CRITICAL(&s_stroke_lock); }
void stroke_unlock(void) { portEXIT_CRITICAL(&s_stroke_lock); }

#if PANEL_HAND_PRESS
/* Who made the last press, on the UI task. A stroke that a verb injected taints the whole press it touches. @req SEC-29 */
static struct {
    bool down, by_hand, any, guest;
    uint32_t since, last;
} s_press;

static void press_note(bool down, bool injected, uint32_t now)
{
    if (down && !s_press.down) {
        s_press.since = now;
        s_press.by_hand = s_press.any = true;
        s_press.guest = false;
    }
    if (injected) s_press.by_hand = false;
    if (injected && stroke_guest_read()) s_press.guest = true;
    if (down || s_press.down) s_press.last = now;
    s_press.down = down;
}

/* Long enough for what a click sets off, a held key's last repeat included. */
#define GUEST_PRESS_ECHO_MS 1000

bool ctrl_guest_press(void)
{
    return s_press.guest && (s_press.down || lv_tick_elaps(s_press.last) < GUEST_PRESS_ECHO_MS);
}

/* What this read takes for the hand's touch. A hand on the glass ends every stroke of a guest, and so does a sheet that opened under one: no agent
 * keeps the panel from the person in front of it. */
static bool guest_yields(bool hand)
{
    if (!stroke_guest_waits() || (!hand && ctrl_guest_may()) || !stroke_drop_guest()) {
        return hand;
    }
    lumilang_input_cancel();
    return false;   /* one released read, so that the hand's press is a new one */
}

static bool s_pointer_guest;

bool ctrl_guest_pointer(void)
{
    return s_pointer_guest;
}

void ctrl_hand_key(void)
{
    s_press.since = lv_tick_get();
    s_press.by_hand = s_press.any = true;
    s_press.guest = false;
}

bool ctrl_hand_press(uint32_t *age_ms)
{
    *age_ms = lv_tick_elaps(s_press.since);
    return s_press.any && s_press.by_hand;
}
#endif

static void ctrl_read_cb(lumilang_sample_t *sample)
{
    stroke_pt_t hw = { sample->down, sample->x, sample->y };
    stroke_pt_t out;
    uint32_t now = lv_tick_get();
    unsigned secs;

    if (stroke_stuck(now, hw, &secs)) {
        ESP_LOGW(TAG, "touch controller has reported a press for %u s at (%d,%d): stuck?",
                 secs, hw.x, hw.y);
    }
#if PANEL_HAND_PRESS
    sample->down = hw.pressed = guest_yields(hw.pressed);
#endif
    bool injected = stroke_read(now, hw, &out);
    if (injected) {
        sample->x = out.x;
        sample->y = out.y;
        sample->down = out.pressed;
    }
#if PANEL_HAND_PRESS
    s_pointer_guest = injected && stroke_guest_read();
    press_note(sample->down, injected, now);
#endif
}

static volatile bool s_tree_requested;
static volatile bool s_next_app;

/* Set by health_log_cb() (the esp_timer task), serviced by ctrl_service()
 * on the LVGL task - the same deferral SCROLL's own comment below states
 * the rule for. @req DEV-14 */
static volatile bool s_health_log_due;
static void log_health(void);   /* @req UI-90 */

/* INFO/HEALTH/MEM, deferred the way TREE is: each verb's answer IS the
 * data (lv_display_get_*_resolution(), ctrl_health()'s lv_mem_monitor(),
 * lv_mem_monitor() again), not a generic ack, and each used to call LVGL
 * synchronously from whatever task fed the line - console or, over MQTT,
 * a capability dispatch task, neither the LVGL task. test_lvgl_boundary.py
 * (@req CI-11) is what caught this. @req CI-11 */
static volatile bool s_info_requested;
static volatile bool s_health_requested;
static volatile bool s_mem_requested;
static volatile bool s_wake_requested;
/* @req UI-13. DISPLAY, parsed on the feeding task (display_verb) and applied on this one: 0 the state, 'n' on, 'f' off,
 * 't' the timers. */
static volatile bool s_display_requested;
static char s_display_op;
static uint32_t s_display_a, s_display_b;

/* PLUGSTART/PLUGSTOP, deferred the way TREE and SCROLLTO are. @req PLG-37
 *
 * Not because they are slow but because of what they touch: stopping the app
 * that holds the glass hands the screen back to home, which renders, and a
 * plugin's init() and stop() are documented to run on the UI task with exactly
 * one plugin current. A line read on a transport's task is not that task.
 *
 * The id is copied rather than pointed at: the line a transport fed is valid
 * for the length of the feed and this outlives it by one LVGL pass. 47 is the
 * manifest id pattern's practical ceiling with room to spare, and an id longer
 * than the buffer simply matches nothing, which is the same answer a typo
 * gets. */
#define CTRL_PLUG_ID_MAX 48
static char s_plug_id[CTRL_PLUG_ID_MAX];
enum { CTRL_PLUG_NONE = 0, CTRL_PLUG_START, CTRL_PLUG_STOP };
static volatile int s_plug_op;

/* SCROLL ID PX: put a named scrolling container at a pixel offset, the same
 * thing plugin/host/render/host_render.c's `--scroll ID=PX` does for the
 * host tier - so a virtualised container's window can be driven to a
 * specific offset on a real boot the same deterministic way it is in the
 * harness, rather than through touch/gesture arbitration this channel does
 * not otherwise need to model. Deferred to ctrl_service() like TREE: this
 * line is read on whatever task fed it and LVGL is not thread-safe from
 * there. @req UI-15 */
static char s_scroll_id[64];
static int32_t s_scroll_px;   /* LUMILANG_INTO_VIEW: SCROLLTO */
static volatile bool s_scroll_pending;

/* Set while handling a "!"-prefixed command. */
static bool s_quiet;

/* Correlation, for a transport that is not a stream. @req LAB-13
 *
 * A console needs no tags: bytes come back in the order the verbs printed
 * them and nothing else is talking. A broker is not a stream — a reply that
 * arrives after its command's deadline is indistinguishable from the answer
 * to the *next* command, and attributing one to the other is precisely the
 * class of silent misattribution this requirement exists to prevent.
 *
 * So a command may carry a `#<tag> ` prefix the way it may carry `!`, and the
 * whole reply block comes back bracketed. No verb changes and nothing that
 * prints knows this exists; a caller that sends no tag sees the stream it
 * always saw, which is why espsim and the harness needed no change. The tag
 * travels with a deferred verb too, so `@@DONE` on a TREE arrives after the
 * last `@@W` rather than before it. */
#define CTRL_TAG_MAX 24
static char s_tag[CTRL_TAG_MAX];        /* the line being handled */
static char s_deferred_tag[CTRL_TAG_MAX]; /* one handed to the LVGL task */
static FILE *s_deferred_sink;
/* Bumped by defer(): ctrl_service() clears the slot only if no newer verb took it while it ran. */
static uint32_t s_deferred_generation;
static portMUX_TYPE s_deferred_lock = portMUX_INITIALIZER_UNLOCKED;
/* Captured the way s_quiet is: a data-bearing deferred verb (INFO/HEALTH/MEM)
 * prints in ctrl_service(), on the LVGL task, by which point a later line may
 * already have changed the live s_quiet - so it reads its own request's
 * quietness. */
static bool s_deferred_quiet;

#if PANEL_HAND_PRESS
/* An AI agent's line (ctrl_guest.h), on the task that feeds it; and that one waits among the deferred, which then all keep to
 * its rule until none is left: two feeders share these flags, and a guest's TREE must not run as a broker's. @req SEC-29 */
static __thread bool s_guest;
static bool s_deferred_guest;
#endif

/* Whether deferred verb `flag` waits, taken; false too, answered, for a guest's whose screen is not in front now. UI task. */
static bool deferred_take(volatile bool *flag)
{
    portENTER_CRITICAL(&s_deferred_lock);
    bool due = *flag;
    *flag = false;
#if PANEL_HAND_PRESS
    bool guest = s_deferred_guest;
#endif
    portEXIT_CRITICAL(&s_deferred_lock);
#if PANEL_HAND_PRESS
    if (due && guest && !ctrl_guest_may()) {
        printf("@@ERR no_screen\n");
        return false;
    }
#endif
    return due;
}

static void say(bool quiet, const char *fmt, ...)
{
    if (quiet) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

/* deferred_reply answers with its own request's quietness, not the live s_quiet. */
#define reply(...) say(s_quiet, __VA_ARGS__)
#define deferred_reply(...) say(s_deferred_quiet, __VA_ARGS__)

/* SCROLL and SCROLLTO by the node's id: LumiLang works out the distance. @req LAB-1 @req LAB-13 */
static void run_scroll(void)
{
    lv_area_t box, seen;
    /* @lv-obj-del CC1 run_scroll.arm: lv_obj_get_child_count lv_obj_get_child lv_obj_scroll_to_y -> lumilang_node_reveal */
    /* @lv-obj-del CC1 run_scroll.arm: lv_obj_scroll_to_view_recursive*2 lv_obj_update_layout lv_obj_get_coords lv_obj_area_is_visible*2 -> lumilang_node_reveal */
    if (!lumilang_node_reveal(s_scroll_id, s_scroll_px, &box, &seen)) {
        printf("@@ERR no node with id %s\n", s_scroll_id);
    } else if (s_scroll_px == LUMILANG_INTO_VIEW) {
        /* A scroll that reveals nothing looks like one that worked: say whether the centre a TAP presses is on the glass. */
        int32_t centre_x = (box.x1 + box.x2) / 2;
        int32_t centre_y = (box.y1 + box.y2) / 2;
        bool ok = centre_x >= seen.x1 && centre_x <= seen.x2 && centre_y >= seen.y1 && centre_y <= seen.y2;
        printf("@@SCROLLTO {\"id\":\"%s\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"tap_x\":%d,\"tap_y\":%d,\"visible\":%s}\n",
               s_scroll_id, (int) box.x1, (int) box.y1, (int) (box.x2 - box.x1 + 1), (int) (box.y2 - box.y1 + 1),
               (int) centre_x, (int) centre_y, ok ? "true" : "false");
        if (!ok) {
            printf("@@ERR %s cannot be brought into view: it is at y %d..%d and the centre a tap would press (%d,%d) is "
                   "not on the visible part of it\n", s_scroll_id, (int) box.y1, (int) box.y2, (int) centre_x, (int) centre_y);
        }
    }
    fflush(stdout);
}

/* ------------------------------------------------------------ the plugin set
 *
 * What this image carries and what the runtime is doing about each of it, as
 * one record per plugin and a summary, the shape TREE already uses. @req PLG-37
 *
 * Here rather than in a plugin, and it is worth saying why once. This channel
 * lets a composed set add verbs (cap_control_register), and a plugin that knew
 * about plugins is the obvious home for these. It is the wrong one: `espsim`,
 * the QEMU tests and CI's own PANEL_SIM job all build panel/ uncomposed, where
 * the set is empty, and a verb living in a library would answer "unknown
 * command" on every one of them. The vocabulary would then need a second
 * implementation for the bench, which is the thing this channel exists not to
 * have. On an uncomposed image these verbs are present and answer for a set of
 * nothing, which is the truth about that image.
 *
 * Synchronous, unlike the two verbs below it. It reads the generated table, a
 * byte of state per row and one pointer; it touches no widget, so there is
 * nothing to defer it for and a listing arrives in the same round trip the
 * command did.
 */
static void run_plug_list(void)
{
    unsigned run = 0;
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *e = &g_plug_set[i];
        plug_state_t st = plug_state(e);
        if (st == PLUG_RUNNING) {
            run++;
        }
        /* `home` is what the manifest declared; `stoppable` is what the
         * runtime would actually refuse, which is not the same question - a
         * set that declares no home still has a floor, and this reports the
         * floor rather than the declaration. */
        printf("@@PLUGLIST {\"id\":\"%s\",\"version\":\"%s\",\"title\":\"%s\","
               "\"kind\":\"%s\",\"state\":\"%s\",\"origin\":\"%s\","
               "\"home\":%s,\"active\":%s,\"stoppable\":%s}\n",
               e->id, e->version, e->title,
               e->kind == PLUG_LIBRARY ? "library" : "app",
               plug_state_name(st), plug_origin(e),
               e->home ? "true" : "false",
               e == plug_active() ? "true" : "false",
               plug_stoppable(e) ? "true" : "false");
    }
    /* @req PLG-49 - what this image's own composed set does not say: PLG-46's
     * receiver writes an id the linked set does not carry to PluginFS too,
     * for a future loader (its own header names this exact case). The loop
     * above already reported every id that IS in g_plug_set, pushed or not
     * (plug_origin() says which) - this reports only what PluginFS holds
     * beyond that, so nothing appears twice. A board with no persistent
     * plugin storage mounted (no `storage` partition, or a QEMU boot -
     * issue #412) contributes nothing here, silently, same as every other
     * PLG-46 read path on such a board. */
    panel_plug_mqtt_entry_t installed[PANEL_PLUG_MQTT_LIST_MAX];
    size_t n_installed = panel_plug_mqtt_list(installed, PANEL_PLUG_MQTT_LIST_MAX);
    if (n_installed > PANEL_PLUG_MQTT_LIST_MAX) {
        n_installed = PANEL_PLUG_MQTT_LIST_MAX;   /* PluginFS itself never exceeds this */
    }
    for (size_t i = 0; i < n_installed; i++) {
        if (plug_find(installed[i].id) != NULL) {
            continue;                        /* already reported above */
        }
        /* installed[i].id/.version came off the wire (PLG-46's begin
         * header). The id is charset-checked there (plug_request_id_ok); the
         * version is length-checked only, so a `"` or `\` in it is exactly
         * the pushed bytes, not this image's. Both escaped the same way
         * every other caller-supplied string reaches a @@ line
         * (lumilang_json_escape(), lumilang_json.h). */
        char esc_id[PLUGINFS_PLUGIN_ID_LEN * 6 + 1];
        char esc_version[PLUGINFS_VERSION_LEN * 6 + 1];
        lumilang_json_escape(esc_id, sizeof(esc_id), installed[i].id);
        lumilang_json_escape(esc_version, sizeof(esc_version), installed[i].version);
        printf("@@PLUGLIST {\"id\":\"%s\",\"version\":\"%s\",\"title\":\"\","
               "\"kind\":\"module\",\"state\":\"installed\",\"origin\":\"pushed\","
               "\"home\":false,\"active\":false,\"stoppable\":false,"
               "\"length\":%u}\n",
               esc_id, esc_version, (unsigned) installed[i].length);
    }
    printf("@@PLUGLIST_END {\"set\":\"%s\",\"count\":%u,\"running\":%u}\n",
           g_plug_set_id, (unsigned) g_plug_count, run);
    fflush(stdout);
}

/* PLUGRM: answered as what it is, rather than as a stop wearing a stronger
 * word. @req PLG-37 @req PLG-12
 *
 * Under PLG-1 a set is resolved and linked at build time, so the code of every
 * plugin in this image is in flash and nothing a runtime does removes it. The
 * removal that is real is a different composed set arriving down the update
 * path, and a verb that quietly did a stop instead would be a device reporting
 * a state it is not in. So this reports the refusal as a record a fleet tool
 * can act on - which set this is, where the plugin came from, and whether it
 * is currently stopped - and `removed` is the field that becomes true the day
 * a plugin is something the panel fetched rather than something the linker
 * placed. It changes nothing on the device on purpose: an operator who wants
 * it out of the running set asks for that in the word that means it.
 */
static void run_plug_rm(void)
{
    const plug_entry_t *e = plug_find(s_plug_id);
    if (!e) {
        reply("@@ERR no plugin with id %s in this set\n", s_plug_id);
        return;
    }
    reply("@@PLUGRM {\"id\":\"%s\",\"origin\":\"%s\",\"removed\":false,"
          "\"stopped\":%s,\"set\":\"%s\",\"why\":\"composed into this image; "
          "removing its code is a different set over the update path\"}\n",
          e->id, plug_origin(e),
          plug_state(e) == PLUG_STOPPED ? "true" : "false", g_plug_set_id);
}

/* PLUGSTART/PLUGSTOP, on the LVGL task. @req PLG-37
 *
 * The runtime answers in esp_err_t and this is where that becomes a sentence.
 * Each refusal is its own line because they are different situations for
 * whoever is driving: a guard that will never lift, a state that already holds,
 * and a plugin that refused to start - and an operator reading one line of a
 * broker's output should not have to look up which. */
static void run_plug_op(void)
{
    portENTER_CRITICAL(&s_deferred_lock);
    int op = s_plug_op;
    s_plug_op = CTRL_PLUG_NONE;
#if PANEL_HAND_PRESS
    bool guest = s_deferred_guest;
#endif
    portEXIT_CRITICAL(&s_deferred_lock);

    const plug_entry_t *e = plug_find(s_plug_id);
    if (!e) {
        printf("@@ERR no plugin with id %s in this set\n", s_plug_id);
        fflush(stdout);
        return;
    }

#if PANEL_HAND_PRESS
    if (guest && !ctrl_guest_plugin(e, op == CTRL_PLUG_START)) {
        printf("@@ERR %s is not an agent's to %s\n", e->id, op == CTRL_PLUG_START ? "start" : "stop");
        fflush(stdout);
        return;
    }
#endif
    esp_err_t err = (op == CTRL_PLUG_START) ? plug_start(e) : plug_stop(e);
#if PANEL_HAND_PRESS
    if (guest && err == ESP_OK) {
        ctrl_guest_ran(e, op == CTRL_PLUG_START);
    }
#endif
    if (err == ESP_ERR_NOT_ALLOWED) {
        printf("@@ERR %s is where this set falls back to: stopping it would "
               "leave the panel with no screen to return to\n", e->id);
    } else if (err == ESP_ERR_INVALID_STATE) {
        printf("@@ERR %s is already %s\n", e->id,
               plug_state_name(plug_state(e)));
    } else if (err != ESP_OK) {
        printf("@@ERR %s refused to start: %s\n", e->id, esp_err_to_name(err));
    }
    fflush(stdout);
}

/* INFO/HEALTH/MEM, one function each, the same "each deferred verb gets its
 * own run_*()" shape run_scroll()/run_plug_op() above already use - called
 * from ctrl_service(), on the LVGL task, never from whichever task armed
 * the flag. deferred_reply(), not reply(): a later line can change s_quiet
 * before this pass runs, and this is still answering the line that armed
 * it. @req CI-11 */

static void run_info(void)
{
    /* The display's own resolution rather than BOARD_LCD_*_RES, which is
     * the bench's geometry written down twice. A board reads its panel out
     * of the probe handover and can be any of five sizes; answering with a
     * constant would make INFO a fact about the source tree. */
    deferred_reply("@@INFO {\"w\":%d,\"h\":%d,\"heap\":%u}\n",
           (int) lv_display_get_horizontal_resolution(NULL),
           (int) lv_display_get_vertical_resolution(NULL),
           (unsigned) esp_get_free_heap_size());
}

/* HEALTH's and the health log's line: a P4 bench line with a fault, PSRAM and the whole nvs object is 973 B
 * (test_control_health.py). @req DEV-27 @req DEV-56 */
#define HEALTH_LINE_MAX 1024

/* That line, taken once, PSRAM first, and kept: off the LVGL task's stack and out of internal .bss. LVGL task only. */
static char *health_line(void)
{
    static char *line;
    if (!line) {
        line = heap_caps_malloc(HEALTH_LINE_MAX, MALLOC_CAP_SPIRAM);
    }
    if (!line) {
        line = heap_caps_malloc(HEALTH_LINE_MAX, MALLOC_CAP_DEFAULT);
    }
    return line;
}

static void run_health(void)
{
    /* The same JSON a periodic publisher sends, from the same function, so
     * a number off a broker and a number off the console cannot disagree.
     * @req DEV-14 */
    char *line = health_line();
    if (line && ctrl_health(line, HEALTH_LINE_MAX)) {
        deferred_reply("@@HEALTH %s\n", line);
    } else {
        deferred_reply("@@ERR health does not fit %d characters\n", line ? HEALTH_LINE_MAX : 0);
    }
}

/* WAKE: an off panel comes back as a key would bring it, never as a touch. @req UI-13 */
static void run_wake(void)
{
    const char *was = wake_present_name(panel_present());
    bool awakened = panel_wake_remote();
    deferred_reply("@@WAKE {\"was\":\"%s\",\"woke\":%s}\n", was, awakened ? "true" : "false");
}

/* @req UI-13. DISPLAY: on, off or the timers, then what the panel now does. */
static void run_display(void)
{
    portENTER_CRITICAL(&s_deferred_lock);
    char op = s_display_op;
    uint32_t a = s_display_a, b = s_display_b;
    portEXIT_CRITICAL(&s_deferred_lock);
    const char *result = "ok";
    if (op == 'n' && !panel_screen_on(a)) {
        result = "refused";   /* the remote wake was not taken */
    } else if (op == 'f') {
        panel_screen_off();
    } else if (op == 't' && !panel_screen_timeouts(a, b)) {
        result = "not stored";   /* the timers are unchanged */
    }
    uint32_t dim_s, off_s, held_s;
    panel_screen_state(&dim_s, &off_s, &held_s);
    const char *state = wake_present_name(panel_present());   /* the machine moved already; the light follows this pass */
    deferred_reply("@@DISPLAY {\"state\":\"%s\",\"dim_s\":%u,\"off_s\":%u,\"held_s\":%u,\"result\":\"%s\"}\n", state,
                   (unsigned) dim_s, (unsigned) off_s, (unsigned) held_s, result);
}

static void run_mem(void)
{
    /* The LVGL pool, not the ESP heap INFO already reports: CAP-1 and UI-15
     * are both about what lumilang.c's widgets cost, which on this target is a
     * slab lv_mem_monitor() owns, not the general allocator. Same field
     * names as host_render.c's own @@MEM, so one number is read the same
     * way whether it came from a QEMU boot or a host render - plus the two
     * node-count budget figures CAP-1's ceiling and CI-6's fit check are
     * actually stated in, which a byte count alone cannot answer for a
     * caller deciding whether to evict. */
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    deferred_reply("@@MEM {\"used\":%u,\"free\":%u,\"max_used\":%u,"
          "\"biggest\":%u,\"total\":%u,\"frag_pct\":%u,\"used_cnt\":%u,"
          "\"max_nodes\":%d,\"fit_nodes\":%d}\n",
          (unsigned) (m.total_size - m.free_size), (unsigned) m.free_size,
          (unsigned) m.max_used, (unsigned) m.free_biggest_size,
          (unsigned) m.total_size, (unsigned) m.frag_pct,
          (unsigned) m.used_cnt,
          lumilang_max_nodes(), lumilang_fit_nodes());
}

/* health_log_cb() (the esp_timer task) only sets the flag; the log runs here, on the LVGL task. */
/* IDF's own tasks, watched once they exist (lwIP's only after the network stack starts). @req DEV-54 */
static void watch_system_stacks(void)
{
#ifdef ESP_PLATFORM
    static bool timer, tcpip;
    TaskHandle_t task;
    if (!timer && (task = xTaskGetHandle("esp_timer"))) {
        plug_stack_watch("timer", task, ESP_TASK_TIMER_STACK);
        timer = true;
    }
    if (!tcpip && ((task = xTaskGetHandle("tcpip")) || (task = xTaskGetHandle("tiT")))) {   /* IDF 6 renamed lwIP's task */
        plug_stack_watch("tcpip", task, ESP_TASK_TCPIP_STACK);
        tcpip = true;
    }
#endif
}

static void log_health_if_due(void)
{
    if (s_health_log_due) {
        s_health_log_due = false;
        watch_system_stacks();
        log_health();
    }
}

/* After the handler that made the read: the click is already processed. */
static void announce_stroke(void)
{
    stroke_note_t note;
    if (stroke_take_note(&note) && !note.quiet) {
        printf("@@%s%s\n", note.name, strcmp(note.name, "TAPEND") ? "" : " press=1 release=1");
        fflush(stdout);
    }
}

/* @req HW-70. ROTATE and MADCTL, parsed on the feeding task and applied on this one: a turn moves LVGL. */
static volatile bool s_orient_pending;
static bool s_orient_change;
static int s_orient_degrees = -1;
static char s_orient_by[12];
static int s_madctl = -1;

/* Every flag ctrl_service() below polls for deferred work, collapsed to one
 * name - split out so growing this list (INFO/HEALTH/MEM's own three joined
 * it together) costs one line here, not three more && terms inline in
 * ctrl_service()'s own early-return guard, where they'd count against its
 * complexity for no reason tied to what the function actually does. */
static bool deferred_work_pending(void)
{
    return s_next_app || s_scroll_pending || s_tree_requested || s_plug_op ||
           s_info_requested || s_health_requested ||
           s_mem_requested || s_wake_requested || s_orient_pending || s_display_requested;
}

/* @req HW-70. Applied, then stored: the confirm hook (board-confirm) takes the commit over once it lands. */
static void run_orient(void)
{
    esp_err_t result = ESP_OK;
    if (s_madctl >= 0) {
        result = panel_orient_madctl((uint8_t) s_madctl);
        printf("@@MADCTL {\"sent\":\"0x%02x\",\"result\":\"%s\"}\n", s_madctl, esp_err_to_name(result));
        s_madctl = -1;
        return;
    }
    if (s_orient_change) {
        result = panel_orient_apply(s_orient_degrees, s_orient_by[0] ? s_orient_by : NULL);
        result = result == ESP_OK ? panel_orient_confirm("control") : result;   /* @req HW-73 */
    }
    board_io_orientation_t now;
    char line[192] = "";
    if (panel_orient_state(&now)) {
        board_io_orientation_line(line, sizeof line, &now);
    }
    printf("@@ROTATE {\"rotation\":%d,\"by\":\"%s\",\"result\":\"%s\",\"refused\":%d,\"line\":\"%s\"}\n",
           line[0] ? now.degrees : -1, line[0] ? now.path : "none", esp_err_to_name(result), panel_orient_refusals(),
           line);
}

static const struct {
    volatile bool *flag;
    void         (*run)(void);
} ANSWERS[] = {
    { &s_info_requested,   run_info   },
    { &s_health_requested, run_health },
    { &s_mem_requested,    run_mem    },
    { &s_wake_requested,   run_wake   },
    { &s_display_requested, run_display },
};

/* The verbs that waited for the UI task, answered where each command came from. */
static void deferred_run(void)
{
    /* Borrowing the feeding task's sink for the length of the deferred work is
     * how a TREE reaches the driver that asked for one. Given back
     * unconditionally, so a sink that outlives its transport cannot capture
     * the LVGL task. */
    char tag[CTRL_TAG_MAX];
    portENTER_CRITICAL(&s_deferred_lock);
    uint32_t generation = s_deferred_generation;
    FILE *sink = s_deferred_sink;
    memcpy(tag, s_deferred_tag, sizeof(tag));
    portEXIT_CRITICAL(&s_deferred_lock);
    bool borrowed = sink && cap_control_replies_borrow(sink);

    if (s_plug_op) {
        run_plug_op();
    }

    if (deferred_take(&s_next_app)) {
        app_show_next();
    }

    if (deferred_take(&s_scroll_pending)) {
        run_scroll();
    }

    if (deferred_take(&s_tree_requested)) {
#if LUMILANG_TREE_DUMP
        lumilang_dump_tree();
#else
        printf("@@ERR TREE: this image is built without the tree dump (PANEL_TREE_DUMP=1 builds one)\n");
#endif
    }

    /* INFO/HEALTH/MEM/WAKE: armed by deferred_verb() below, answered here on the
     * LVGL task. @req CI-11 */
    for (size_t row = 0; row < sizeof(ANSWERS) / sizeof(ANSWERS[0]); row++) {
        if (deferred_take(ANSWERS[row].flag)) {
            ANSWERS[row].run();
        }
    }

    if (s_orient_pending) {
        s_orient_pending = false;
        run_orient();
    }

    if (tag[0]) {
        printf("@@DONE %s\n", tag);
        fflush(stdout);
    }
    if (borrowed) {
        cap_control_replies_give_back();
    }
    portENTER_CRITICAL(&s_deferred_lock);
    if (s_deferred_generation == generation) {
        s_deferred_sink = NULL;
        s_deferred_tag[0] = '\0';
    }
#if PANEL_HAND_PRESS
    s_deferred_guest &= deferred_work_pending();
#endif
    portEXIT_CRITICAL(&s_deferred_lock);
}

void ctrl_service(void)
{
    /* Here rather than in whoever wrote the line, because this is the LVGL
     * task and a plugin's code is not. Nothing that draws may be called from
     * there.
     *
     * Outside every guard, which is a fix that came free with the move: the
     * console strip NET-3 requires was serviced only from the PANEL_SIM branch
     * of this function, so on a board the one window onto what a remote
     * operator is doing never advanced. */
    net_console_service();
    LUMILANG_FRAME_STAMP(LUMILANG_FRAME_SERVICE, 0, NULL);

    sim_control_service();

    announce_stroke();

    log_health_if_due();

    if (deferred_work_pending()) {
        deferred_run();
    }
#if PANEL_HAND_PRESS
    ctrl_guest_service();   /* after the verbs, so that one still waiting when the access ends is ended too */
#endif
}

/* ---------------------------------------------------------------- health
 *
 * A board that has been up for three days is the only thing that can say
 * whether it is leaking, and until now it had no way to say so: ESP_LOG over a
 * UART nobody is holding. This is DEV-12's argument applied to memory rather
 * than to a log. @req DEV-12
 *
 * What is in it, and why each one rather than a list somebody liked:
 *
 * - `heap_min` alongside `heap`. The current free heap bounces with whatever
 *   is on screen, so a sample of it says almost nothing; esp_get_minimum_free_heap_size()
 *   is a monotonic low-water mark and is the thing a slow leak actually moves.
 *   Both are published because the floor is the diagnosis and the current value
 *   is the context that makes it readable.
 * - `heap_big` beside `heap`. Fragmentation and exhaustion are different
 *   failures with different fixes, and this project has already been bitten by
 *   treating them alike - cap_https samples exactly these two at open=begin for
 *   that reason.
 * - `heap_int` beside `heap`, for the same reason one arena over: `heap` is
 *   MALLOC_CAP_DEFAULT, which HW-14 folded 8 MB of PSRAM into, so a board can
 *   read "megabytes free" while the pool a FreeRTOS task stack or an
 *   esp_timer control block actually needs - MALLOC_CAP_INTERNAL, PSRAM
 *   cannot back either - is the one running out. Seen on dlc35010r,
 *   2026-09-03: `esp_timer_create` aborting the whole board from inside
 *   ESP-IDF's own PHY driver, and a composed transport's client task
 *   failing to start, both right as WiFi's post-association buffers peak -
 *   a question `heap` alone cannot answer and `heap_int` might. @req DEV-13
 * - the LVGL pool separately. It is a different arena: lumilang.c's widgets come
 *   out of a slab lv_mem_monitor() owns, not the general allocator, so a leak
 *   there looks nothing like a heap leak and is invisible in the numbers above.
 * - `reset`, and deliberately no reboot counter. esp_reset_reason() costs
 *   nothing, needs no storage and answers a different question - *why* it
 *   restarted, not how often. A count of restarts would have to survive one,
 *   which means an NVS write on every boot, a bench-versus-board divergence in
 *   when NVS is even up, and a "could not read it" value to represent
 *   honestly - all to re-derive something the stream already shows. A
 *   subscriber watching this topic sees `up_ms` drop back to near zero, and
 *   that *is* the reboot. An instrument that writes to flash to rediscover
 *   what is already in its own data is an instrument that has become a
 *   liability. That claim was false until 2026-09-04 and is now true: see
 *   s_started_us at ctrl_init(), and DEV-14, which needed it.
 *
 * - `version` and `target`, first, and they are not metrics. @req DEV-14
 *   This line already said everything about a board except *which board
 *   software it is*, and every reading taken off it was therefore a number
 *   with no image attached: "the heap fell after the update" and "the heap
 *   fell and the update never landed" produced identical evidence. It is
 *   also the keystone of the one-command flash - `tools/otaflash.py` reads
 *   the retained health message to learn which chip to compose for, and
 *   reads it again after the reboot to decide whether the board actually
 *   came back on the image it just sent, rather than merely came back.
 *   `version` is esp_app_desc_t's, which plugc.py writes as
 *   <base>+<set>.<build>, so it names the composition as well as the tree.
 *
 * - `ota_push`, which is not a metric either. @req DEV-14
 *   PROD-BLOCKER. Three words, one field: "absent" when this image carries no
 *   MQTT push receiver at all - which is every image built without
 *   PANEL_MQTT_OTA, and the only thing a production build can say -
 *   "unapproved" when it carries one and this board has not been enrolled as
 *   a deployment target, and "approved" when it has. The middle two come out
 *   of NVS, so this is the board reporting persistent state about itself
 *   rather than a constant the build baked in.
 *
 *   It is here rather than nowhere because the alternative way to find out
 *   whether a board will accept a push is to push to it and read the
 *   refusal, and a fleet of five to ten bench boards is exactly the size
 *   where "which of these did I approve" stops being memorable. It is on
 *   this line rather than on a line of its own because the question is
 *   always asked about a particular board at a particular moment, which is
 *   what this retained message already is. panel_ota_mqtt.c owns the answer,
 *   including in builds where the file compiles to stubs; this file does not
 *   keep a second opinion about it.
 *
 * - `refr`, `poll_gap`, `read_gap` and `flushes`, which are not about memory
 *   at all and are here anyway. @req UI-21
 *   UI-17 already measures them; until now the only way out was one ESP_LOGI
 *   inside the touch task, printed only when a watermark moved and therefore
 *   only while a finger was on the glass, over a UART nobody a room away is
 *   holding. A board could measure its own redraw and had no way to say what
 *   it measured. `refr` is the one that settles an argument about drawing -
 *   open a sheet, scroll it, read the difference - and `flushes` is the one
 *   whose *zero* is the finding, because a panel that is visibly drawing and
 *   has reported no finished transfer is running on the fallback in
 *   panel_display.c's flush(), which is otherwise invisible.
 *
 *   They are on this line rather than behind a `PERF` verb of their own for
 *   the reason `ota_push` gives two paragraphs up: the question is always
 *   asked about a particular board at a particular moment, and that is what
 *   this retained message already is. A second verb would also be a second
 *   thing to publish on a timer before anybody could watch a redraw drift
 *   over an afternoon. Added rather than substituted - every field that was
 *   here is still here, in the same order, because tools/otaflash.py and the
 *   fleet's own subscribers parse this payload - and appended rather than
 *   interpolated, so that a caller whose buffer was sized to yesterday's
 *   payload still gets yesterday's complete line instead of nothing. The
 *   function body says why that distinction is the whole safety of adding a
 *   field to a retained topic.
 *
 *   Monotonic, and nothing resets them - see panel.h. Two reads a scroll
 *   apart are the measurement, exactly as `heap_min` is read on this line.
 *
 * One static buffer, one snprintf, no allocation on this path at all. An
 * instrument for finding a leak must not be able to be the leak.
 */
/* When this image started running, so `up_ms` can mean that. @req DEV-14
 *
 * esp_timer_get_time() is not it, and the difference is the whole reason this
 * exists. On a software restart - which is what an OTA install does - the
 * systimer is not reset: measured 2026-09-04 on the QEMU C3, a panel that had
 * just rebooted into a freshly pushed image reported up_ms 717,400 with
 * esp_reset_reason() ESP_RST_SW, while its own ESP_LOG timestamps had
 * restarted from zero. So the field this file's own comment describes as
 * "up_ms drops back to near zero, and that *is* the reboot" did not drop, and
 * a reboot loop after an update would have been invisible on the one topic
 * whose job is to show it.
 *
 * Taken here rather than at the first health call so that it is the image's
 * start and not the first reader's arrival, and kept as a plain int64 because
 * the correction is a subtraction and not a state machine. */
static int64_t s_started_us;

/* Appends one printf-style field at *at and says whether it fit, leaving *at
 * unchanged if not - the bounds-check ctrl_health()'s own UI-21 comment
 * explains, done once here instead of copied by hand at each field appended
 * to a retained topic's line. @req PLG-41 */
static bool health_append(char *out, size_t size, size_t *at, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(out + *at, size - *at, format, arguments);
    va_end(arguments);
    if (length > 0 && (size_t) length < size - *at) {
        *at += (size_t) length;
        return true;
    }
    return false;
}

/* @req DEV-46. NVS entries and the fullest namespaces, whole or not at all, ahead of the touch fields, which a short buffer loses first. */
static void health_nvs(char *out, size_t size, size_t *at)
{
    bool kept;
    if (panel_nvs_erased(&kept) != ESP_OK) {   /* @req DEV-21 */
        health_append(out, size, at, ",\"nvs_erased\":\"%s\",\"nvs_kept\":%s", esp_err_to_name(panel_nvs_erased(&kept)), kept ? "true" : "false");
    }
    const nvs_usage_t *usage = nvs_usage_read();
    if (!usage) {
        if (panel_nvs_error() != ESP_OK) {   /* @req DEV-21 */
            health_append(out, size, at, ",\"nvs_error\":\"%s\"", esp_err_to_name(panel_nvs_error()));
        }
        return;
    }
    size_t end = *at;
    bool fits = health_append(out, size, &end, ",\"nvs\":{\"used\":%u,\"free\":%u,\"total\":%u,\"ns\":%u,\"top\":{",
                              (unsigned) usage->used, (unsigned) usage->free, (unsigned) usage->total, (unsigned) usage->namespaces);
    for (int rank = 0; fits && rank < NVS_USAGE_TOP && usage->top[rank].entries; rank++) {
        fits = health_append(out, size, &end, "%s\"%s\":%u", rank ? "," : "", usage->top[rank].name,
                             (unsigned) usage->top[rank].entries);
    }
    if (fits && health_append(out, size, &end, "}}")) {
        *at = end;
    }
}

/* @req HW-93. WORKAROUND(esp-idf#19096): the P4's PPA job times of this interval, the stretched runs the guard sent to the CPU, timeouts, recoveries, the back-off, ppa_dead and the IDF version -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
static void health_ppa(char *out, size_t size, size_t *at)
{
#if CONFIG_IDF_TARGET_ESP32P4
    board_io_ppa_stats_t stats;
    board_io_dsi_ppa_stats(&stats);
    if (stats.jobs) {
        health_append(out, size, at, ",\"ppa_jobs\":%u,\"ppa_max_us\":%u,\"ppa_p99_us\":%u", (unsigned) stats.jobs,
                      (unsigned) stats.max_us, (unsigned) stats.p99_us);
    }
    if (stats.jobs || stats.guarded || stats.timeouts || stats.recoveries) {
        health_append(out, size, at, ",\"ppa_guarded\":%u,\"ppa_timeouts\":%u,\"ppa_recoveries\":%u,\"ppa_backoff_ms\":%u,\"ppa_idf\":\"%s\"",
                      (unsigned) stats.guarded, (unsigned) stats.timeouts, (unsigned) stats.recoveries, (unsigned) stats.backoff_ms,
                      esp_get_idf_version());
    }
    if (board_io_dsi_ppa_dead()) {
        health_append(out, size, at, ",\"ppa_dead\":true");
    }
#else
    (void) out, (void) size, (void) at;
#endif
}

/* The identity's state and id, never a secret; absent in an image without the capability. @req SEC-10 */
__attribute__((weak)) const char *cap_ident_state_name(void);
__attribute__((weak)) esp_err_t cap_ident_id(char out[33]);   // namecheck: ok the capability's own function
__attribute__((weak)) esp_err_t cap_ident_mqtt_id(const char *username, char out[33]);   // namecheck: ok the capability's own function

/* @req HW-93. The DSI scan-out's frames, late frames (over 30 ms) and longest gap since the last health; P4 only.
 * @req HW-182. dsi_gate: refreshes that waited for a frame end and the longest wait in us since the last health, waits that ran out since boot. */
static void health_dsi(char *out, size_t size, size_t *at)
{
#if CONFIG_IDF_TARGET_ESP32P4
    board_io_frame_stats_t stats;
    board_io_dsi_frame_stats(&stats);
    if (stats.frames) {
        health_append(out, size, at, ",\"dsi_frames\":%u,\"dsi_late\":%u,\"dsi_gap_max_us\":%u", (unsigned) stats.frames,
                      (unsigned) stats.late, (unsigned) stats.gap_max_us);
        health_append(out, size, at, ",\"dsi_gate\":[%u,%u,%u]", (unsigned) stats.gated, (unsigned) stats.gate_wait_max_us,
                      (unsigned) stats.gate_timeouts);
    }
#else
    (void) out;
    (void) size;
    (void) at;
#endif
}

/* @req HW-75 @req HW-191. The last raw touch point once one was sampled, and the corner a touch test waits on: what says which axis is wrong. */
static void health_touch(char *out, size_t size, size_t *at)
{
    int x, y, strength;
    const char *shown = panel_confirm_shown();
    if (panel_touch_raw(&x, &y, &strength)) {
        health_append(out, size, at, ",\"touch_raw\":[%d,%d]", x, y);
    }
    if (shown) {
        health_append(out, size, at, ",\"touch_shown\":\"%s\"", shown);
    }
}

/* @req DEV-56. The load since this reader's previous line, PSRAM free and lowest, the die's temperature: each only where read. */
static void health_system(char *out, size_t size, size_t *at, bool published)
{
    panel_health_figures_t figures;
    panel_globals_health(&figures, published);
    if (figures.have & PANEL_HEALTH_CPU) {
        health_append(out, size, at, ",\"cpu\":%d", (int) figures.cpu);
    }
    if (figures.have & PANEL_HEALTH_PSRAM) {
        health_append(out, size, at, ",\"psram\":%d,\"psram_min\":%d", (int) figures.psram, (int) figures.psram_min);
    }
    if (figures.have & PANEL_HEALTH_TEMPERATURE) {
        health_append(out, size, at, ",\"temp\":%d", (int) figures.temperature);
    }
}

/* @req DEV-18 @req DEV-27. The presence state and its seconds (`off` is why a pushed document shows nothing); the longest display pass. */
static void health_append_presence(char *out, size_t size, size_t *at)
{
    uint32_t boot_ms, recent_ms;
    display_pass_longest_ms(&boot_ms, &recent_ms);
    health_append(out, size, at, ",\"present\":\"%s\",\"present_s\":%u,\"disp_pass_ms\":[%u,%u]", wake_present_name(panel_present()),
                  (unsigned) panel_present_since_seconds(), (unsigned) boot_ms, (unsigned) recent_ms);
}

#if PANEL_FRAME_FIGURES
/* A host that presents the frames itself says how they reach its screen: appends fields, returns their bytes. */
size_t frame_figures_health(char *out, size_t room);
#endif

/* The over-the-air fields of the health line. */
static void health_ota(char *out, size_t room, size_t *at)
{
    if (panel_ota_rolled_back()[0]) {   /* @req OTA-4: the version the bootloader left behind */
        health_append(out, room, at, ",\"rolled_back\":\"%s\"", panel_ota_rolled_back());
        if (panel_ota_rolled_back_why()[0]) health_append(out, room, at, ",\"rolled_back_why\":\"%s\"", panel_ota_rolled_back_why());
    }
    if (panel_ota_unconfirmed()) health_append(out, room, at, ",\"probation\":true");   /* @req OTA-24: a server's install ends when the image keeps itself */
    if (panel_ota_crash_loop()) health_append(out, room, at, ",\"crash_loop\":true");   /* @req OTA-21: a handover that keeps crashing stays; the page reflashes it */
    if (panel_ota_key()) health_append(out, room, at, ",\"ota_key\":\"%s\"", panel_ota_key());   /* @req DEV-14: otaflash pushes only an image signed by this key */
}

/* The health line; `published`: up/health's, whose cpu counts from the previous up/health. */
static bool health_build(char *out, size_t size, bool published)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    int wrote = snprintf(
        out, size,
        "{\"version\":\"%s\",\"target\":\"%s\",\"ota_push\":\"%s\","
        "\"up_ms\":%lld,\"reset\":%d,"
        "\"heap\":%u,\"heap_min\":%u,\"heap_big\":%u,\"heap_int\":%u,"
        "\"lv_used\":%u,\"lv_free\":%u,\"lv_big\":%u,\"lv_frag_pct\":%u",
        panel_ota_running_version(),
        PANEL_TARGET ? PANEL_TARGET : "",
        panel_ota_mqtt_approval(),
        (long long) ((esp_timer_get_time() - s_started_us) / 1000),
        (int) esp_reset_reason(),
        (unsigned) esp_get_free_heap_size(),
        (unsigned) esp_get_minimum_free_heap_size(),
        (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT),
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned) (m.total_size - m.free_size), (unsigned) m.free_size,
        (unsigned) m.free_biggest_size, (unsigned) m.frag_pct);
    if (wrote <= 0 || (size_t) wrote + 2 > size) {
        return false;
    }
    size_t room = size - 1;   /* @req DEV-12: every append below keeps the closing brace's byte free, so a full line is never cut */

    /* @req UI-21. Every field after the core is appended, not interpolated: a caller whose buffer is short drops the fields that do
     * not fit and still publishes a whole line, which is what keeps a retained topic readable. A failed append leaves a partial
     * field that closing the object at `at` overwrites. */
    panel_perf_t perf;
    panel_perf_read(&perf);
    size_t at = (size_t) wrote;
    /* @req HA-40 - 1 once the clock is synced: what a document's g.time.valid reads. */
    health_append(out, room, &at, ",\"time\":%d", panel_time_state() == PANEL_TIME_SYNCED);
#ifdef ESP_PLATFORM
    char build[13];   /* @req DEV-56: the ELF digest prefix IDF keeps (9 hex by default), which tells two images of one version apart */
    esp_app_get_elf_sha256(build, sizeof(build));
    health_append(out, room, &at, ",\"build\":\"%s\"", build);
#endif
#if PANEL_UPDATE_CHANNEL
    health_append(out, room, &at, ",\"ch\":\"%s\"", panel_ota_channel());   /* @req OTA-18: early, so the announce's short copy holds it */
#endif
    health_ota(out, room, &at);
    health_append(out, room, &at,
                  ",\"refr\":%u,\"poll_gap\":%u,\"read_gap\":%u,\"flushes\":%u",
                  (unsigned) perf.refr_ms, (unsigned) perf.poll_gap_ms,
                  (unsigned) perf.read_gap_ms, (unsigned) perf.flushes);
#if PANEL_FRAME_FIGURES
    at += frame_figures_health(out + at, room - at);
#endif

    /* plug_override: absent-in-substance (an empty string) when nothing is
     * overridden, otherwise the overridden plugin ids and a digest of the
     * bytes each is running, from plug_override_summary() (plug.c). @req
     * PLG-41 */
    char ov[96];
    plug_override_summary(ov, sizeof(ov));
    health_append(out, room, &at, ",\"plug_override\":\"%s\"", ov);
    health_ppa(out, room, &at);
    health_dsi(out, room, &at);
    at += crash_report_health(out + at, room - at);   /* @req DEV-21 */
    if (cap_ident_state_name) {
        health_append(out, room, &at, ",\"ident\":\"%s\"", cap_ident_state_name());
    }

    char opt[8];
    bool next = panel_epd_tri(opt, sizeof opt);
    if (opt[0]) {   /* @req HW-46: the driver that runs, and the one chosen for the next boot */
        health_append(out, room, &at, ",\"epd\":\"%s\",\"epd_next\":\"%s\"", panel_display_epd_palette() ? "tricolour-unconfirmed" : "proven",
                      next ? "tricolour" : "proven");
    }

    /* fg: the id of the app in front, appended by the rule above. @req DEV-18 */
    const plug_entry_t *fg = plug_active();
    health_append(out, room, &at, ",\"fg\":\"%s\"", fg ? fg->id : "");
    /* @req DEV-28. The internal arena's own low-water mark (heap_min folds PSRAM in) and the LVGL pool's peak. */
    health_append(out, room, &at, ",\"heap_int_min\":%u,\"lv_max\":%u",
                  (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned) m.max_used);
    health_system(out, room, &at, published);
    health_append_presence(out, room, &at);
    health_nvs(out, room, &at);
    uint32_t dim_s, off_s, held_s;
    panel_screen_state(&dim_s, &off_s, &held_s);   /* @req UI-13: a server offers DISPLAY where this is; after NVS's figures */
    health_append(out, room, &at, ",\"timeouts\":[%u,%u,%u]", (unsigned) dim_s, (unsigned) off_s, (unsigned) held_s);
    health_touch(out, room, &at);   /* only after a touch: the NVS figures stay ahead of it when the buffer is short */

    out[at++] = '}';
    out[at] = '\0';
    return true;
}

bool ctrl_health(char *out, size_t size) { return health_build(out, size, false); }   // namecheck: ok the ctrl_ family this file exports

bool ctrl_health_published(char *out, size_t size) { return health_build(out, size, true); }   // namecheck: ok the ctrl_ family this file exports

/* @req UI-90. The touch figures, recomputed and said on the console beside
 * the health line, in its buffer, when they changed. On the LVGL task, so the
 * touch task does no report work; a hash, not a copy, remembers the last. */
static __attribute__((noinline)) void input_log(char *line, size_t n)
{
    static uint32_t seen;
    panel_input_report();
    if (!ctrl_input(line, n)) {
        return;
    }
    uint32_t h = 2166136261u;   /* FNV-1a */
    for (const char *c = line; *c; c++) {
        h = (h ^ (uint8_t) *c) * 16777619u;
    }
    if (h != seen) {
        seen = h;
        ESP_LOGI(TAG, "input (UI-90, ms unless named, as on up/input): %s", line);
    }
}

/* The health line and the touch figures, every CTRL_HEALTH_LOG_MS, on the
 * LVGL task (ctrl_service). Out of line: tools/stackbound.py bounds it. */
static __attribute__((noinline)) void log_health(void)
{
    /* The whole health line must fit: a field past the end is dropped, and this line is the one up/log carries. @req DEV-14 @req UI-21 @req DEV-18 */
    size_t room = 544;   /* the line up/log carries, with a fault and disp_pass_ms, measured at 479 on the c3 */
    char *line = health_line();
    if (!line) {
        return;
    }
    if (ctrl_health(line, room)) {
        ESP_LOGI(TAG, "%s", line);
    }
    input_log(line, room);
}

/* @req UI-90. Keys, ms unless named (panel.h's panel_input_t says more):
 *   lat50 lat95 latmax latn   touch sample to glass, last latn moves
 *   st_read st_write st_wait st_draw   stage means: to read, to written,
 *                       to refresh start, to last transfer done
 *   poll50 poll95 read50 read95   sample and read gaps, 30 s
 *   mv_s wr_s           drag moves and writes per second of drag
 *   drefr dshown        refreshes during drags; those drawing a new value
 *   cost50 cost95       us per drag write
 *   stk_touch stk_ui    stack bytes free: touch, LVGL
 *   stk                 [used, size] per watched stack (@req DEV-54) */
bool ctrl_input(char *out, size_t n)
{
    panel_input_t in;
    panel_input_read(&in);
    int w = snprintf(out, n,
        "{\"lat50\":%u,\"lat95\":%u,\"latmax\":%u,\"latn\":%u,"
        "\"st_read\":%u,\"st_write\":%u,\"st_wait\":%u,\"st_draw\":%u,"
        "\"poll50\":%u,\"poll95\":%u,\"read50\":%u,\"read95\":%u,"
        "\"mv_s\":%u,\"wr_s\":%u,\"drefr\":%u,\"dshown\":%u,"
        "\"cost50\":%u,\"cost95\":%u,\"stk_touch\":%u,\"stk_ui\":%u,",
        in.lat_p50, in.lat_p95, in.lat_max, in.lat_n,
        in.st_read, in.st_write, in.st_wait, in.st_draw,
        in.poll_p50, in.poll_p95, in.read_p50, in.read_p95,
        in.moves_s, in.writes_s, in.drag_refr, in.drag_shown,
        in.cost_p50, in.cost_p95, in.stk_touch, in.stk_ui);
    if (w <= 0 || (size_t) w >= n || !plug_stack_json(out + w, n - (size_t) w)) {
        return false;
    }
    w += (int) strlen(out + w);
    if ((size_t) w + 1 >= n) {
        return false;
    }
    out[w] = '}';
    out[w + 1] = '\0';
    return true;
}

/* @req DEV-32 @req DEV-51 @req DEV-67: every sensor's readings, one object */
bool ctrl_env(char *out, size_t n)
{
    return reading_env_json(out, n);
}

/* @req DEV-47 */
int ctrl_backlight(void)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    return panel_backlight_level();
}

bool ctrl_backlight_set(int level)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    return panel_backlight_ask(level);
}

/* @req DEV-42 */
bool control_outputs_document(char *out, size_t size)
{
    return panel_outputs_json(out, size);
}

void outputs_watcher_set(void (*watcher)(void))
{
    panel_outputs_watch(watcher);
}

bool control_output_command(const char *name, const char *json, bool retained)
{
    return panel_outputs_apply(name, json, retained);
}

/* What the glass shows: an e-paper panel is 1-bit whatever LVGL draws in. @req DEV-18 @req DEV-28 */
static const char *color_name(lv_color_format_t cf)
{
    if (panel_display_is_epd()) {
        return "mono";
    }
    switch (cf) {
    case LV_COLOR_FORMAT_RGB565:
    case LV_COLOR_FORMAT_RGB565_SWAPPED:
        return "rgb565";
    case LV_COLOR_FORMAT_I1:
        return "mono";
    default:
        return "other";
    }
}

bool ctrl_display(char *out, size_t n)
{
    lv_display_t *d = lv_display_get_default();
    int width, height;   /* document pixels, which a server lays out in: half the glass's on a 2x panel @req APP-3 */
    if (!d || !lumilang_display_size(&width, &height)) {
        return false;
    }
    char classes[64];   /* lumilang_report_t's `classes` @req DEV-25 */
    if (!lumilang_display_classes(classes, sizeof(classes))) classes[0] = '\0';
    return (size_t) snprintf(out, n,
                 "{\"w\":%d,\"h\":%d,\"dpi\":%d,\"shape\":\"%s\","
                 "\"touch\":%s,\"color\":\"%s\"%s%s%s}",
                 width, height, lumilang_screen().dpi, lumilang_screen().shape,
                 lumilang_pointer_reads(0) ? "true" : "false",
                 panel_display_epd_palette() ?: color_name(lv_display_get_color_format(d)),   /* HW-46: a palette's ink set */
                 classes[0] ? ",\"classes\":\"" : "", classes, classes[0] ? "\"" : "") < n;
}

/* HW-58's ports and the capabilities that lend them, and cap_ble; weak, so an image without one announces none of it. */
__attribute__((weak)) int panel_ports_count(char kind);
__attribute__((weak)) const char *cap_i2c_error_name(int32_t code);
__attribute__((weak)) const char *cap_uart_error_name(int32_t code);
__attribute__((weak)) const char *cap_ble_error_name(int32_t code);
__attribute__((weak)) bool cap_python_lend_network(const uint8_t digest[32]);

static bool port_lent(bool carried, char kind) { return carried && panel_ports_count && panel_ports_count(kind) > 0; }


/* The LumiLang features; `i2c`/`uart` where the image carries the capability and the board lends one; `ble` where the
 * image carries cap_ble (plugc composes it only on a chip with a radio); `bundle` and `doc_bundle` where it opens
 * bundles; `python-net` where `python` is announced and the image carries the session worker. Sized to the list in
 * hand, so no entry is cut; without the room the extras are left out, and said. @req DEV-18 @req HW-58 @req PLG-109 @req PLG-124 */
const char *ctrl_caps(void)
{
    static char *caps;
    static size_t room;
    const char *lumilang = lumilang_capabilities();
    size_t length = strlen(lumilang);
    char tail[sizeof(",\"i2c\",\"uart\",\"ble\",\"bundle\",\"doc_bundle\",\"python-net\"")];
    bool python_network = cap_python_lend_network && strstr(lumilang, "\"python\"");
    snprintf(tail, sizeof tail, "%s%s%s%s%s", port_lent(cap_i2c_error_name != NULL, 'i') ? ",\"i2c\"" : "",
             port_lent(cap_uart_error_name != NULL, 'u') ? ",\"uart\"" : "", cap_ble_error_name ? ",\"ble\"" : "",
             PLUG_BUNDLE_OPENS ? ",\"bundle\",\"doc_bundle\"" : "",   /* PLG-126 apps, FMT-34 documents */
             python_network ? ",\"python-net\"" : "");
    if (!tail[0] || length < 2) return lumilang;
    size_t needed = length + sizeof tail;   /* the longest tail, its NUL included */
    if (needed > room) {
        char *grown = malloc(needed);   /* the old buffer is kept: another task may still read it */
        if (!grown) {
            ESP_LOGW(TAG, "announce: no %u B for i2c/uart/ble/python-net, left out", (unsigned) needed);
            return lumilang;
        }
        caps = grown;
        room = needed;
    }
    snprintf(caps, room, "%.*s%s]", (int) length - 1, lumilang, length > 2 ? tail : tail + 1);   /* "[]": no comma */
    return caps;
}

bool ctrl_board(char *out, size_t n)
{
    panel_config_t c;
    return panel_config_load(&c) == ESP_OK && c.id[0] &&
           (size_t) snprintf(out, n, "%s", c.id) < n;
}

/* LVGL's colour format, by the name up/device uses. */
static const char *render_name(lv_color_format_t cf)
{
    switch (cf) {
    case LV_COLOR_FORMAT_RGB565:         return "rgb565";
    case LV_COLOR_FORMAT_RGB565_SWAPPED: return "rgb565s";
    case LV_COLOR_FORMAT_L8:             return "l8";
    case LV_COLOR_FORMAT_I1:             return "i1";
    case LV_COLOR_FORMAT_RGB888:         return "rgb888";
    default:                             return "other";
    }
}

/* Chip and memory as the silicon reports them: the JEDEC flash size, the
 * PSRAM that initialised (and so the mode it answered in), the eFuse's
 * embedded-package bits. Zero on the host tier. @req DEV-28 */
static void chip_facts(device_info_t *d)
{
    d->target = PANEL_TARGET ? PANEL_TARGET : "host";
#ifdef ESP_PLATFORM
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    d->rev = ci.revision;
    d->cores = ci.cores;
    d->flash_emb = ci.features & CHIP_FEATURE_EMB_FLASH;
    d->psram_emb = ci.features & CHIP_FEATURE_EMB_PSRAM;
    d->mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    d->idf = esp_get_idf_version();
    uint32_t flash = 0;
    if (esp_flash_get_physical_size(NULL, &flash) != ESP_OK && esp_flash_get_size(NULL, &flash) != ESP_OK) {
        flash = 0;   /* the JEDEC id, else the image header's size */
    }
    d->flash_kb = flash / 1024;
#if CONFIG_SPIRAM
    if (esp_psram_is_initialized()) {
        d->psram_kb = (unsigned) (esp_psram_get_size() / 1024);
#if CONFIG_SPIRAM_MODE_OCT
        d->psram = "octal";
#elif CONFIG_SPIRAM_MODE_HEX
        d->psram = "hex";
#else
        d->psram = "quad";
#endif
    }
#endif
#endif
}

/* @req HW-133. The e-paper's bring-up check as JSON in `out`, or NULL off e-paper. */
static const char *epd_check_text(char *out, size_t size)
{
    epd_check_t checked;
    return panel_display_epd_check(&checked) && epd_check_json(&checked, out, size) > 0 ? out : NULL;
}

/* up/device: what this panel is made of, static after boot. UI task (reads
 * LVGL); one panel_config_load(). @req DEV-28 */
bool ctrl_device(char *out, size_t n)
{
    device_info_t d = {0};
    chip_facts(&d);
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    d.pool_kb = (unsigned) (m.total_size / 1024);

    panel_display_desc_t desc = {0};
    panel_display_describe(&desc);
    d.ctrl = desc.ctrl;
    d.bus = desc.bus;
    d.wire = desc.wire;
    d.bits = desc.bits;
    d.buf = desc.buf;
    d.buf_mem = desc.buf_mem;
    d.bufs = desc.bufs;
    d.buf_lines = desc.buf_lines;
    d.epd = panel_display_is_epd();
    d.epd_partials = desc.epd_partials;
    char epd_json[EPD_CHECK_JSON_MAX];
    d.epd_check = epd_check_text(epd_json, sizeof(epd_json));
    d.pixel_by = desc.pixel_by;   /* @req HW-95 */
    d.pixel_why = desc.pixel_why;
    d.dsi_copy = desc.dsi_copy;   /* @req HW-93 */
    d.rgb_bb = desc.rgb_bb;

    lv_display_t *disp = lv_display_get_default();
    if (disp) {
        d.w = (int) lv_display_get_horizontal_resolution(disp);
        d.h = (int) lv_display_get_vertical_resolution(disp);
        d.render = render_name(lv_display_get_color_format(disp));
    }
    d.touch = lumilang_pointer_reads(0);
    d.dpi = lumilang_screen().dpi;
    d.shape = lumilang_screen().shape;
    d.inset = lumilang_screen().safe_inset;
    board_io_orientation_t orientation;
    if (panel_orient_state(&orientation)) {   /* @req HW-70 */
        d.rotation = orientation.degrees;
        d.rotate_by = orientation.path;
        d.rotate_set = panel_orient_choice();
        d.rotate_why = panel_orient_why();
        panel_orient_modes(d.rotate_modes, sizeof d.rotate_modes);
    }

#if PANEL_SIM
    d.cfg = "bench";
    d.tctrl = "virtual";
    d.bl_pin = panel_backlight_dims();   /* the bench has a pin only when built to dim */
#else
    panel_config_t c;
    bool stored = panel_config_load(&c) == ESP_OK;
    d.board = stored ? c.id : NULL;
    d.cfg = !stored ? "none" : c.src[0] ? c.src : "stored";
    d.bgr = c.bgr;
    d.swap_bytes = c.swap_bytes;
    d.invert = c.invert;
    d.swap_xy = c.swap_xy;
    d.mirror_x = c.mirror_x;
    d.mirror_y = c.mirror_y;
    d.diag_mm = c.diagonal_mm;
    d.w_mm = c.width_mm;
    d.h_mm = c.height_mm;
    d.pixel_aspect = c.pixel_aspect;
    d.pclk_hz = c.bus == PANEL_BUS_RGB || c.bus == PANEL_BUS_DSI ? c.rgb.pclk_hz : 0;
    d.rgb_rst = c.rgb.restart_vsync;
    d.tctrl = c.touch_sda >= 0 ? c.touch_controller : NULL;
    d.backlight_command = board_io_backlight_emissive(board_io_panel_kind(c.controller));   /* @req HW-198 */
    d.bl_pin = panel_darkens(&c) || d.backlight_command;
#endif
    d.bl_dim = panel_backlight_dims();   /* @req HW-180 */
    char loader[32], loader_version[32];
    if (panel_chain_loader(loader, loader_version)) {   /* @req OTA-15 */
        d.loader = loader;
        d.loader_version = loader_version;
    }
    if (device_info_json(&d, out, n)) {
        return true;
    }
    static bool said;
    if (!said) {
        said = true;
        ESP_LOGW(TAG, "up/device does not fit %u B - not published", (unsigned) n);
    }
    return false;
}

/* The same line, said on the console whether or not anyone asked HEALTH and
 * whether or not MQTT is even composed in. @req DEV-12 @req DEV-13
 *
 * DEV-12's own reasoning above already named the gap this closes: "a board
 * that has been up for three days is the only thing that can say whether it
 * is leaking, and until now it had no way to say so". HEALTH and up/health
 * both answer only when asked; this is what makes the answer show up in a
 * boot log nobody had to request in advance - which is exactly the log a
 * crash review reads after the fact, as it did for the internal-RAM
 * hypothesis behind the CONFIG_ESP_PHY_DISABLE_PLL_TRACK note in
 * sdkconfig.defaults. One esp_timer, created once here at boot before
 * anything is under memory pressure, same as tap_release and swipe_step
 * above it. */
#ifndef CTRL_HEALTH_LOG_MS
#define CTRL_HEALTH_LOG_MS (30 * 1000)
#endif
static esp_timer_handle_t s_health_log_timer;

/* esp_timer_create() below names no dispatch_method, so this runs on
 * ESP-IDF's own esp_timer service task - a task of its own, not the LVGL
 * one. lv_mem_monitor() (inside ctrl_health()) walks LVGL's pool with no
 * lock, the same way every other lv_* call in this file would if it were
 * reached off the LVGL task; every verb that reaches one already defers to
 * ctrl_service() for exactly that reason (see SCROLL's comment above
 * s_scroll_pending: "LVGL is not thread-safe from there"). This callback
 * used to call ctrl_health() straight from here - the one lv_* call site
 * in the file that did not follow that rule.
 *
 * hypothesis: issue #383 (Guru Meditation, Load access fault inside
 * tlsf_walk_pool, ~30-90s after boot) is this - an esp_timer-task walk of
 * the tlsf pool racing the LVGL task's own concurrent alloc/free. Not
 * confirmed by a reproduced crash + addr2line: an idle QEMU boot of the
 * affected plugin set and one driven with continuous face-swipe churn (to
 * force LVGL-side alloc/free during the walk) both ran 5+ minutes past the
 * reported window with no crash in this lab session. Landing on the
 * strength of the violation itself - it is real regardless of whether it
 * is #383's cause, since it matches this file's own documented rule
 * exactly - not on a confirmed repro. @req DEV-14 */
static void health_log_cb(void *arg)
{
    (void) arg;
    s_health_log_due = true;
}

/* ---------- command parsing ---------- */

/* Hand this line's tag and reply sink to the LVGL task, so a verb that runs
 * there answers where the command came from.
 *
 * The flag the verb waits on is armed in the same section as the sink and whose line it was: the LVGL task polls the flags every
 * pass, and one armed first is answered to a console nobody reads (a PLUGSTOP over a broker, about a third of the time). @req LAB-13 */
static void defer(volatile bool *flag, int plug_op)
{
    FILE *sink = cap_control_sink();
    bool quiet = s_quiet;
    portENTER_CRITICAL(&s_deferred_lock);
    s_deferred_sink = sink;
    memcpy(s_deferred_tag, s_tag, sizeof(s_deferred_tag));
    s_deferred_generation++;
    s_deferred_quiet = quiet;
#if PANEL_HAND_PRESS
    s_deferred_guest |= s_guest;
#endif
    if (flag) {
        *flag = true;
    } else {
        s_plug_op = plug_op;
    }
    portEXIT_CRITICAL(&s_deferred_lock);
    s_tag[0] = '\0';    /* the bracket closes in ctrl_service(), not here */
}

/* The verbs that take no argument and are answered on the UI task; no word may be a prefix of another. TREE replies
 * nothing before its dump. @req LAB-13 */
static const struct {
    const char   *word;
    size_t        n;
    volatile bool *flag;
    const char   *ok;
} DEFERRED_VERBS[] = {
    /* Apps are opened and closed, so the harness needs a way to open the next
     * one and check that the screen changed hands completely. */
    { "NEXTAPP",  7, &s_next_app,       "@@OK NEXTAPP\n"  },
    { "TREE",     4, &s_tree_requested, NULL              },
    /* INFO/HEALTH/MEM: each verb's answer IS the data, the same shape as
     * TREE, not a generic ack - the actual lv_* call happens in
     * ctrl_service() on the LVGL task. @req CI-11 */
    { "INFO",     4, &s_info_requested,   NULL            },
    { "HEALTH",   6, &s_health_requested, NULL            },
    { "MEM",      3, &s_mem_requested,    NULL            },
    { "WAKE",     4, &s_wake_requested,   NULL            },
};

static bool deferred_verb(const char *line)
{
    for (size_t i = 0; i < sizeof(DEFERRED_VERBS) / sizeof(DEFERRED_VERBS[0]); i++) {
        if (strncmp(line, DEFERRED_VERBS[i].word, DEFERRED_VERBS[i].n)) continue;
        if (DEFERRED_VERBS[i].ok) reply("%s", DEFERRED_VERBS[i].ok);
        defer(DEFERRED_VERBS[i].flag, CTRL_PLUG_NONE);
        return true;
    }
    return false;
}

#if defined(CONFIG_HEAP_TRACING_STANDALONE) && CONFIG_HEAP_TRACING_STANDALONE
/* HEAPTRACE — the verb behind `tools/heaptrace.py`. @req MEA-2
 *
 * It is a verb in this file rather than a file of its own for one mechanical
 * reason: `panel/main/CMakeLists.txt` says the host harness reads PANEL_SRCS
 * to decide what the OS tier compiles, so a new source file would have joined
 * a tier that has no ESP-IDF heap in it at all. Everything here is behind the
 * Kconfig symbol only `panel/sdkconfig.heaptrace` sets, so a shipped image
 * carries no record buffer, no verb and no branch.
 *
 * Why the buffer is taken before the window opens rather than declared
 * statically: static would be internal RAM in every tracing build whatever
 * the window is, and the count that fits is a property of the run - a boot
 * window and a bracket around one render want very different numbers. Taking
 * it while tracing is stopped also keeps the instrument out of its own trace.
 *
 * The record buffer is what makes this instrument fail quietly if nobody
 * looks: when it fills, ESP-IDF drops records and sets a flag, and a dump of
 * a full buffer looks exactly like a dump of a complete one. So SUMMARY
 * reports `capacity`, `high_water` and `overflowed`, and heaptrace.py refuses
 * to rank a trace that overflowed. What the addresses in a dump mean, and why
 * a RISC-V target without a frame pointer records a frame pointer instead of
 * a return address, is in `tools/heaptrace.py`'s header and in
 * MEA-2 - not here, where it would outlive its
 * truth. */
#ifndef PANEL_HEAPTRACE_RECORDS
#define PANEL_HEAPTRACE_RECORDS 384
#endif

static heap_trace_record_t *s_ht_buf;
static size_t s_ht_records;
static size_t s_ht_free_at_open;

static bool heaptrace_arm(size_t n, heap_trace_mode_t mode)
{
    if (n == 0) {
        n = PANEL_HEAPTRACE_RECORDS;
    }
    /* The new buffer before the old trace is touched, and not the other way
     * round. Tearing the trace down first and then failing to allocate leaves
     * ESP-IDF's record list pointing into memory that has been freed, and a
     * dump of it prints whatever is still lying there - which is a trace that
     * looks fine. Asked for more records than the largest free block, this
     * refuses and the window that was already open keeps running. */
    heap_trace_record_t *buf =
        heap_caps_malloc(n * sizeof(heap_trace_record_t),
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return false;
    }
    heap_trace_stop();
    heap_trace_init_standalone(NULL, 0);
    free(s_ht_buf);
    s_ht_buf = buf;
    if (heap_trace_init_standalone(s_ht_buf, n) != ESP_OK) {
        free(s_ht_buf);
        s_ht_buf = NULL;
        s_ht_records = 0;
        return false;
    }
    s_ht_records = n;
    s_ht_free_at_open = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (heap_trace_start(mode) != ESP_OK) {
        return false;
    }
    return true;
}

static void heaptrace_state(const char *state)
{
    /* The image's own identity, beside the numbers rather than in a boot
     * banner. A dump symbolised against the wrong ELF gives plausible file
     * names and line numbers and no error at all, so the report has to be
     * able to refuse - and it can only refuse if the identity travels with
     * the dump. `esp_app_get_elf_sha256()` returns the same digest the boot
     * banner prints, which means this works where a banner cannot: over a
     * transport, on a board that was not watched from reset. */
    char sha[17] = {0};
    esp_app_get_elf_sha256(sha, sizeof(sha));
    printf("@@HEAPTRACE {\"state\":\"%s\",\"elf_sha256\":\"%s\","
           "\"records\":%u,\"rec_bytes\":%u,"
           "\"buf_bytes\":%u,\"depth\":%d,\"free_at_open\":%u,\"free\":%u,"
           "\"largest_free\":%u}\n",
           state, sha, (unsigned) s_ht_records,
           (unsigned) sizeof(heap_trace_record_t),
           (unsigned) (s_ht_records * sizeof(heap_trace_record_t)),
           CONFIG_HEAP_TRACING_STACK_DEPTH,
           (unsigned) s_ht_free_at_open,
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    fflush(stdout);
}

void ctrl_heaptrace_boot(void)
{
    if (!heaptrace_arm(0, HEAP_TRACE_LEAKS)) {
        ESP_LOGE(TAG, "heap trace did not arm at boot: %u records would not fit",
                 (unsigned) PANEL_HEAPTRACE_RECORDS);
        printf("@@HEAPTRACE {\"state\":\"refused\",\"where\":\"app_main\"}\n");
        fflush(stdout);
        return;
    }
    heaptrace_state("armed");
}

static void heaptrace_verb(const char *arg)
{
    while (*arg == ' ') {
        arg++;
    }
    if (strncmp(arg, "START", 5) == 0) {
        char *end = NULL;
        size_t n = (size_t) strtoul(arg + 5, &end, 10);
        const char *p = end ? end : arg + 5;
        while (*p == ' ') {
            p++;
        }
        heap_trace_mode_t mode = (strncasecmp(p, "ALL", 3) == 0)
                                 ? HEAP_TRACE_ALL : HEAP_TRACE_LEAKS;
        if (!heaptrace_arm(n, mode)) {
            reply("@@ERR heap trace could not arm: %u records is %u bytes and "
                  "the largest free internal block is %u\n",
                  (unsigned) (n ? n : PANEL_HEAPTRACE_RECORDS),
                  (unsigned) ((n ? n : PANEL_HEAPTRACE_RECORDS)
                              * sizeof(heap_trace_record_t)),
                  (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            return;
        }
        heaptrace_state(mode == HEAP_TRACE_ALL ? "started-all" : "started-leaks");
    } else if (strncmp(arg, "STOP", 4) == 0) {
        esp_err_t err = heap_trace_stop();
        if (err != ESP_OK) {
            reply("@@ERR heap trace was not running: %s\n", esp_err_to_name(err));
            return;
        }
        heaptrace_state("stopped");
    } else if (strncmp(arg, "SUMMARY", 7) == 0) {
        heap_trace_summary_t s;
        if (heap_trace_summary(&s) != ESP_OK) {
            reply("@@ERR heap trace was never initialised\n");
            return;
        }
        char sha[17] = {0};
        esp_app_get_elf_sha256(sha, sizeof(sha));
        reply("@@HEAPTRACE {\"state\":\"summary\",\"elf_sha256\":\"%s\","
              "\"mode\":\"%s\","
              "\"count\":%u,\"capacity\":%u,\"high_water\":%u,"
              "\"overflowed\":%s,\"allocations\":%u,\"frees\":%u,"
              "\"depth\":%d,\"free_at_open\":%u,\"free\":%u,"
              "\"largest_free\":%u,\"min_free\":%u}\n",
              sha, s.mode == HEAP_TRACE_ALL ? "all" : "leaks",
              (unsigned) s.count, (unsigned) s.capacity,
              (unsigned) s.high_water_mark,
              s.has_overflowed ? "true" : "false",
              (unsigned) s.total_allocations, (unsigned) s.total_frees,
              CONFIG_HEAP_TRACING_STACK_DEPTH,
              (unsigned) s_ht_free_at_open,
              (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
              (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
              (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    } else if (strncmp(arg, "DUMP", 4) == 0) {
        /* heap_trace_dump() writes through esp_rom_printf, which does not go
         * through stdout's buffer, so the brackets have to be flushed on both
         * sides or they arrive on the wrong side of the records they bracket. */
        fflush(stdout);
        printf("@@HEAPTRACE_DUMP begin\n");
        fflush(stdout);
        heap_trace_dump();
        printf("@@HEAPTRACE_DUMP end\n");
        fflush(stdout);
    } else {
        reply("@@ERR HEAPTRACE takes START [records] [ALL|LEAKS], STOP, "
              "SUMMARY or DUMP\n");
    }
}
#endif /* CONFIG_HEAP_TRACING_STANDALONE */

/* ------------------------------------------------------------- RESTART
 *
 * The one verb that ends the conversation. @req OTA-6
 *
 * A panel on a wall had no remote reboot. `restart` exists on the serial
 * setup console (panel_setup.c) and reaches only somebody already holding the
 * board, so the only thing that rebooted a panel from a distance was
 * committing an OTA install - flashing an image to achieve a reset. This is
 * that reset, on the channel every tier already speaks, with three things
 * around it that the console's one-word `restart` does not need and this
 * does.
 *
 * 1. It names the board. The precedent is tools/otaflash.py and
 *    panel_ota_mqtt.c's do_approve(), which take the board's own id "so a
 *    mistyped device id enrols nobody instead of enrolling somebody else" -
 *    and the same argument is stronger here, because the only thing deciding
 *    which panel a command reaches is an id typed into a topic. A typo in
 *    `disp/<id>/dn/ctrl` is not an error anybody sees: it lands on another
 *    panel, which would have rebooted on the strength of one word. Naming
 *    the board turns that into a refusal on the wrong panel's up/ctrl, which
 *    is a thing a person reads. The refusal says which board it reached, for
 *    the reason do_approve() does: an operator who can address this topic
 *    already knows the name, so withholding it buys nothing and costs a
 *    round trip.
 *
 * 2. It refuses while the running image is on probation. A reset in that
 *    state is not a reboot - the bootloader boots the slot this image
 *    replaced, and the image running now is gone (OTA-1, OTA-4). So a plain
 *    reboot verb is also a remote *rollback* trigger, and a board rolled
 *    back by accident is the class of incident whose recovery needs somebody
 *    physically present. panel_ota_unconfirmed() is the same predicate
 *    panel_ota_confirm() cancels, asked rather than duplicated.
 *
 * 3. The override is a sentence, not a flag, and it is the same sentence
 *    tools/otaflash.py uses for the same hazard from the other direction (an
 *    install that strands a board, against a reboot that strands one). It is
 *    not a way to skip the check; it is a way to accept it, so the reply
 *    still says what is being given up.
 *
 * The acknowledgement goes out first and is flushed, and then this task
 * waits before esp_restart(). panel_setup.c's `restart` waits 100 ms, which
 * is a UART's worth: the bytes are already in a FIFO the CPU is draining.
 * A reply over MQTT has to reach a broker across a radio that the reset
 * turns off, and 100 ms was never sized for that. The figure here is 1500 ms
 * and it is not invented - it is the one this tree already restarts on after
 * answering over this same broker, in panel_ota.c ("installed - restarting")
 * and panel_ota_mqtt.c ("installed ... restarting into it, on probation"),
 * both of which say "let the publish and the log drain" and both of which
 * are the paths tools/otaflash.py waits on and reads. Against a round trip
 * LAB-13 measured at 10-30 ms over the broker, it is roughly fifty times the
 * observed cost of getting a line out. A reboot whose acknowledgement never
 * arrives is indistinguishable from a crash, and this is the one verb where
 * nothing can be asked afterwards.
 *
 * It waits on the feeding task rather than arming a timer and returning,
 * which is panel_setup.c's shape and, more to the point, is what the two
 * install paths above already do from inside esp-mqtt's own callback. The
 * reply is a QoS 0 publish and the sink is unbuffered
 * (cap_control_replies_to), so it is written on the way through rather than
 * queued for a task that is about to stop being scheduled.
 */
#define RESTART_SETTLE_MS 1500
#define RESTART_OVERRIDE  "I-CAN-POWER-CYCLE-THIS-BOARD"

/* Who this board is, to somebody about to reboot it: its ident id, the word topics are built from (DEV-40), asked each
 * time since the key may be made after boot. An image without the capability has no topics, so its console's own name
 * (the stored configuration id) stands in; with the capability and no key yet there is no name. */
#ifndef PANEL_MQTT_USER
#define PANEL_MQTT_USER ""
#endif
static char s_board_name[40];

static bool resolve_board_name(void)
{
    if (cap_ident_mqtt_id) {
        if (cap_ident_mqtt_id(PANEL_MQTT_USER, s_board_name) == ESP_OK) {
            return true;
        }
        s_board_name[0] = '\0';
        return false;
    }
    panel_config_t c;
    panel_config_load(&c);
    snprintf(s_board_name, sizeof(s_board_name), "%s", c.id);
    return true;
}

/* An image without the capability resolved its name at ctrl_init(), where the stack is not the command task's. */
static bool board_named(void)
{
    return cap_ident_mqtt_id ? resolve_board_name() : s_board_name[0] != '\0';
}

/* Everything RESTART says, said whether or not the line was quiet.
 *
 * "!" exists so the VNC bridge's 20 ms MOVE flood does not bury the log, and
 * a silenced acknowledgement there costs nothing. Silencing this one would
 * produce a board that reboots and never says why, which is the exact
 * signature of the crash a reader would otherwise be hunting. */
static void restart_say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static void restart_verb(const char *args)
{
    if (!board_named()) {
        restart_say("@@ERR RESTART needs the panel's identity, which is not made yet. Nothing was restarted.\n");
        return;
    }
    while (*args == ' ') {
        args++;
    }
    /* %39s stops at whitespace, so a trailing newline or a stray space from
     * somebody publishing by hand from a shell is not part of the word -
     * do_approve() trims for the same reason and this is the same hand.
     *
     * Three words are read where the verb takes two, and the third is a
     * refusal rather than something ignored. A parser that stopped at two
     * would accept `RESTART <id> <override> and-anything-at-all`, which
     * makes the override a prefix somebody can arrive at by pasting rather
     * than a sentence they had to mean - and this is the verb where the
     * cost of a line that was not read as written is a rollback. Found by
     * Copilot on #221. */
    char given[40] = "";
    char rest[40] = "";
    char extra[40] = "";
    sscanf(args, "%39s %39s %39s", given, rest, extra);

    if (!given[0]) {
        restart_say("@@ERR RESTART names the board it reboots, and nothing "
                    "else reboots it: RESTART %s\n", s_board_name);
        return;
    }
    if (strcmp(given, s_board_name) != 0) {
        restart_say("@@ERR RESTART names the board it reboots; this one names "
                    "another and this board is '%s'. Nothing was "
                    "restarted.\n", s_board_name);
        return;
    }

    bool override = (strcmp(rest, RESTART_OVERRIDE) == 0);
    if ((rest[0] && !override) || extra[0]) {
        restart_say("@@ERR RESTART takes this board's id and, to reboot an "
                    "image that has not confirmed itself, %s - and nothing "
                    "after it.\n",
                    RESTART_OVERRIDE);
        return;
    }

    bool probation = panel_ota_unconfirmed();
    if (probation && !override) {
        restart_say("@@ERR this image (%s) has not confirmed itself, so a "
                    "restart is a rollback: the bootloader would boot the "
                    "slot it replaced and this image would be gone. Let it "
                    "confirm - it needs the network and about a minute of "
                    "the screen running - or say CONFIRM at the cable or "
                    "on the owner's dn/confirm if it works, or say RESTART "
                    "%s %s to do it on purpose.\n",
                    panel_ota_running_version(), s_board_name,
                    RESTART_OVERRIDE);
        return;
    }

    /* What is being given up, said before it is given up - report_verdict()
     * in tools/otaflash.py prints the same thing for the same reason. An
     * override on a confirmed image gives up nothing and says so, rather
     * than being refused: somebody who typed the sentence has already
     * accepted the worse case. */
    restart_say("@@OK RESTART %s\n", s_board_name);
    restart_say("@@RESTART {\"id\":\"%s\",\"in_ms\":%d,\"version\":\"%s\","
                "\"rolls_back\":%s,\"why\":\"%s\"}\n",
                s_board_name, RESTART_SETTLE_MS, panel_ota_running_version(),
                probation ? "true" : "false",
                probation ? "asked on the control channel, with the override, "
                            "while this image is unconfirmed - it rolls back"
                          : "asked on the control channel");
    if (s_tag[0]) {
        /* The bracket this line arrived in, closed here: handle_line() will
         * not get to close it, and a caller waiting for @@DONE would wait out
         * its deadline on a board that answered correctly. */
        printf("@@DONE %s\n", s_tag);
        s_tag[0] = '\0';
        fflush(stdout);
    }
    ESP_LOGW(TAG, "restarting on request from the control channel%s",
             probation ? " - this image is unconfirmed and will roll back"
                       : "");
    vTaskDelay(pdMS_TO_TICKS(RESTART_SETTLE_MS));
    panel_restart_planned();
}

/* @req HW-46. EPDVARIANT [proven|tricolour]: the door's `setup epd=` key and checks, reachable over the broker like FOLLOW
 * because the web flasher's serial line is not; undo with `EPDVARIANT proven` and RESTART. */
static void epd_variant_verb(const char *arg)
{
    char opt[8];
    while (*arg == ' ') {
        arg++;
    }
    esp_err_t err = *arg ? panel_epd_set(arg) : ESP_OK;
    if (err != ESP_OK) {
        reply("@@ERR EPDVARIANT %s\n", err == ESP_ERR_NOT_SUPPORTED ? "this board's file declares no tri-colour variant"
                                       : err == ESP_ERR_INVALID_ARG ? "takes proven or tricolour" : "could not be stored");
        return;
    }
    bool next = panel_epd_tri(opt, sizeof opt);
    reply("@@EPDVARIANT {\"running\":\"%s\",\"next\":\"%s\",\"declared\":\"%s\"}\n",
          panel_display_epd_palette() ? "tricolour" : "proven", next ? "tricolour" : "proven", opt);
}

/* @req HW-70. One word of ROTATE: degrees, or a path for panel_orient_apply() to check and count. */
static void rotate_word(const char *word)
{
    char *end = NULL;
    long degrees = strtol(word, &end, 10);
    s_orient_change = true;
    if (!*end) {
        s_orient_degrees = degrees >= 0 && degrees < 360 ? (int) degrees : 1;   /* 1: refused and counted */
    } else if (strlcpy(s_orient_by, word, sizeof s_orient_by) >= sizeof s_orient_by) {
        strlcpy(s_orient_by, "?", sizeof s_orient_by);
    }
}

/* @req HW-70. ROTATE [0|90|180|270] [auto|controller|cpu|ppa]; bare, the state. */
static void rotate_verb(const char *arguments)
{
    s_orient_change = false;
    s_orient_degrees = -1;
    s_orient_by[0] = '\0';
    char words[32];
    strlcpy(words, arguments, sizeof words);
    for (char *rest = NULL, *word = strtok_r(words, " ", &rest); word; word = strtok_r(NULL, " ", &rest)) {
        rotate_word(word);
    }
    defer(&s_orient_pending, CTRL_PLUG_NONE);
}

/* @req HW-70. MADCTL <hex byte>: the glass test of whether a controller obeys register 0x36. */
static void madctl_verb(const char *arguments)
{
    char *end = NULL;
    long value = strtol(arguments, &end, 16);
    if (end == arguments || *end || value < 0 || value > 0xff) {
        reply("@@ERR MADCTL takes one byte in hex, 00 to ff\n");
        return;
    }
    s_madctl = (int) value;
    defer(&s_orient_pending, CTRL_PLUG_NONE);
}

/* The hold on the OTA watch, moved at runtime. @req OTA-5. Here rather than in panel_setup.c's console, because this is
 * the one parser every way in shares and a hold that could only be released over a cable is a hold on a panel on a
 * wall. `dev` is the fact the default was read from, so a reader can tell a hand build holding by rule from a CI image
 * held by hand. */
static void follow_verb(const char *arg)
{
    while (*arg == ' ') {
        arg++;
    }
    bool answer = true;
    if (!strcasecmp(arg, "HOLD")) {
        panel_ota_hold(true);
    } else if (!strcasecmp(arg, "RELEASE")) {
        panel_ota_hold(false);
#if PANEL_UPDATE_CHANNEL
    } else if (store_channel_remote_word(arg)) {   /* @req OTA-18: never dev, which only the settings sheet confirms */
        const char *why = panel_ota_channel_ask(store_channel_name(STORE_CHANNEL_STABLE));
        answer = !why;
        if (why) {
            reply("@@ERR FOLLOW %s\n", why);
        }
#endif
    } else if (*arg) {
        answer = false;
#if PANEL_UPDATE_CHANNEL
        reply("@@ERR FOLLOW takes HOLD, RELEASE, STABLE or nothing\n");
#else
        reply("@@ERR FOLLOW takes HOLD, RELEASE or nothing\n");
#endif
    }
    if (answer) {
        const char *v = panel_ota_running_version();
#if PANEL_UPDATE_CHANNEL
        reply("@@FOLLOW {\"version\":\"%s\",\"held\":%s,\"dev\":%s,\"ch\":\"%s\"}\n",
              v, panel_ota_held() ? "true" : "false",
              store_url_dev_build(v) ? "true" : "false", panel_ota_channel());
#else
        reply("@@FOLLOW {\"version\":\"%s\",\"held\":%s,\"dev\":%s}\n",
              v, panel_ota_held() ? "true" : "false",
              store_url_dev_build(v) ? "true" : "false");
#endif
    }
}

/* Queue a stroke for the LVGL task to play. A refusal is always printed: a
 * stroke lost without a word looks like a button that does not work. */
static void inject(stroke_kind_t k, int x, int y, int x1, int y1, int ms, int hold)
{
    static const char *const names[] = { "TAP", "DOWN", "MOVE", "UP", "SWIPE" };
#if PANEL_HAND_PRESS
    bool queued = s_guest ? stroke_push_guest(k, x, y, x1, y1, ms, hold) : stroke_push(k, x, y, x1, y1, ms, hold, s_quiet);
#else
    bool queued = stroke_push(k, x, y, x1, y1, ms, hold, s_quiet);
#endif
    if (!queued) {
        printf("@@ERR stroke queue full\n");
    } else if (k == STROKE_UP) {
        reply("@@OK UP\n");
    } else if (k == STROKE_SWIPE) {
        reply("@@OK SWIPE %d %d %d %d %d %d\n", x, y, x1, y1, ms, hold);
    } else {
        reply("@@OK %s %d %d\n", names[k], x, y);
    }
}

/* ALIVE's answer carries the ident id, so two panels answering under one name are two answers. @req DEV-35 */
static void answer_alive(void)
{
    char key_id[33];
    if (cap_ident_id && cap_ident_id(key_id) == ESP_OK) {
        reply("@@HERE {\"ident\":\"%s\"}\n", key_id);
    } else {
        reply("@@HERE\n");
    }
}

/* CHAIN: stores the order and points otadata at the loader. Like RESTART, the answer is written
 * through and the bracket closed here, or it would be queued behind a reboot. @req OTA-11 */
static void chain_verb(const char *arguments)
{
    char out[240];
    board_named();
    if (!panel_chain_verb(arguments, s_board_name, out, sizeof(out))) {
        reply("%s", out);
        return;
    }
    restart_say("%s", out);
    if (s_tag[0]) {
        printf("@@DONE %s\n", s_tag);
        s_tag[0] = '\0';
        fflush(stdout);
    }
    panel_chain_restart();
}

/* LOADER: the loader into the loader slot, on a task of its own; the answer says it started. @req OTA-15 */
static void loader_verb(const char *arguments)
{
    char out[240];
    board_named();
    panel_loader_verb(arguments, s_board_name, out, sizeof(out));
    reply("%s", out);
}

/* @req PWR-3. POWER [json]: the stored sleep config, or a dn/config/power message applied to it for the next wake. */
static void power_verb(const char *arguments)
{
    char out[POWER_VERB_REPLY_MAX];
    power_store_verb(arguments, out, sizeof out);
    reply("%s", out);
}

/* @req PWR-1 @req PWR-4. HOLD [seconds] [FORCE]: a sleeping panel stays awake that long (at most 30 minutes, 600 s without a
 * number); 0 lets go. On a battery it is refused below 30 % and capped at 10 minutes unless FORCE. */
static void hold_verb(const char *arguments)
{
    char *end = NULL;
    unsigned long seconds = *arguments ? strtoul(arguments, &end, 10) : 600;
    while (end && *end == ' ') end++;
    bool forced = end && !strcasecmp(end, "FORCE");
    if (end && (end == arguments || (*end && !forced))) {
        reply("@@ERR HOLD takes nothing, the seconds to stay awake, and FORCE\n");
        return;
    }
    if (seconds > POWER_HOLD_MAX_SECONDS) seconds = POWER_HOLD_MAX_SECONDS;
    unsigned percent;
    unsigned long granted = power_hold_granted((uint32_t) seconds, forced, &percent);
    if (seconds && !granted) {
        reply("@@ERR HOLD refused: the battery is at %u %%, below the 30 %% a held wake needs\n", percent);
        return;
    }
    power_hold_for((uint32_t) granted);
    reply("@@HOLD {\"seconds\":%lu%s}\n", granted, granted < seconds ? ",\"capped\":true" : "");
}

/* @req UI-13. DISPLAY [ON [seconds] | OFF | TIMEOUT <dim_s> <off_s>]: the screen from the server, never a touch. */
static bool display_number(const char **at, unsigned long *value)
{
    while (**at == ' ') (*at)++;
    if (**at < '0' || **at > '9') return false;
    char *end = NULL;
    *value = strtoul(*at, &end, 10);
    if (*end && *end != ' ') return false;
    *at = end;
    return true;
}

/* The word as an op (0 bare, 'n' ON, 'f' OFF, 't' TIMEOUT, '?' anything else) and how many numbers follow it. */
static char display_word(const char *word, size_t length, int *numbers)
{
    static const struct { const char *word; char op; int numbers; } WORDS[] = {
        {"ON", 'n', 1}, {"OFF", 'f', 0}, {"TIMEOUT", 't', 2},
    };
    *numbers = 0;
    for (size_t i = 0; length && i < sizeof WORDS / sizeof WORDS[0]; i++) {
        if (strlen(WORDS[i].word) == length && !strncasecmp(word, WORDS[i].word, length)) {
            *numbers = WORDS[i].numbers;
            return WORDS[i].op;
        }
    }
    return length ? '?' : 0;
}

/* The op, and up to its numbers into a and b ('?' for a bad word, a bad number, or anything left over). ON's is optional. */
static char display_parse(const char *arguments, unsigned long *a, unsigned long *b)
{
    while (*arguments == ' ') arguments++;
    size_t length = strcspn(arguments, " ");
    int numbers;
    char op = display_word(arguments, length, &numbers);
    const char *rest = arguments + length;
    unsigned long *slots[2] = {a, b};
    for (int i = 0; i < numbers && op != '?'; i++) {
        while (*rest == ' ') rest++;
        if (!(op == 'n' && !*rest) && !display_number(&rest, slots[i])) op = '?';
    }
    while (*rest == ' ') rest++;
    return *rest ? '?' : op;
}

static void display_verb(const char *arguments)
{
    unsigned long a = 0, b = 0;
    char op = display_parse(arguments, &a, &b);
    if (op == '?') {
        reply("@@ERR DISPLAY takes nothing, ON [seconds], OFF or TIMEOUT <dim seconds> <off seconds>\n");
        return;
    }
    s_display_op = op;
    s_display_a = (uint32_t) (a > UINT32_MAX / 1000u ? UINT32_MAX / 1000u : a);
    s_display_b = (uint32_t) (b > UINT32_MAX / 1000u ? UINT32_MAX / 1000u : b);
    defer();
    s_display_requested = true;   /* armed last: see defer() */
}

#if CONFIG_IDF_TARGET_ESP32P4
/* @req HW-93. WORKAROUND(esp-idf#19096): PPADEV [guard=0|1] [timeout=0|1] [pace=0|1] [lose=N]: dev switches of the PPA copy for the next boot (lose: this boot), approved boards only -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
static void ppadev_verb(const char *arguments)
{
    char out[256];
    while (*arguments == ' ') {
        arguments++;
    }
    if (strcmp(panel_ota_mqtt_approval(), "approved")) {
        reply("@@ERR PPADEV needs a board approved for development pushes\n");
        return;
    }
    board_io_dsi_ppa_options(arguments, out, sizeof out);
    reply("@@PPADEV %s\n", out);
}
#endif

/* Verbs matched as a whole word, each handed the rest of its line. */
static const struct {
    const char *word;
    void (*run)(const char *arguments);
} WORD_VERBS[] = {
    {"EPDVARIANT", epd_variant_verb},
    {"ROTATE", rotate_verb},
    {"MADCTL", madctl_verb},
    {"CHAIN", chain_verb},
    {"LOADER", loader_verb},
    {"POWER", power_verb},
    {"HOLD", hold_verb},
    {"DISPLAY", display_verb},
#if CONFIG_IDF_TARGET_ESP32P4
    {"PPADEV", ppadev_verb},
#endif
};

static bool word_verb(const char *line)
{
    for (size_t index = 0; index < sizeof WORD_VERBS / sizeof WORD_VERBS[0]; index++) {
        size_t length = strlen(WORD_VERBS[index].word);
        if (!strncmp(line, WORD_VERBS[index].word, length) && (line[length] == '\0' || line[length] == ' ')) {
            WORD_VERBS[index].run(line + length);
            return true;
        }
    }
    return false;
}

/* Only the verbs a tool asks an image for are said back: another word may be a password typed at the wrong prompt. @req SEC-60 */
static const char *refused_verb(const char *line)
{
    return !strncmp(line, "FRAME", 5) ? "FRAME" : !strncmp(line, "BAND", 4) ? "BAND" : "";
}

/* The line, once it is known whose it is; "" when it was answered here. An agent's is no agent control of the kind DEV-41 recovers from:
 * a person uses this panel, and it is never restarted because an agent went quiet. @req DEV-41 @req SEC-29 */
static const char *line_admit(const char *line)
{
#if PANEL_HAND_PRESS
    bool debug = !strncmp(line, "DEBUG ", 6);
    if (s_guest) {
        ctrl_guest_word_t word = ctrl_guest_word(line);
        if (word == CTRL_GUEST_SCREEN && !ctrl_guest_open()) {
            printf("@@ERR no_screen\n");
            return "";
        }
        if (word == CTRL_GUEST_UNKNOWN) {
            if (!cap_control_dispatch(line)) {
                printf("@@ERR unknown command\n");
            }
            return "";
        }
    }
    if (debug) {
        ctrl_guest_log(s_guest);
    }
    if (s_guest) {
        return line;
    }
#endif
    panel_agent_control_note(line);
    return line;
}

/* ALIVE/@@HERE: a bare, hardcoded connectivity echo, no plugin required -
 * was PING/@@PONG until it collided with a composed plugin's own real
 * "PING <ip>" verb and shadowed it permanently. @req LAB-16 */
static void handle_line(char *line)
{
    int x = 0, y = 0, x1 = 0, y1 = 0, ms = 0, hold = 0;

    s_tag[0] = '\0';
    if (line[0] == '#') {
        const char *from = line + 1;
        char *sp = strchr(line, ' ');
        size_t n = sp ? (size_t) (sp - from) : strlen(from);
        if (n >= sizeof(s_tag)) {
            n = sizeof(s_tag) - 1;
        }
        memcpy(s_tag, from, n);
        s_tag[n] = '\0';
        line = sp ? sp + 1 : line + strlen(line);
    }

    s_quiet = (line[0] == '!');
    if (s_quiet) {
        line++;
    }

    if (s_tag[0]) {
        printf("@@BEGIN %s\n", s_tag);
    }
    line = (char *) line_admit(line);

    if (strncmp(line, "ALIVE", 5) == 0) {
        answer_alive();
    } else if (sscanf(line, "TAP %d %d", &x, &y) == 2) {
        inject(STROKE_TAP, x, y, 0, 0, 0, 0);
    } else if (sscanf(line, "DOWN %d %d", &x, &y) == 2) {
        inject(STROKE_DOWN, x, y, 0, 0, 0, 0);
    } else if (sscanf(line, "MOVE %d %d", &x, &y) == 2) {
        inject(STROKE_MOVE, x, y, 0, 0, 0, 0);
    } else if (sscanf(line, "SWIPE %d %d %d %d %d %d", &x, &y, &x1, &y1, &ms, &hold) >= 5) {
        /* SWIPE x0 y0 x1 y1 ms [hold_ms] */
        inject(STROKE_SWIPE, x, y, x1, y1, ms, hold);
    } else if (strncmp(line, "UP", 2) == 0) {
        inject(STROKE_UP, 0, 0, 0, 0, 0, 0);
    } else if (deferred_verb(line)) {
        /* NEXTAPP, TREE - answered and armed by the table above. */
    } else if (sscanf(line, "SCROLLTO %63s", s_scroll_id) == 1) {
        /* Before SCROLL, because the one is a prefix of the other. */
        s_scroll_px = LUMILANG_INTO_VIEW;
        reply("@@OK SCROLLTO %s\n", s_scroll_id);
        defer(&s_scroll_pending, CTRL_PLUG_NONE);
    } else if (sscanf(line, "SCROLL %63s %d", s_scroll_id, &x) == 2) {
        s_scroll_px = x;
        reply("@@OK SCROLL %s %d\n", s_scroll_id, x);
        defer(&s_scroll_pending, CTRL_PLUG_NONE);
    } else if (strncmp(line, "PLUGLIST", 8) == 0) {
        /* Before the three that take an argument, and none of them is a prefix
         * of another. A composed set may claim its own verb prefix, and the
         * core is asked first, so a set claiming "PLUG" shadows nothing here -
         * cap_control_register() reports the collision at registration. */
        run_plug_list();
    } else if (sscanf(line, "PLUGSTART %47s", s_plug_id) == 1) {
        reply("@@OK PLUGSTART %s\n", s_plug_id);
        defer(NULL, CTRL_PLUG_START);
    } else if (sscanf(line, "PLUGSTOP %47s", s_plug_id) == 1) {
        reply("@@OK PLUGSTOP %s\n", s_plug_id);
        defer(NULL, CTRL_PLUG_STOP);
    } else if (sscanf(line, "PLUGRM %47s", s_plug_id) == 1) {
        run_plug_rm();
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
        reply("@@DEBUG {\"level\":%d}\n", l);
    } else if (strncmp(line, "FOLLOW", 6) == 0) {
        follow_verb(line + 6);
    } else if (word_verb(line)) {
    } else if (strncmp(line, "RESTART", 7) == 0
               && (line[7] == '\0' || line[7] == ' ')) {
        /* The whole word, not a prefix: every other verb here is matched by
         * strncmp alone, and this is the one where also matching RESTARTED
         * would reboot a panel. cap_control_dispatch() draws the same line
         * for a plugin's verb and this copies it. @req OTA-6 */
        restart_verb(line + 7);
#if defined(CONFIG_HEAP_TASK_TRACKING) && CONFIG_HEAP_TASK_TRACKING
    /* Before HEAPTRACE, which is not a prefix of it but reads like one to a
     * person. The coarse lens beside the fine one: the trace says which line
     * asked, this says which task is holding, and a task that holds a lot
     * without any one line standing out is a different problem. @req MEA-2 */
    } else if (strncmp(line, "HEAPTASKS", 9) == 0) {
        fflush(stdout);
        printf("@@HEAPTASKS begin\n");
        fflush(stdout);
        heap_caps_print_all_task_stat_overview(stdout);
        fflush(stdout);
        printf("@@HEAPTASKS end\n");
        fflush(stdout);
#endif
#if defined(CONFIG_HEAP_TRACING_STANDALONE) && CONFIG_HEAP_TRACING_STANDALONE
    } else if (strncmp(line, "HEAPTRACE", 9) == 0) {
        heaptrace_verb(line + 9);
#endif
    /* The bench's document verbs, then the verbs a plugin claimed. Both print
     * their own replies, so there is nothing to do here but stop looking - and
     * nothing in this file names any of them. */
    } else if (sim_control_verb(line)) {
    } else if (cap_control_dispatch(line)) {
    } else if (line[0] != '\0') {
        reply("@@ERR unknown command: %s\n", refused_verb(line));
    }

    if (s_tag[0]) {
        printf("@@DONE %s\n", s_tag);
        s_tag[0] = '\0';
    }
    if (!s_quiet) {
        fflush(stdout);
    }
}

void ctrl_feed(const char *line)
{
    /* handle_line() reads its argument and never writes to it - the one place
     * it looks like it might, `line++` past a '!', moves the pointer and not
     * the bytes. So a transport that already holds a terminated line pays
     * nothing to feed it, which matters when the line is 6 KB and the caller
     * is a task with a modest stack. */
    handle_line((char *) line);
}

#if PANEL_HAND_PRESS
void ctrl_feed_guest(const char *line)
{
    s_guest = true;
    ctrl_feed(line);
    s_guest = false;
}
#endif

/* The name cap_control calls. Its header declares this weak and answers
 * "@@ERR this image has no control channel to feed" when nothing defines it;
 * this is the definition that makes a composed transport useful, and it is in
 * the core on every backend rather than on the bench alone. @req LAB-13 */
void sim_control_feed(const char *line)
{
    ctrl_feed(line);
}

esp_err_t ctrl_init(void)
{
    s_started_us = esp_timer_get_time();

    const esp_timer_create_args_t hargs = {
        .callback = health_log_cb,
        .name = "health_log",
    };
    esp_err_t err = esp_timer_create(&hargs, &s_health_log_timer);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_timer_start_periodic(s_health_log_timer, CTRL_HEALTH_LOG_MS * 1000ULL);
    if (err != ESP_OK) {
        return err;
    }

    if (lumilang_pointer_reads(0)) {
        lumilang_input_filter(ctrl_read_cb);
    } else {
        /* Said rather than assumed. Every other verb still works; TAP, SWIPE
         * and the stroke verbs have nowhere to put a finger, and a channel
         * that accepted them silently would report a press nothing received. */
        ESP_LOGW(TAG, "no pointer device: TAP/SWIPE will move nothing");
    }
    resolve_board_name();
    ESP_LOGI(TAG, "control channel ready as '%s' "
                  "(ALIVE/TAP/SWIPE/DOWN/MOVE/UP/TREE/SCROLLTO/INFO/MEM/HEALTH/"
                  "FOLLOW/RESTART)", s_board_name);
    return ESP_OK;
}
