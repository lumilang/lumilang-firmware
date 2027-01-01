/* @req PLG-30
 * @req LAB-6
 * @req LAB-7
 * @req UI-3
 *
 * Tier 2b, driven by a scenario instead of by a command line.
 *
 * plugin/host/os/host_os.c boots the OS once and photographs whatever it
 * settled on. That answers "what does this screen look like", which is the
 * question a person designing a screen asks, and it cannot answer the one a
 * person *using* the panel asks: what happens when you touch it, and then
 * touch the next thing. A product is a sequence, and a harness that can only
 * take one picture can only ever test the first frame of one.
 *
 * So this driver is the same boot with a step list on the end of it. The step
 * list arrives as a file (LAB-6) - plugin/host/scenario.py turns the scenario
 * a person wrote into the JSON this reads - and every step leaves a PNG and a
 * widget-tree dump behind, graded afterwards by the same lumilang/uicheck.py that
 * grades a plugin's view.
 *
 * Two things about it are the whole point and both are easy to get wrong.
 *
 * A tap is a coordinate, not a call. The step names a node; this resolves the
 * name to its record's box, takes its centre, and writes that point into
 * g_board_pointer - the same struct a CST816S writes on a real panel and
 * sim_control.c writes on the bench. panel_gesture.c sees it first (UI-3),
 * LumiLang hit-tests its records and turns the press into the verb the document
 * declared, and main.c's on_emit routes it. Nothing here
 * calls a plugin's event(). A scenario that reached past the renderer would
 * prove that a plugin's switch statement works and nothing at all about the
 * screen, which is the part that breaks.
 *
 * One step is deliberately not a coordinate, and it is worth saying why here
 * rather than only where it is implemented. `scroll_to` names a node and
 * puts it on the glass by moving its scrollable ancestors directly, because
 * getting a row onto the screen so that the next step can touch it is setup
 * and not the thing under test. Expressed as a stroke it would be a pixel
 * count that has to be retuned every time the document above it grows, which
 * is what stroke-precedence.yml did four times in a day. The steps that assert
 * something about scrolling still scroll by dragging, with a real distance.
 *
 * And no wall-clock time is spent or waited for (LAB-7). Every `ms` in a
 * scenario is on the harness's own clock, advanced a frame at a time by this
 * loop: the OTA watch task's minute costs 123 ms of real time and produces
 * the same pixels on a loaded machine as on an idle one.
 *
 * What this file does *not* do is decide whether a run passed. It performs
 * steps and reports facts - what it tapped, what took the press, whether
 * the runtime is at home, what the store is following, what the OTA doubles
 * counted - and scenario.py grades them against the
 * expectations in the scenario. Keeping the judge out of the driver is what
 * lets a person add an expectation without recompiling anything.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lvgl.h"
#include "lvgl_private.h"   /* the refresh timer's callback */

#include "board.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"
#include "fakes.h"
#include "freertos/task.h"
#include "host_board.h"
#include "host_os_env.h"
#include "panel.h"
#include "panel_backlight.h"
#include "panel_gesture.h"
#include "platform.h"
#include "plug.h"
#include "png_write.h"
#include "lumilang_theme.h"
#include "board_io_orient.h"
#include "screen_confirm.h"
#include "store_url.h"
#include "../../../panel/test/lvglcmp/cmp_heap.h"

void app_main(void);

/* Milliseconds of harness time per frame. 33 is the number host_os.c settles
 * with and the one every existing OS dump was taken at; a scenario may say
 * otherwise, but it says it once, at the top, rather than per step - two runs
 * of one scenario at two frame rates are two different sets of pixels. */
static int32_t s_tick_ms = 33;
__attribute__((weak)) bool ctrl_display(char *out, size_t room);   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
static int32_t s_density = 1;   /* device pixels per document pixel, the run document's `density` */
static char    s_out[384] = ".";

/* ------------------------------------------------------------------ frames */

static void pump_ms(int32_t ms)
{
    int64_t t0 = esp_timer_get_time() / 1000;
    while (esp_timer_get_time() / 1000 - t0 < ms) {
        host_task_pump();
        host_clock_advance_us((int64_t) s_tick_ms * 1000);
    }
    host_task_pump();
}

/* The step's last frame, unless the display's clock holds its frames (an e-paper key burst): the panel draws none. */
static void step_frame(void)
{
    lv_timer_t *refresh = lv_display_get_refr_timer(lv_display_get_default());
    if (!refresh || refresh->timer_cb != lv_timer_pause) lumilang_refresh_now();
}

/* ------------------------------------------------------- finding a target */

/* A node by its document id, among the records (lumilang_tree_dump.inc): the name a scenario, a tree dump and uicheck use. */
bool lumilang_tree_pressed_debug(char *id, size_t id_room, char *verb, size_t verb_room);
bool lumilang_tree_scrolling_debug(char *id, size_t id_room);
bool lumilang_tree_focused_debug(char *id, size_t id_room);
bool lumilang_tree_reveal_debug(const char *id, size_t length, lv_area_t *box, lv_area_t *seen, char *scrolled, size_t scrolled_room);

/* What took the press, its id and tap verb ("" none): the record holding it. */
/* @lv-obj-del FU1 pressed_obj,pressed_names.arm: lv_obj_get_child_count lv_obj_get_child lv_obj_has_state -> lumilang_tree_pressed_debug */
static void pressed_names(char *hit, size_t hit_room, char *verb, size_t verb_room)
{
    if (!lumilang_tree_pressed_debug(hit, hit_room, verb, verb_room)) {
        snprintf(hit, hit_room, "%s", "");
        snprintf(verb, verb_room, "%s", "");
    }
}

