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
 * name to the widget LVGL laid out, takes its centre, and writes that point
 * into g_board_pointer - the same struct a CST816S writes on a real panel and
 * sim_control.c writes on the bench. LVGL hit-tests it, panel_gesture.c sees
 * it first (UI-3), the widget takes the press, lumilang.c turns the click into
 * the verb the document declared, and main.c's on_emit routes it. Nothing here
 * calls a plugin's event(). A scenario that reached past the renderer would
 * prove that a plugin's switch statement works and nothing at all about the
 * screen, which is the part that breaks.
 *
 * And no wall-clock time is spent or waited for (LAB-7). Every `ms` in a
 * scenario is on the harness's own clock, advanced a frame at a time by this
 * loop: the OTA watch task's minute costs 123 ms of real time and produces
 * the same pixels on a loaded machine as on an idle one.
 *
 * What this file does *not* do is decide whether a run passed. It performs
 * steps and reports facts - what it tapped, what LVGL said was under the
 * finger, whether the runtime is at home, what the store is following, what
 * the OTA doubles counted - and scenario.py grades them against the
 * expectations in the scenario. Keeping the judge out of the driver is what
 * lets a person add an expectation without recompiling anything.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lvgl.h"

#include "board.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "lumilang.h"
#include "lumilang_dump.h"
#include "fakes.h"
#include "freertos/task.h"
#include "host_board.h"
#include "host_os_env.h"
#include "panel.h"
#include "panel_gesture.h"
#include "platform.h"
#include "plug.h"
#include "png_write.h"

void app_main(void);

/* Milliseconds of harness time per frame. 33 is the number host_os.c settles
 * with and the one every existing OS dump was taken at; a scenario may say
 * otherwise, but it says it once, at the top, rather than per step - two runs
 * of one scenario at two frame rates are two different sets of pixels. */
static int32_t s_tick_ms = 33;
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

/* ------------------------------------------------------- finding a target
 *
 * lumilang.c hangs the document's node id on the widget as its user data, which
 * is the same string lumilang_dump.c prints as `name` and therefore the same
 * string a scenario, a tree dump and a uicheck finding all call it by. One
 * name for one node, everywhere.
 */
static lv_obj_t *by_id(lv_obj_t *o, const char *id)
{
    const char *name = (const char *) lv_obj_get_user_data(o);
    if (name && !strcmp(name, id)) {
        return o;
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = by_id(lv_obj_get_child(o, i), id);
        if (hit) {
            return hit;
        }
    }
    return NULL;
}

/* The screen first, then the top layer - because that is the order a person
 * meets them in and the reverse of the order a finger does. The navigation bar
 * and the settings sheet live on the top layer (panel_gesture.h explains why),
 * so `nav_back` is findable here exactly as `open_calculator` is, and a
 * scenario taps the bar the way it taps anything else. */
static lv_obj_t *find_target(const char *id)
{
    lv_obj_t *o = by_id(lv_screen_active(), id);
    return o ? o : by_id(lv_layer_top(), id);
}

/* What LVGL decided was under the finger.
 *
 * Read out of the widget rather than computed here: LV_STATE_PRESSED is set by
 * lv_indev's own hit test on the object it routed the press to. A second hit
 * test in this file would be a second answer to the question the scenario is
 * asking, and the interesting failures - a control covered by the system bar,
 * a target the gesture recogniser claimed first - are exactly the ones where
 * the two answers would differ and this one would be wrong.
 */
static lv_obj_t *pressed_obj(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = n; i > 0; i--) {
        lv_obj_t *hit = pressed_obj(lv_obj_get_child(o, i - 1));
        if (hit) {
            return hit;
        }
    }
    return lv_obj_has_state(o, LV_STATE_PRESSED) ? o : NULL;
}

/* One press, delivered the way a finger delivers one.
 *
 * The point is the centre of the widget the document named, written into
 * g_board_pointer - which is the struct panel_display.c's CST816S driver
 * writes on the hardware and board_qemu.c's sim_control writes on the bench.
 * From here down nothing in this file is involved: LVGL reads the pointer,
 * panel_gesture.c sees the sample before any widget does (UI-3), the widget
 * takes the press, lumilang.c turns the click into the document's verb, and
 * main.c routes it. Returns 0, or non-zero if the named node is not on screen.
 */