/* The view a stroke scrolls, by name: a record scroller; untouched: none. */
static void scrolling_name(char *scrolled, size_t scrolled_room)
{
    lumilang_tree_scrolling_debug(scrolled, scrolled_room);
}

/* @req HW-33 @req UI-100. The key of role `which` held `hold` ms, then `after` ms of frames; `hit` is the node focused after. */
static int deliver_key(cJSON *run, const char *which, int32_t hold, int32_t after, char *hit, size_t hitn)
{
    int slot = 0, gpio = -1;
    cJSON *role = NULL;
    if (!strncmp(which, "turn", 4)) {   /* turn+3, turn-1: clicks of the knob, in one read */
        host_board_turn(atoi(which + 4));
        pump_ms(after);
        if (!lumilang_tree_focused_debug(hit, hitn)) snprintf(hit, hitn, "%s", "");
        return 0;
    }
    cJSON_ArrayForEach(role, cJSON_GetObjectItem(run, "key_roles")) {
        if (cJSON_IsString(role) && !strcmp(role->valuestring, which)) {
            cJSON *g = cJSON_GetArrayItem(cJSON_GetObjectItem(run, "keys"), slot);
            gpio = g ? g->valueint : -1;
            break;
        }
        slot++;
    }
    if (gpio < 0) {
        fprintf(stderr, "scenario: a step presses the %s key, and this panel has none - "
                        "give the scenario `panel: keys: {role: gpio, ...}`.\n", which);
        return 3;
    }
    host_board_key(gpio, true);
    pump_ms(hold);
    host_board_key(gpio, false);
    pump_ms(after);
    if (!lumilang_tree_focused_debug(hit, hitn)) {
        snprintf(hit, hitn, "%s", "");
    }
    return 0;
}

/* A key of the on-screen keyboard, which has no record each: its area by the name the tree dump gives it, `sys_kb.q`
 * (NULL: the records' keyboard). @req UI-106 */
static bool keyboard_key_area(const char *id, lv_area_t *area)
{
    char name[32];
    for (int key = 0, keys = lumilang_keyboard_keys(NULL); key < keys; key++) {
        if (lumilang_keyboard_key(NULL, key, area, name) && !strcmp(name, id)) {
            return true;
        }
    }
    return false;
}

/* The box a finger aims at for `id`: its record's or a keyboard key's. */
/* @lv-obj-del A5a deliver_tap.arm,deliver_drag.arm: lv_obj_get_coords -> target_area */
/* @lv-obj-del FU1 by_id,find_target,target_area.arm: lv_obj_get_child_count lv_obj_get_child lv_obj_get_coords -> lumilang_tree_find_debug */
static bool target_area(const char *id, lv_area_t *area)
{
    return lumilang_tree_find_debug(id, strlen(id), area) || keyboard_key_area(id, area);
}

/* One press at the centre of `id`'s box, written into g_board_pointer as the CST816S driver and sim_control.c write it,
 * so the panel's own input path takes it (panel_gesture.c first, UI-3). 0, or non-zero if the node is not on screen. */
static int deliver_tap(const char *id, int32_t across, int32_t hold, int32_t gap,
                       char *hit, size_t hitn, char *verb, size_t verbn,
                       int32_t *out_x, int32_t *out_y)
{
    lv_area_t a;
    if (!target_area(id, &a)) {
        return 1;
    }
    int32_t x = a.x1 + (a.x2 - a.x1) * across / 100;   /* a segmented field takes the segment under the finger */
    int32_t y = (int32_t) ((a.y1 + a.y2) / 2);
    g_board_pointer.x = x;
    g_board_pointer.y = y;
    g_board_pointer.pressed = true;
    /* Three frames before anything is asked about the press: LVGL routes a
     * press on the read after the one that saw it go down, which is why the
     * bench holds a synthesised tap for 120 ms and why main.c caps the UI
     * loop's wait at 10 ms there. */
    pump_ms(s_tick_ms * 3);
    pressed_names(hit, hitn, verb, verbn);
    if (hold > s_tick_ms * 3) {
        pump_ms(hold - s_tick_ms * 3);
    }
    g_board_pointer.pressed = false;
    pump_ms(gap);
    *out_x = x;
    *out_y = y;
    return 0;
}

/* One stroke: the tap's pointer moved while it is down, so each layer that claims strokes (panel_gesture.c first, then
 * LumiLang's scroll, else a tap on release) claims it as a finger's. `scrolled` names the view the engine moved: that
 * scroll suppresses the click, a list moved by a pixel does not. @req UI-5 */
static int deliver_drag(const char *id, int32_t sx, int32_t sy,
                        int32_t dx, int32_t dy, int32_t gap,
                        char *hit, size_t hitn, char *verb, size_t verbn,
                        char *scrolled, size_t scrn,
                        int32_t *out_x, int32_t *out_y)
{
    dx *= s_density;   /* a scenario's strokes are document pixels */
    dy *= s_density;
    if (id && id[0]) {
        lv_area_t a;
        if (!target_area(id, &a)) {
            return 1;
        }
        sx = (int32_t) ((a.x1 + a.x2) / 2);
        sy = (int32_t) ((a.y1 + a.y2) / 2);
    } else {
        sx *= s_density;
        sy *= s_density;
    }

    g_board_pointer.x = sx;
    g_board_pointer.y = sy;
    g_board_pointer.pressed = true;
    pump_ms(s_tick_ms * 3);
    pressed_names(hit, hitn, verb, verbn);

    /* Ten samples, because a finger is not a teleport: a stroke delivered as
     * one jump would cross every threshold in one read and tell us nothing
     * about which layer claims it first. */
    for (int i = 1; i <= 10; i++) {
        g_board_pointer.x = sx + dx * i / 10;
        g_board_pointer.y = sy + dy * i / 10;
        pump_ms(s_tick_ms * 2);
        if (!scrolled[0]) {
            scrolling_name(scrolled, scrn);
        }
    }

    g_board_pointer.pressed = false;
    pump_ms(gap);
    *out_x = sx + dx;
    *out_y = sy + dy;
    return 0;
}

/* `scroll_to`: the node put where a finger reaches it by the engine's own move (tree_into_view()), not by a stroke whose
 * distance is retuned whenever the rows above it change; then its centre must lie in the part its ancestors leave
 * visible (whether it can be hit is the next step's `hit:`). 0; 1 no record has that id; 2 out of view, the geometry
 * in `why`. @req LAB-1 @req LAB-6 @req LAB-13 */
/* @lv-obj-del FU1 reveal: lv_obj_get_parent*2 lv_obj_get_scroll_y*4 lv_obj_get_scroll_x*2 lv_obj_get_scroll_bottom*2 -> reveal_record */
/* @lv-obj-del FU1 reveal: lv_obj_scroll_to_view_recursive*2 lv_obj_get_coords lv_obj_area_is_visible*2 -> reveal_record */
static int reveal_record(const char *id, int32_t gap, char *scrolled, size_t scrolled_room, char *why, size_t why_room,
                         int32_t *out_x, int32_t *out_y)
{
    lv_area_t box, seen;
    if (!lumilang_tree_reveal_debug(id, strlen(id), &box, &seen, scrolled, scrolled_room)) {
        return 1;
    }
    pump_ms(gap);
    *out_x = (box.x1 + box.x2) / 2;
    *out_y = (box.y1 + box.y2) / 2;
    if (*out_x >= seen.x1 && *out_x <= seen.x2 && *out_y >= seen.y1 && *out_y <= seen.y2) {
        return 0;
    }
    snprintf(why, why_room, "'%s' is at y %d..%d, and the centre a tap would press (%d,%d) is outside the %d..%d of it that "
             "its ancestors leave (y2 < y1: none of it).", id, (int) box.y1, (int) box.y2, (int) *out_x, (int) *out_y,
             (int) seen.y1, (int) seen.y2);
    return 2;
}

/* ------------------------------------------------------------- the record */

static void json_escape(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *) (in ? in : ""); *p; p++) {
        char esc[8];
        size_t n;
        switch (*p) {
        case '"':  memcpy(esc, "\\\"", 2); n = 2; break;
        case '\\': memcpy(esc, "\\\\", 2); n = 2; break;
        case '\n': memcpy(esc, "\\n", 2);  n = 2; break;
        default:
            if (*p < 0x20) {
                n = (size_t) snprintf(esc, sizeof(esc), "\\u%04x", *p);
            } else {
                esc[0] = (char) *p;
                n = 1;
            }
        }
        if (o + n >= cap) {
            break;
        }
        memcpy(out + o, esc, n);
        o += n;
    }
    out[o] = '\0';
}

/* @req UI-115. The turn the glass is in, the turn storage holds, and the `rot=` word of the setup line made from storage. */
static void rotation_facts(int *glass, int *stored, char *word, size_t size)
{
    board_io_orientation_t now;
    panel_config_t config;
    char line[512];
    *glass = panel_orient_state(&now) ? now.degrees : -1;
    *stored = -1;
    word[0] = '\0';
    if (panel_config_load(&config) != ESP_OK) {
        return;
    }
    *stored = config.rotation;
    const char *found = panel_setup_line(&config, line, sizeof line) > 0 ? strstr(line, " rot=") : NULL;
    if (found) {
        snprintf(word, size, "%.*s", (int) strcspn(found + 1, " "), found + 1);
    }
}

/* A step's `serves: {<channel>: same | other-app}`: the one manifest the fake update page answers from now on - that
 * channel's, naming this very image (a switch finds it and installs nothing) or another application's (a switch finds
 * nothing for this panel). The address is the panel's own table, never one written here. @req OTA-18 */
static void serve_channel(const cJSON *serves)
{
#if PANEL_UPDATE_CHANNEL
    const cJSON *entry = serves ? serves->child : NULL;
    store_channel_t channel;
    char url[384], body[160];
    if (!entry || !store_channel_parse(entry->string, &channel)
        || !store_channel_url(channel, g_plug_set_id, url, sizeof(url))) {
        return;
    }
    snprintf(body, sizeof(body), "{\"version\":\"%s\",\"url\":\"panel-ota-esp32s3.bin\",\"app\":\"%s\"}",
             panel_ota_running_version(), !strcmp(entry->valuestring, "same") ? "panel" : "other");
    fake_ota_manifest(url, body);
    printf("@@SERVES {\"url\":\"%s\"}\n", url);
#else
    (void) serves;
#endif
}