static int deliver_tap(const char *id, int32_t hold, int32_t gap,
                       char *hit, size_t hitn, char *verb, size_t verbn,
                       int32_t *out_x, int32_t *out_y)
{
    lv_obj_t *t = find_target(id);
    if (!t) {
        return 1;
    }
    lv_area_t a;
    lv_obj_get_coords(t, &a);
    int32_t x = (int32_t) ((a.x1 + a.x2) / 2);
    int32_t y = (int32_t) ((a.y1 + a.y2) / 2);
    g_board_pointer.x = x;
    g_board_pointer.y = y;
    g_board_pointer.pressed = true;
    /* Three frames before anything is asked about the press: LVGL routes a
     * press on the read after the one that saw it go down, which is why the
     * bench holds a synthesised tap for 120 ms and why main.c caps the UI
     * loop's wait at 10 ms there. */
    pump_ms(s_tick_ms * 3);
    lv_obj_t *p = pressed_obj(lv_screen_active());
    if (!p) {
        p = pressed_obj(lv_layer_top());
    }
    if (p) {
        const char *n = (const char *) lv_obj_get_user_data(p);
        const char *tap = NULL, *change = NULL;
        lumilang_node_verbs(p, &tap, &change);
        snprintf(hit, hitn, "%s", n ? n : "");
        snprintf(verb, verbn, "%s", tap ? tap : "");
    } else {
        snprintf(hit, hitn, "%s", "");
        snprintf(verb, verbn, "%s", "");
    }
    if (hold > s_tick_ms * 3) {
        pump_ms(hold - s_tick_ms * 3);
    }
    g_board_pointer.pressed = false;
    pump_ms(gap);
    *out_x = x;
    *out_y = y;
    return 0;
}

/* One stroke, delivered the way a finger delivers one.
 *
 * @req UI-5
 *
 * The same pointer a tap is written into, moved while it is down, because
 * that is the only difference between the two as far as this panel is
 * concerned - and every layer that can claim a stroke claims it on the
 * strength of that movement. panel_gesture.c sees the samples first and may
 * take the stroke away from LVGL entirely; LVGL may convert it into a scroll
 * and then send the widget no click; and if neither happens the press becomes
 * an ordinary tap on release. A test that called an event handler could not
 * tell any of those three apart, which is the whole reason a step is a
 * coordinate here.
 *
 * `scrolled` comes back as the name of the view LVGL moved, read from the
 * input device's own scroll object rather than measured from the tree. The
 * distinction matters: a list that happened to move a pixel and a stroke that
 * LVGL decided *is* a scroll are different facts, and only the second one
 * suppresses the click.
 */