/* One line per step, in the same @@-prefixed protocol every other producer in
 * this tree uses, and for the reason main.c gives about @@READY: a log level is
 * a knob an operator turns, and a marker that disappears when they turn it
 * down is a marker the harness cannot rely on. */
static void step_record(int32_t index, const char *file, const char *name,
                        const char *action, const char *target,
                        const char *hit, const char *verb, const char *scrolled,
                        int32_t x, int32_t y)
{
    const char *follow = fake_nvs_get_str("ota", "url");
    const char *channel = fake_nvs_get_str("ota", "ch");   /* @req OTA-18 */
    panel_perf_t perf;   /* how often it redrew, and on what paper: @req UI-97 */
    panel_perf_read(&perf);
    char e_name[96], e_file[128], e_target[96], e_hit[96], e_verb[96], e_follow[384];
    char e_scrolled[96];
    json_escape(name, e_name, sizeof(e_name));
    json_escape(file, e_file, sizeof(e_file));
    json_escape(target, e_target, sizeof(e_target));
    json_escape(hit, e_hit, sizeof(e_hit));
    json_escape(verb, e_verb, sizeof(e_verb));
    json_escape(scrolled, e_scrolled, sizeof(e_scrolled));
    json_escape(follow ? follow : "", e_follow, sizeof(e_follow));
    int glass_turn, stored_turn;
    char setup_rotation[16];
    rotation_facts(&glass_turn, &stored_turn, setup_rotation, sizeof setup_rotation);
    cmp_heap_t heap;   /* LumiLang's own blocks, as the RAM census counts them; the peak is this step's alone. @req CAP-6 */
    cmp_heap_read_lumilang(&heap);
    cmp_heap_mark();

    printf("@@STEP {\"i\":%d,\"file\":\"%s\",\"name\":\"%s\",\"do\":\"%s\","
           "\"target\":\"%s\",\"hit\":\"%s\",\"verb\":\"%s\","
           "\"scrolled\":\"%s\",\"x\":%d,\"y\":%d,"
           "\"at_home\":%s,\"set\":\"%s\",\"apps\":%d,\"ms\":%lld,"
           "\"follow\":\"%s\",\"channel\":\"%s\",\"restarts\":%d,\"installs\":%d,\"aborts\":%d,"
           "\"ota_state\":%d,\"ota_confirmed\":%s,\"ota_fetches\":%d,"
           "\"store_calls\":%d,\"backlight\":%s,\"light_level\":%d,\"announces_brightness\":%s,\"light_drive\":%d,\"display\":\"%s\","
           "\"lv_used_pct\":%d,\"heap_live\":%zu,\"heap_peak\":%zu,\"heap_refused\":%u,\"flushes\":%u,\"bg\":\"#%06x\","
           "\"rotation\":%d,\"stored_rotation\":%d,\"setup_rot\":\"%s\"}\n",
           (int) index, e_file, e_name, action, e_target, e_hit, e_verb,
           e_scrolled, (int) x, (int) y,
           plug_at_home() ? "true" : "false", g_plug_set_id, (int) g_plug_count,
           (long long) (esp_timer_get_time() / 1000), e_follow, channel ? channel : "",
           fake_restart_count(), fake_ota_install_count(), fake_ota_abort_count(),
           fake_ota_state(), fake_ota_confirmed() ? "true" : "false",
           fake_ota_fetch_count(), fake_https_call_count(),
           host_board_backlight() ? "true" : "false", host_board_light_level(), panel_backlight_level() >= 0 ? "true" : "false" /* what mqtt-link's announce says */, host_board_light_drive(),
           /* What the panel is doing, which is not what its backlight is
            * doing: a reflective panel's "off" is the updates stopping and
            * its light never moves. @req UI-13 */
           wake_present_name(panel_present()),
           (int) host_os_lv_used_pct(), heap.live, heap.peak, lumilang_mem_debug_refused(), (unsigned) perf.flushes,
           (unsigned) lumilang_theme_rgb("bg"), glass_turn, stored_turn, setup_rotation);
    fflush(stdout);
}

static int shoot(const char *file)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.png", s_out, file);
    if (!png_write_rgb(path, host_board_rgb(), host_board_width(),
                       host_board_height())) {
        fprintf(stderr, "scenario: could not write %s\n", path);
        return 4;
    }
    printf("@@PNG {\"path\":\"%s\",\"w\":%d,\"h\":%d}\n", path,
           host_board_width(), host_board_height());
    return 0;
}

/* ------------------------------------------------------------- the scripting
 *
 * Everything below is the state of the doubles at the moment app_main() is
 * called, which is host_os.c's definition of a scenario and stays this file's.
 * What is added is that it arrives as a document rather than as flags, so the
 * same shape can be written down by somebody who is not holding a shell.
 */
static const char *str(cJSON *o, const char *k, const char *dflt)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : dflt;
}

static int32_t num(cJSON *o, const char *k, int32_t dflt)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? (int32_t) v->valuedouble : dflt;
}

static bool flag(cJSON *o, const char *k, bool dflt)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : dflt;
}

/* The panel's language setting, which no image carries yet: `panel: language:`. */
static char s_language[8];
const char *plug_language(void);
const char *plug_language(void) { return s_language; }

/* The board the run starts as: every fact refusing, then its shape and its backlight's wiring, which the panel's rule says dims or not;
 * `dimmable` is the wiring of a GPIO with a rate. @req UI-120 @req HW-198 */
static void board_from(cJSON *run)
{
    snprintf(s_language, sizeof s_language, "%s", str(run, "language", "en"));
    host_board_reset();
    host_board_set_shape(str(run, "shape", "rect"));
    s_density = num(run, "density", 1) == 2 ? 2 : 1;
#if LUMILANG_DENSITY
    host_board_set_density(s_density);   /* @req DEV-19: the Android app's libpanel2x.so */
#else
    if (s_density != 1) {
        fprintf(stderr, "scenario: density %d needs a LUMILANG_DENSITY build; this one draws at 1.\n", (int) s_density);
        exit(2);
    }
#endif
    cJSON *wiring = cJSON_GetObjectItem(run, "backlight");
    if (cJSON_IsObject(wiring)) {
        host_board_set_backlight(str(wiring, "controller", "ST7701"), num(wiring, "pin", -1), num(wiring, "hz", 0), flag(wiring, "expander", false),
                                 !strcmp(str(wiring, "active", "high"), "low"));
    } else if (flag(run, "dimmable", false)) {
        host_board_set_backlight("ST7701", 38, 5000, false, false);
    }
}

/* The scenario's `wifi:` block onto the Wi-Fi, NVS and tcp doubles. */
static void wifi_doubles(cJSON *wifi)
{
    if (!wifi) {
        return;
    }
    if (flag(wifi, "creds", true)) {
        fake_nvs_put_str("wifi", "ssid", str(wifi, "ssid", "workshop"));
        fake_nvs_put_str("wifi", "pass", str(wifi, "pass", "hunter2"));
    }
    if (flag(wifi, "join", false)) {
        fake_wifi_join_succeeds(0x0A00A8C0u);      /* 192.168.0.10 */
    }
    if (flag(wifi, "paired", false)) {
        fake_ident_provision();                    /* the key a first start made, so the server is dialled at once */
        if (!flag(wifi, "join", false)) {
            fake_wifi_join_fails();                /* out of reach or refused: the panel tries again, until a `net` step */
        }
    }
    if (!flag(wifi, "address", true)) {
        fake_tcp_set_up(ESP_ERR_INVALID_STATE);    /* the tcp capability has no address to offer a plugin */
    }
}

/* The run's keys, touch bus and glass size on the stored configuration; false when it states none of them. */
static bool board_overrides(cJSON *run, int32_t width, int32_t height, panel_config_t *config)
{
    cJSON *keys = cJSON_GetObjectItem(run, "keys");
    int key_count = cJSON_GetArraySize(keys);
    bool touchless = !flag(run, "touch", true);   /* host_os_store_board gives every panel a touch bus */
    int32_t dpi = num(run, "dpi", 0);             /* the glass's size in whole mm, as boards/*.yml states it */
    cJSON *knob = cJSON_GetObjectItem(run, "knob");
    for (int slot = 0; slot < 3 && cJSON_GetArraySize(knob) == 3; slot++) config->knob[slot] = cJSON_GetArrayItem(knob, slot)->valueint;
    if (key_count == 0 && !touchless && dpi <= 0) {
        return false;
    }
    if (key_count > 0) {
        memset(config->keys, -1, sizeof config->keys);
    }
    for (int slot = 0; slot < key_count && slot < 6; slot++) {
        config->keys[slot] = cJSON_GetArrayItem(keys, slot)->valueint;
    }
    if (touchless) {
        config->touch_sda = config->touch_scl = -1;
    }
    if (dpi > 0) {
        config->width_mm = (width * 254 + dpi * 5) / (dpi * 10);
        config->height_mm = (height * 254 + dpi * 5) / (dpi * 10);
    }
    return true;
}

/* What the run says survived a restart: NVS rows, the OTA slot state, and the board's keys and touch bus
 * as the setup line would store them (HW-33, HW-42). Exits when the run's board cannot be stored. */