static int deliver_drag(const char *id, int32_t sx, int32_t sy,
                        int32_t dx, int32_t dy, int32_t gap,
                        char *hit, size_t hitn, char *verb, size_t verbn,
                        char *scrolled, size_t scrn,
                        int32_t *out_x, int32_t *out_y)
{
    if (id && id[0]) {
        lv_obj_t *o = find_target(id);
        if (!o) {
            return 1;
        }
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        sx = (int32_t) ((a.x1 + a.x2) / 2);
        sy = (int32_t) ((a.y1 + a.y2) / 2);
    }

    g_board_pointer.x = sx;
    g_board_pointer.y = sy;
    g_board_pointer.pressed = true;
    pump_ms(s_tick_ms * 3);

    lv_obj_t *p = pressed_obj(lv_screen_active());
    if (!p) {
        p = pressed_obj(lv_layer_top());
    }
    if (p) {
        const char *n = (const char *) lv_obj_get_user_data(p);
        const char *tap = NULL, *change = NULL;
        lumilang_node_verbs(p, &tap, &change);
        snprintf(hit, hitn, "%s", n ? n : "");
        snprintf(verb, verbn, "%s", tap ? tap : "");
    }

    /* Ten samples, because a finger is not a teleport: a stroke delivered as
     * one jump would cross every threshold in one read and tell us nothing
     * about which layer claims it first. */
    for (int i = 1; i <= 10; i++) {
        g_board_pointer.x = sx + dx * i / 10;
        g_board_pointer.y = sy + dy * i / 10;
        pump_ms(s_tick_ms * 2);
        if (!scrolled[0]) {
            lv_indev_t *indev = lv_indev_get_next(NULL);
            lv_obj_t *s = indev ? lv_indev_get_scroll_obj(indev) : NULL;
            if (s) {
                const char *n = (const char *) lv_obj_get_user_data(s);
                snprintf(scrolled, scrn, "%s", n ? n : "?");
            }
        }
    }

    g_board_pointer.pressed = false;
    pump_ms(gap);
    *out_x = sx + dx;
    *out_y = sy + dy;
    return 0;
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
    char e_name[96], e_file[128], e_target[96], e_hit[96], e_verb[96], e_follow[384];
    char e_scrolled[96];
    json_escape(name, e_name, sizeof(e_name));
    json_escape(file, e_file, sizeof(e_file));
    json_escape(target, e_target, sizeof(e_target));
    json_escape(hit, e_hit, sizeof(e_hit));
    json_escape(verb, e_verb, sizeof(e_verb));
    json_escape(scrolled, e_scrolled, sizeof(e_scrolled));
    json_escape(follow ? follow : "", e_follow, sizeof(e_follow));

    printf("@@STEP {\"i\":%d,\"file\":\"%s\",\"name\":\"%s\",\"do\":\"%s\","
           "\"target\":\"%s\",\"hit\":\"%s\",\"verb\":\"%s\","
           "\"scrolled\":\"%s\",\"x\":%d,\"y\":%d,"
           "\"at_home\":%s,\"set\":\"%s\",\"apps\":%d,\"ms\":%lld,"
           "\"follow\":\"%s\",\"restarts\":%d,\"installs\":%d,\"aborts\":%d,"
           "\"ota_state\":%d,\"ota_confirmed\":%s,\"ota_fetches\":%d,"
           "\"store_calls\":%d,\"backlight\":%s,\"display\":\"%s\","
           "\"lv_used_pct\":%d}\n",
           (int) index, e_file, e_name, action, e_target, e_hit, e_verb,
           e_scrolled, (int) x, (int) y,
           plug_at_home() ? "true" : "false", g_plug_set_id, (int) g_plug_count,
           (long long) (esp_timer_get_time() / 1000), e_follow,
           fake_restart_count(), fake_ota_install_count(), fake_ota_abort_count(),
           fake_ota_state(), fake_ota_confirmed() ? "true" : "false",
           fake_ota_fetch_count(), fake_https_call_count(),
           host_board_backlight() ? "true" : "false",
           /* What the panel is doing, which is not what its backlight is
            * doing: a reflective panel's "off" is the updates stopping and
            * its light never moves. @req UI-13 */
           wake_present_name(panel_present()),
           (int) host_os_lv_used_pct());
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
    host_board_reset();
    host_board_set_shape(str(run, "shape", "rect"));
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
    fake_nvs_put_str("prefs", "nav", nav);   /* panel_config.c's PREFS_NS */

    cJSON *wifi = cJSON_GetObjectItem(run, "wifi");
    if (wifi) {
        if (flag(wifi, "creds", true)) {
            fake_nvs_put_str("wifi", "ssid", str(wifi, "ssid", "workshop"));
            fake_nvs_put_str("wifi", "pass", str(wifi, "pass", "hunter2"));
        }
        if (flag(wifi, "join", false)) {
            fake_wifi_join_succeeds(0x0A00A8C0u);      /* 192.168.0.10 */
        }
    }

    /* What survived the restart. NVS is the only thing that does, which is the
     * whole of what NVS is for - so an image that boots following a channel is
     * an image whose previous image wrote that channel, carried here as the
     * string it wrote and not as a fact this scenario asserts twice. */
    cJSON *nvs = cJSON_GetObjectItem(run, "nvs"), *row = NULL;
    cJSON_ArrayForEach(row, nvs) {
        if (cJSON_GetArraySize(row) == 3) {
            fake_nvs_put_str(cJSON_GetArrayItem(row, 0)->valuestring,
                             cJSON_GetArrayItem(row, 1)->valuestring,
                             cJSON_GetArrayItem(row, 2)->valuestring);
        }
    }

    cJSON *ota = cJSON_GetObjectItem(run, "ota");
    if (ota) {
        if (flag(ota, "probation", false)) {
            fake_ota_set_state(1 /* ESP_OTA_IMG_PENDING_VERIFY */);
        }
    }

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
    pump_ms(settle_ms);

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
        char hit_name[96] = "", verb_name[96] = "", target_seen[96] = "";
        char scrolled[96] = "";
        int32_t x = -1, y = -1;

        s_step_now = index;
        snprintf(s_step_name, sizeof(s_step_name), "%s", name);

        cJSON *taps = cJSON_GetObjectItem(st, "taps");
        int32_t n_taps = cJSON_GetArraySize(taps);

        if (!strcmp(action, "tap") && n_taps > 0) {
            /* Several taps, one picture. "Use the calculator" is one step to a
             * person and four presses to a panel, and a screenshot after each
             * digit would be four pictures of a keypad with a different number
             * on it - which is a slower way of saying the same thing. What
             * every one of them is is a coordinate; nothing here shortcuts. */
            cJSON *one = NULL;
            cJSON_ArrayForEach(one, taps) {
                if (!cJSON_IsString(one)) {
                    continue;
                }
                if (deliver_tap(one->valuestring, hold, num(st, "gap_ms", 200),
                                hit_name, sizeof(hit_name),
                                verb_name, sizeof(verb_name), &x, &y) != 0) {
                    fprintf(stderr, "scenario: step %d (%s) taps '%s', which "
                                    "is not on this screen.\n",
                            (int) index, name, one->valuestring);
                    rc = 3;
                    break;
                }
                snprintf(target_seen, sizeof(target_seen), "%s",
                         one->valuestring);
            }
            if (rc) {
                break;
            }
            pump_ms(after);
        } else if (!strcmp(action, "tap")) {
            lv_obj_t *t = target[0] ? find_target(target) : NULL;
            if (target[0] && !t) {
                fprintf(stderr, "scenario: step %d (%s) taps '%s', which is not "
                                "on this screen. The tree dump of the step "
                                "before it says what is.\n",
                        (int) index, name, target);
                rc = 3;
                break;
            }
            (void) t;
            deliver_tap(target, hold, after, hit_name, sizeof(hit_name),
                        verb_name, sizeof(verb_name), &x, &y);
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
        } else if (!strcmp(action, "wait")) {
            pump_ms(num(st, "ms", 1000));
        } else if (!strcmp(action, "shot")) {
            pump_ms(after);
        } else {
            fprintf(stderr, "scenario: step %d has no such action: %s\n",
                    (int) index, action);
            rc = 2;
            break;
        }

        lv_refr_now(NULL);
        step_record(index, file, name, action,
                    target_seen[0] ? target_seen : target,
                    hit_name, verb_name, scrolled, x, y);
        lumilang_dump_tree(lv_screen_active());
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

    /* What the next image inherits. A restart is not modelled here - fake
     * esp_restart() ends the calling task and does not re-enter app_main(),
     * because a harness that did would be modelling a bootloader - so the
     * handover is a fact printed for scenario.py to carry into the next
     * process: the channel this panel is now following, and the slot state the
     * bootloader would have left behind. */
    printf("@@HANDOVER {\"follow\":\"%s\",\"ota_state\":%d,\"restarts\":%d,"
           "\"installs\":%d,\"set\":\"%s\"}\n",
           fake_nvs_get_str("ota", "url") ? fake_nvs_get_str("ota", "url") : "",
           fake_ota_state(), fake_restart_count(), fake_ota_install_count(),
           g_plug_set_id);
    fflush(stdout);
    cJSON_Delete(run);
    return rc;
}