static void restore_run(cJSON *run, int32_t width, int32_t height)
{
    cJSON *ota = cJSON_GetObjectItem(run, "ota");
    if (ota && flag(ota, "probation", false)) {
        fake_ota_set_state(1 /* ESP_OTA_IMG_PENDING_VERIFY */);
    }
    cJSON *row = NULL;
    cJSON_ArrayForEach(row, cJSON_GetObjectItem(run, "nvs")) {
        if (cJSON_GetArraySize(row) == 3) {
            fake_nvs_put_str(cJSON_GetArrayItem(row, 0)->valuestring,
                             cJSON_GetArrayItem(row, 1)->valuestring,
                             cJSON_GetArrayItem(row, 2)->valuestring);
        }
    }
    /* host_os_store_board's load already sealed panelcfg into its blob (DEV-46): a loose key put now is never read. */
    panel_config_t config;
    esp_err_t loaded = panel_config_load(&config);
    if (board_overrides(run, width, height, &config) && (loaded != ESP_OK || panel_config_store(&config) != ESP_OK)) {
        fprintf(stderr, "scenario: the run's keys, touch and size could not be stored\n");
        exit(2);
    }
    screen_confirm_bench_kept();   /* @req HW-73: as rewritten here, still the bench's own board */
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *buf = (char *) malloc((size_t) n + 1);
    if (!buf || fread(buf, 1, (size_t) n, f) != (size_t) n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* ------------------------------------------------------------- the watchdog
 *
 * host_os.c's, for its reason: LV_ASSERT_MALLOC halts in `while(1)` rather
 * than returning NULL, so an OS that runs out of LVGL's pool is a process that
 * never gives the driver control back. A scenario has more chances to meet
 * that than a single boot does - it opens four screens rather than one - so
 * the alarm is armed for the whole run and the message says which step was in
 * flight when it stopped.
 */
static volatile int s_step_now;
static char s_step_name[64];

static void on_alarm(int sig)
{
    (void) sig;
    char msg[512];
    int n = snprintf(msg, sizeof(msg),
        "\nscenario: the OS stopped during step %d (%s) and did not give the\n"
        "  harness control back. The usual cause is LVGL running out of its own\n"
        "  pool: LV_ASSERT_MALLOC halts in `while(1)` rather than returning\n"
        "  NULL, so a screen that does not fit stops the panel where it stands.\n",
        s_step_now, s_step_name);
    ssize_t ignored = write(2, msg, (size_t) (n > 0 ? n : 0));
    (void) ignored;
    _exit(6);
}

/* A `tap` step's `taps:` list, in order: 0, or 3 when one is not on this screen. hit_name,
 * verb_name and seen are each n bytes. */
static int step_taps(cJSON *taps, int32_t index, const char *name, int32_t hold, int32_t gap,
                     char *hit_name, char *verb_name, char *seen, size_t n, int32_t *x, int32_t *y)
{
    cJSON *one = NULL;
    cJSON_ArrayForEach(one, taps) {
        if (!cJSON_IsString(one)) {
            continue;
        }
        if (deliver_tap(one->valuestring, 50, hold, gap, hit_name, n, verb_name, n, x, y) != 0) {
            fprintf(stderr, "scenario: step %d (%s) taps '%s', which is not on this screen.\n",
                    (int) index, name, one->valuestring);
            return 3;
        }
        snprintf(seen, n, "%s", one->valuestring);
    }
    return 0;
}

/* `scroll_to`: 0, or 3 with the reason said, when the target is not in the tree or will not
 * come into view. */
static int step_scroll_to(int32_t index, const char *name, const char *target, int32_t after,
                          char *scrolled, size_t n, int32_t *x, int32_t *y)
{
    char why[512] = "";
    int outcome = reveal_record(target, after, scrolled, n, why, sizeof(why), x, y);
    if (outcome == 1) {
        fprintf(stderr, "scenario: step %d (%s) scrolls to '%s', which is not in this tree at "
                        "all. The dump of the step before it says what is - and a row a "
                        "virtualised `each` has not realised is not in it either (UI-15).\n",
                (int) index, name, target);
    } else if (outcome == 2) {
        fprintf(stderr, "scenario: step %d (%s) cannot bring '%s' into view. %s\n",
                (int) index, name, target, why);
    }
    return outcome ? 3 : 0;
}

/* `console`: a line on the serial door, as the flashing page types it (`screen ...`, HW-72). */
static int step_console(int32_t index, const char *name, const char *line, int32_t after)
{
    if (!panel_setup_feed(line)) {
        fprintf(stderr, "scenario: step %d (%s) sends '%s', which is not a door command.\n",
                (int) index, name, line);
        return 3;
    }
    pump_ms(after);
    return 0;
}

/* A panel's network and server as a start meets them, in an image with mqtt-link (weak: the double is linked with it). @req UI-210 */
#pragma weak fake_mqtt_connect
#pragma weak fake_mqtt_disconnect
#pragma weak fake_mqtt_deliver_retained
#pragma weak fake_ident_provision

/* `net`: the Wi-Fi or the server comes or goes. `send`: the server's state and document, as its retained messages arrive. */
static bool step_net(cJSON *step, const char *action, const char *target)
{
    if (!strcmp(action, "send")) {
        fake_mqtt_deliver_retained("disp/" FAKE_IDENT_ID "/dn/lumilang/state", str(step, "state", "{}"));
        fake_mqtt_deliver_retained("disp/" FAKE_IDENT_ID "/dn/lumilang/doc", str(step, "doc", ""));
    } else if (strcmp(action, "net")) {
        return false;
    } else if (!strcmp(target, "wifi-up")) {
        fake_wifi_join_succeeds(0x0A00A8C0u);
        fake_tcp_set_up(ESP_OK);
    } else if (!strcmp(target, "wifi-down")) {
        fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    } else if (!strcmp(target, "server-up")) {
        fake_mqtt_connect();
    } else {
        fake_mqtt_disconnect();
    }
    return true;
}

/* The steps that only let time pass, after what moved outside the panel; false for an action that is none of them. */
static bool step_pass_time(cJSON *step, const char *action, const char *target, int32_t after)
{
    bool moved = step_net(step, action, target);
    if (!strcmp(action, "sntp")) fake_sntp_answers(1893456000);   /* 2030-01-01: an app showing the time draws again */
    else if (!strcmp(action, "wait")) after = num(step, "ms", 1000);
    else if (!moved && strcmp(action, "shot")) return false;
    pump_ms(after);
    return true;
}

/* The boot's settle, then the announce's `display` in an image whose ctrl_channel.c is real (`ctrl: real`), on stderr,
 * which the runner passes through. */
static void settle_after_boot(int32_t settle_ms)
{
    pump_ms(settle_ms);
    char announced[160];
    if (ctrl_display && ctrl_display(announced, sizeof announced)) {
        fprintf(stderr, "@@DISPLAY %s\n", announced);
    }
}

int main(int argc, char **argv)
{
    const char *runfile = NULL, *outdir = ".";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--run") && i + 1 < argc) {
            runfile = argv[++i];
        } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
            /* On the command line and not in the run document, so that two
             * runs of one scenario into two directories produce two byte-
             * identical directories - the run document included. Where the
             * output goes is a property of the invocation; everything the run
             * document holds is a property of the scenario. */
            outdir = argv[++i];
        } else {
            fprintf(stderr, "usage: scenario --run RUN.json --out DIR\n");
            return 2;
        }
    }
    if (!runfile) {
        fprintf(stderr, "usage: scenario --run RUN.json --out DIR\n");
        return 2;
    }
    char *text = slurp(runfile);
    if (!text) {
        fprintf(stderr, "scenario: cannot read %s\n", runfile);
        return 2;
    }
    cJSON *run = cJSON_Parse(text);
    free(text);
    if (!run) {
        fprintf(stderr, "scenario: %s is not JSON\n", runfile);
        return 2;
    }

    snprintf(s_out, sizeof(s_out), "%s", outdir);
    s_tick_ms = num(run, "tick_ms", 33);
    if (s_tick_ms < 1) {
        s_tick_ms = 1;
    }
    int32_t settle_ms = num(run, "settle_ms", 3000);
    int32_t watchdog_s = num(run, "watchdog_s", 30);
    int32_t w = 320, h = 240;
    const char *size = str(run, "size", "320x240");
    if (sscanf(size, "%dx%d", &w, &h) != 2) {
        fprintf(stderr, "scenario: not a geometry: %s\n", size);
        return 2;
    }

    /* Everything refusing, then exactly what this run asked for - host_os.c's
     * order, for host_os.c's reason: a fact the scenario did not state is a
     * refusal rather than whatever the previous run left behind. */
    fake_platform_reset_all();
    board_from(run);
    host_clock_set_us(0);
    lumilang_set_max_nodes(num(run, "max_nodes", 0));
    fake_app_desc(str(run, "version", "0.1.0+hosted"), str(run, "project", "panel"));

    host_os_store_board(w, h, str(run, "board", "dlc35010r"));

    /* The navigation the person chose. It is a preference in NVS rather than a
     * flag here because that is where panel_config.c reads it from, and a
     * scenario that set it any other way would be describing a panel nobody
     * can be holding. `buttons` is what gives a scenario a back key with a
     * coordinate; in gesture mode back is a stroke, which is gesture.c's own
     * suite (panel/test/test_gesture.c) and not this tier's question. */
    const char *nav = str(run, "nav", "gesture");
    fake_nvs_put_str("prefs", "nav", nav);   /* panel.h's PREFS_NS */

    wifi_doubles(cJSON_GetObjectItem(run, "wifi"));

    /* What survived the restart. NVS is the only thing that does, which is the
     * whole of what NVS is for - so an image that boots following a channel is
     * an image whose previous image wrote that channel, carried here as the
     * string it wrote and not as a fact this scenario asserts twice. */
    restore_run(run, w, h);

    /* The catalogue, as the panel's own store capability would fetch it. The
     * rows carry ids and titles and no URLs: plugin_manager.c builds a
     * channel out of cap_store_origin(), so a scenario that also wrote the
     * URL would be a second answer to where the store is. */
    cJSON *cat = cJSON_GetObjectItem(run, "catalogue");
    if (cJSON_IsString(cat)) {
        char url[384];
        snprintf(url, sizeof(url), "%sdevice.json", panel_store_origin());
        fake_https_reply("device.json", cat->valuestring);
        printf("@@STORE {\"origin\":\"%s\",\"catalogue\":\"%s\"}\n",
               panel_store_origin(), url);
    }

    /* The image published on one channel, for the OTA watch task to find. The
     * channel is composed here out of the panel's own origin and the set name
     * the scenario named, for the same reason: one statement of where the
     * store is, made by the image that ships it. */
    const char *published = str(run, "publish_set", NULL);
    if (published) {
        char url[384];
        snprintf(url, sizeof(url), "%ssets/%s/firmware.json",
                 panel_store_origin(), published);
        fake_ota_manifest(url, str(run, "publish_manifest", "{}"));
        /* Small enough that the download is a handful of frames rather than
         * eight of them; the size is not what this scenario is about, and
         * fake_ota's own suite owns the truncation cases. */
        fake_ota_image(64 * 1024, 32 * 1024);
        printf("@@PUBLISHED {\"channel\":\"%s\",\"manifest\":%s}\n",
               url, str(run, "publish_manifest", "{}"));
    }
    fflush(stdout);

    signal(SIGALRM, on_alarm);
    if (watchdog_s > 0) {
        alarm((unsigned) watchdog_s);
    }

    /* The product's own entry point, called the way the ESP-IDF startup code
     * calls it and with nothing between. */
    snprintf(s_step_name, sizeof(s_step_name), "%s", "boot");
    app_main();
    settle_after_boot(settle_ms);

    if (!host_board_rgb()) {
        fprintf(stderr, "scenario: the OS never brought a panel up - nothing "
                        "to draw.\n");
        return 4;
    }

    int rc = 0;
    cJSON *steps = cJSON_GetObjectItem(run, "steps"), *st = NULL;
    cJSON_ArrayForEach(st, steps) {
        const char *name = str(st, "name", "step");
        const char *file = str(st, "file", name);
        const char *action = str(st, "do", "shot");
        const char *target = str(st, "target", "");
        int32_t after = num(st, "after_ms", 500);
        int32_t hold = num(st, "hold_ms", 120);
        int32_t index = num(st, "i", s_step_now);
        char hit_name[96] = "", verb_name[96] = "", target_seen[96] = "", scrolled[96] = "";
        int32_t x = -1, y = -1;

        s_step_now = index;
        snprintf(s_step_name, sizeof(s_step_name), "%s", name);
        serve_channel(cJSON_GetObjectItem(st, "serves"));

        cJSON *taps = cJSON_GetObjectItem(st, "taps");
        int32_t n_taps = cJSON_GetArraySize(taps);

        if (!strcmp(action, "tap") && n_taps > 0) {
            /* Several taps, one picture: "use the calculator" is one step to a person and four
             * presses to a panel. Every one of them is a coordinate; nothing here shortcuts. */
            if ((rc = step_taps(taps, index, name, hold, num(st, "gap_ms", 200), hit_name,
                                verb_name, target_seen, sizeof(hit_name), &x, &y))) {
                break;
            }
            pump_ms(after);
        } else if (!strcmp(action, "tap")) {
            if (target[0] && deliver_tap(target, num(st, "across", 50), hold, after, hit_name, sizeof(hit_name),
                                         verb_name, sizeof(verb_name), &x, &y)) {
                fprintf(stderr, "scenario: step %d (%s) taps '%s', which is not "
                                "on this screen. The tree dump of the step "
                                "before it says what is.\n",
                        (int) index, name, target);
                rc = 3;
                break;
            }
            snprintf(target_seen, sizeof(target_seen), "%s", target);
        } else if (!strcmp(action, "drag")) {
            /* A stroke, from a node's centre or from a bare coordinate. The
             * coordinate form is not a convenience: a system edge gesture
             * starts in the strip at the very edge of the glass, which is not
             * the centre of anything, and the interesting question about it
             * is what happens when the strip is on top of a key. */
            if (deliver_drag(target, num(st, "x", -1), num(st, "y", -1),
                             num(st, "dx", 0), num(st, "dy", 0), after,
                             hit_name, sizeof(hit_name),
                             verb_name, sizeof(verb_name),
                             scrolled, sizeof(scrolled), &x, &y) != 0) {
                fprintf(stderr, "scenario: step %d (%s) drags from '%s', "
                                "which is not on this screen.\n",
                        (int) index, name, target);
                rc = 3;
                break;
            }
            snprintf(target_seen, sizeof(target_seen), "%s", target);
        } else if (!strcmp(action, "scroll_to")) {
            /* Setup, stated as what it is for: the step that got a target onto the glass used
             * to be able to name only a pixel count. */
            if ((rc = step_scroll_to(index, name, target, after, scrolled, sizeof(scrolled), &x, &y))) {
                break;
            }
            snprintf(target_seen, sizeof(target_seen), "%s", target);
        } else if (!strcmp(action, "console")) {
            if ((rc = step_console(index, name, str(st, "line", ""), after))) {
                break;
            }
        } else if (!strcmp(action, "key")) {
            if ((rc = deliver_key(run, target, hold, after, hit_name, sizeof(hit_name)))) break;
        } else if (!strcmp(action, "doc")) {
            /* A document on the screen as the OS would show an app's, for what no shipped set carries (a slider, a layer). */
            lumilang_report_t rep;
            if (lumilang_load(str(st, "doc", ""), str(st, "state", "{}"), &rep) != ESP_OK) {
                fprintf(stderr, "scenario: step %d: the document was refused\n", (int) index);
                rc = 2;
                break;
            }
            pump_ms(after);
        } else if (!step_pass_time(st, action, target, after)) {
            fprintf(stderr, "scenario: step %d has no such action: %s\n",
                    (int) index, action);
            rc = 2;
            break;
        }

        step_frame();
        step_record(index, file, name, action,
                    target_seen[0] ? target_seen : target,
                    hit_name, verb_name, scrolled, x, y);
        lumilang_dump_tree();
        rc = shoot(file);
        if (rc) {
            break;
        }

        /* The panel restarted, so this image is over.
         *
         * fake esp_restart() ends the calling task and does not re-enter
         * app_main() - a harness that did would be modelling a bootloader -
         * so what a restart means here is that the *process* has said all it
         * can. The steps that are left belong to whatever image the channel in
         * NVS names, and scenario.py boots it. Nothing in this file decides
         * that a restart happened: panel_ota.c's watch task installed an image
         * and called esp_restart() because the person tapped a set. */
        if (fake_restart_count() > 0) {
            break;
        }
    }
    alarm(0);

    /* What the next image inherits, printed for scenario.py to carry into the
     * next process: the channel this panel is now following, and the slot
     * state the bootloader would have left behind. */
    printf("@@HANDOVER {\"follow\":\"%s\",\"ota_state\":%d,\"restarts\":%d,"
           "\"installs\":%d,\"set\":\"%s\"}\n",
           fake_nvs_get_str("ota", "url") ? fake_nvs_get_str("ota", "url") : "",
           fake_ota_state(), fake_restart_count(), fake_ota_install_count(),
           g_plug_set_id);
    fflush(stdout);
    cJSON_Delete(run);
    return rc;
}
