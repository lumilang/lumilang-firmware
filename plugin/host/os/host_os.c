/* @req PLG-30
 *
 * Tier 2b: the operating system, booted on this machine.
 *
 * Tier 1 runs a plugin's own code and tier 2 draws a plugin's view. Neither
 * of them boots the product. The product is panel/main/ - the boot order in
 * main.c, the configuration handshake, the provisioning screens, the store,
 * the OTA watch task - and until this file existed all of that ran only under
 * QEMU, which made the least-covered part of the tree the one with the
 * slowest loop.
 *
 * Nothing about it was target-specific except its bindings. So: app_main() is
 * called here, unchanged, with panel/main compiled unchanged; the panel is
 * plugin/host/board/host_board.c answering board.h; the platform is
 * plugin/host/platform/ answering NVS, Wi-Fi, OTA and time; and the set table
 * comes out of the same composer the firmware build uses. There is no
 * `#ifdef HOST` anywhere in panel/main and there must not be - the seam is
 * board.h and the shim headers, and a third seam is a decision to be argued
 * for in a diff rather than reached for in a hurry.
 *
 * What a scenario is, is the state of the doubles at the moment app_main() is
 * called. A board that has been probed and provisioned is a store with a
 * `panelcfg` namespace and two `wifi` keys in it; a fresh board is the same
 * store, empty. That is the whole of it, and it is why the fresh-board path -
 * thirty seconds of waiting for a configuration on the console - costs no
 * wall time at all: the clock is the harness's and nothing here sleeps.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lvgl.h"

#include "esp_timer.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"
#include "freertos/task.h"
#include "host_board.h"
#include "host_os_env.h"
#include "panel.h"
#include "platform.h"
#include "plug.h"
#include "png_write.h"

void app_main(void);

/* ------------------------------------------------------- the watchdog
 *
 * LVGL halts rather than returning when an allocation fails: LV_ASSERT_MALLOC
 * is LV_ASSERT_HANDLER is `while(1);`, which is the right default on a panel -
 * a device that carries on with a NULL widget pointer draws garbage and then
 * crashes somewhere unrelated - and is a hang here. Nothing gives the baton
 * back, so the driver never regains control and the run looks like a build
 * that never finished.
 *
 * So: a wall-clock alarm, and a message that says where the heap was when it
 * stopped. Exit 6 means "the OS stopped and did not come back", which is a
 * result rather than a timeout.
 *
 * Two readings, because one of them is always misleading. The figure taken
 * before the pump is the honest one and it is stale: a whole frame happens
 * inside one pump - three screens created, a set started, a document rendered
 * - so "16% used before frame 0" says nothing about the allocation that
 * failed. The figure read inside the handler is the interesting one and it is
 * taken from a signal, while LVGL's allocator is the thing that has just
 * failed; it walks the pool read-only and has been reliable here, but it is
 * printed second and labelled, rather than being the number a person reads
 * first.
 */
static volatile int s_lv_used, s_lv_biggest, s_lv_total, s_frame;

static void on_alarm(int sig)
{
    (void) sig;
    lv_mem_monitor_t now;
    lv_mem_monitor(&now);
    char msg[768];
    int n = snprintf(msg, sizeof(msg),
        "\nos: the OS stopped and did not give the harness control back.\n"
        "  before frame %d: LVGL heap %d%% used, largest free block %d of %d bytes\n"
        "  right now:       LVGL heap %d%% used, largest free block %u, "
        "%u free in %u fragment(s)\n"
        "  The usual cause is LVGL running out of its own pool: LV_ASSERT_MALLOC\n"
        "  halts in `while(1)` rather than returning NULL, so a screen that does\n"
        "  not fit stops the panel where it stands. The pool is\n"
        "  CONFIG_LV_MEM_SIZE_KILOBYTES out of the target's sdkconfig, so this\n"
        "  is the panel's heap and not the host's.\n",
        s_frame, s_lv_used, s_lv_biggest, s_lv_total,
        (int) now.used_pct, (unsigned) now.free_biggest_size,
        (unsigned) now.free_size, (unsigned) now.frag_pct);
    ssize_t ignored = write(2, msg, (size_t) (n > 0 ? n : 0));
    (void) ignored;
    _exit(6);
}

/* ---------------------------------------------------------------- driver */

static void usage(void)
{
    fprintf(stderr,
        "usage: os --size WxH [--shape rect|round] [--app ID] [--png PATH]\n"
        "          [--screen lock|clock|wifi] [--ap SSID[:RSSI[:open]]]\n"
        "          [--max-nodes N]\n"
        "          [--version V] [--project NAME] [--settle MS] [--no-tree]\n"
        "          [--fresh] [--no-creds] [--ssid S] [--join|--no-join]\n"
        "          [--watchdog SECONDS]\n"
        "          [--manifest URL=BODY] [--probation] [--rotate]\n");
}

/* One frame's worth of forward motion: pump whatever the OS's own tasks are
 * waiting on and advance the harness clock by one 30 fps tick. Every settle
 * loop in this file wants exactly this. */
static void pump_tick(void)
{
    host_task_pump();
    host_clock_advance_us(33 * 1000);
}

/* `ms` milliseconds of pump_tick(), bounded by wall-clock time - the shape
 * the boot settle loop below uses, minus that loop's own frame-count and
 * heap-watermark bookkeeping, which nothing else in this file needs. */
static void pump_ms(int ms)
{
    int64_t at = esp_timer_get_time() / 1000;
    while (esp_timer_get_time() / 1000 - at < ms) {
        pump_tick();
    }
}

/* @req UI-18. What --rotate checks: the application-level half of a live
 * rotation - lumilang's cached classification, whatever document is on the
 * glass being told to lay out again - without a board (see the @@PANEL
 * "classes" field before and after; ui_settings_event() calls
 * plug_refresh() itself once the rotation is applied).
 * The real entry point a finger reaches is ui_settings.c's "sys.orient"
 * verb (the same string V_ORIENT names privately), not a hand-rolled call
 * to panel_orient_apply_live(), so this is the shipped Rotate row's own
 * code path, sheet or no sheet.
 *
 * Takes the flag and exits directly on failure, rather than being wrapped
 * in `if (rotate)` with a `return 7` main() would have to check, so this
 * one new flag costs main() no extra branch of its own - the same
 * `_exit()`-on-failure idiom on_alarm() already uses above, for the same
 * reason: nothing after the call in main() needs to run either way. */
static void host_os_apply_rotate(bool rotate)
{
    if (!rotate) {
        return;
    }
    if (!ui_settings_event("sys.orient")) {
        fprintf(stderr, "--rotate: ui_settings_event(\"sys.orient\") "
                        "said it has no handler for that verb\n");
        exit(7);
    }
    /* Closed again, same as a person tapping out of settings: the app
     * underneath is what this flag is actually asking about (UI-22 keeps it
     * undrawn, not unchanged, while the sheet is up), and the sheet's own
     * document redraws correctly regardless - it is one more
     * lumilang_load_into() call, made on every settings action already. */
    ui_settings_event("sys.close");
    /* A second of settling, the same way the boot settle loop above does,
     * so anything that ticks on its own gets the chance too. */
    pump_ms(1000);
}

int main(int argc, char **argv)
{
    int w = 320, h = 240, settle_ms = 3000, want_tree = 1, watchdog_s = 20;
    const char *shape = "rect";
    const char *app_id = NULL;
    const char *png = NULL;
    const char *version = "0.1.0+hosted";
    const char *project = "panel";
    const char *ssid = "workshop";
    const char *manifest = NULL;
    /* Which of the panel's own screens to leave on the glass. @req UI-10
     *
     * Without this the OS tier could photograph exactly one screen: whatever
     * plug_home() put up, because the boot ends by handing the glass to the
     * set. The provisioning screens were unphotographable and therefore
     * ungradeable - lumilang/uicheck.py takes a tree dump and there was no way
     * to produce one of a lock screen - which is a large part of why they
     * were still hand-built LVGL long after everything else was a document.
     *
     * It is a scenario like the others, not a debug hook: "the person tapped
     * through to the clock" is a state the panel is genuinely in, and the
     * screen it produces is the same one a finger would have produced,
     * rendered by the same call. */
    const char *screen = NULL;
    const char *aps[16];
    int n_aps = 0;
    /* The stated widget ceiling, as a scenario rather than as a constant.
     * @req CAP-1
     *
     * lumilang.c derives one from the pool when nothing says otherwise, which is
     * the right default and is also a number too large to reach on purpose -
     * so the refusal path, which is the half of CAP-1 that was still owed,
     * would have no test. Setting it here makes "this document does not fit
     * this device" a state a scenario can be in, and what a person sees when
     * it happens - the screen that was already up, unchanged, and a line
     * saying which document was too big - is the thing DEV-9 is asking for.
     * A board will eventually carry its own number for the same reason a
     * board carries its own pin map; this is where that number would arrive. */
    int max_nodes = 0;
    bool provisioned = true, creds = true, join = false, probation = false;
    bool rotate = false;   /* @req UI-18; see host_os_apply_rotate() above. */

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &w, &h) != 2) {
                usage();
                return 2;
            }
        }
        else if (!strcmp(a, "--shape") && i + 1 < argc)   shape = argv[++i];
        else if (!strcmp(a, "--app") && i + 1 < argc)     app_id = argv[++i];
        else if (!strcmp(a, "--png") && i + 1 < argc)     png = argv[++i];
        else if (!strcmp(a, "--version") && i + 1 < argc) version = argv[++i];
        else if (!strcmp(a, "--project") && i + 1 < argc) project = argv[++i];
        else if (!strcmp(a, "--ssid") && i + 1 < argc)    ssid = argv[++i];
        else if (!strcmp(a, "--manifest") && i + 1 < argc) manifest = argv[++i];
        else if (!strcmp(a, "--screen") && i + 1 < argc)   screen = argv[++i];
        else if (!strcmp(a, "--max-nodes") && i + 1 < argc) max_nodes = atoi(argv[++i]);
        else if (!strcmp(a, "--ap") && i + 1 < argc) {
            /* A network the radio can see: SSID[:RSSI[:open]]. Repeatable,
             * because what the network picker looks like is a question about
             * how many networks answered - one row and eight rows are
             * different screens, and only one of them can be graded for a
             * scrolling list. Scripted rather than measured for the reason
             * every other double here is: an unscripted outcome is a refusal,
             * and esp_wifi_scan_start() with nothing added answers
             * ESP_ERR_NOT_FOUND rather than an empty list. */
            if (n_aps < (int) (sizeof(aps) / sizeof(aps[0]))) {
                aps[n_aps++] = argv[++i];
            } else {
                fprintf(stderr, "at most %d --ap\n",
                        (int) (sizeof(aps) / sizeof(aps[0])));
                return 2;
            }
        }
        else if (!strcmp(a, "--settle") && i + 1 < argc)  settle_ms = atoi(argv[++i]);
        else if (!strcmp(a, "--watchdog") && i + 1 < argc) watchdog_s = atoi(argv[++i]);
        else if (!strcmp(a, "--fresh"))                   provisioned = false;
        else if (!strcmp(a, "--no-creds"))                creds = false;
        else if (!strcmp(a, "--join"))                    join = true;
        else if (!strcmp(a, "--no-join"))                 join = false;
        else if (!strcmp(a, "--probation"))               probation = true;
        else if (!strcmp(a, "--no-tree"))                 want_tree = 0;
        else if (!strcmp(a, "--rotate"))                  rotate = true;
        else { usage(); return 2; }
    }

    /* Everything refusing, and then exactly what this run asked for. The
     * order matters: reset first, so a flag that is absent is a refusal
     * rather than whatever the last run left behind. */
    fake_platform_reset_all();
    host_board_reset();
    host_board_set_shape(shape);
    host_clock_set_us(0);

    lumilang_set_max_nodes(max_nodes);
    fake_app_desc(version, project);
    if (probation) {
        /* An image the bootloader has not been told about yet - OTA-4's
         * probation. main.c confirms it only once the panel has proved it can
         * still reach the network. */
        fake_ota_set_state(1 /* ESP_OTA_IMG_PENDING_VERIFY */);
    }
    if (provisioned) {
        host_os_store_board(w, h, "dlc35010r");
    }
    if (creds) {
        fake_nvs_put_str("wifi", "ssid", ssid);
        fake_nvs_put_str("wifi", "pass", "hunter2");
    }
    if (join) {
        fake_wifi_join_succeeds(0x0A00A8C0u);      /* 192.168.0.10 */
    }
    /* After the reset, not while the arguments are read: reset_all() empties
     * the scan list, so a network added during parsing would be a network the
     * radio then could not see. */
    for (int i = 0; i < n_aps; i++) {
        char buf[80];
        snprintf(buf, sizeof(buf), "%s", aps[i]);
        char *r = strchr(buf, ':');
        int rssi = -55;
        bool open = false;
        if (r) {
            *r++ = '\0';
            char *o = strchr(r, ':');
            if (o) {
                *o++ = '\0';
                open = !strcmp(o, "open") || !strcmp(o, "1");
            }
            rssi = atoi(r);
        }
        fake_wifi_add_ap(buf, (int8_t) rssi, open);
    }
    if (manifest) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s", manifest);
        char *eq = strchr(buf, '=');
        if (!eq) {
            fprintf(stderr, "--manifest wants URL=BODY\n");
            return 2;
        }
        *eq = '\0';
        fake_ota_manifest(buf, eq + 1);
    }

    /* The product's own entry point, called the way the ESP-IDF startup code
     * calls it and with nothing between. */
    app_main();

    /* Let it settle. main.c's lvgl_task is a for(;;) that ends in
     * vTaskDelay(), so it never finishes and hp_settle()'s "until nothing is
     * left" is the wrong question here - a panel is never done. The right one
     * is bounded: run frames until the clock has moved by `settle_ms` *since
     * app_main() returned*, which is what a person watching a boot would have
     * waited after it came up.
     *
     * Since, and not from zero, because app_main() can spend harness time of
     * its own: an unprovisioned board waits thirty seconds on the console for
     * a configuration before it will drive a pin map it is only guessing at,
     * and measuring the settle from zero would leave that boot with no frames
     * at all and a picture of whatever was on the screen before the first
     * one. */
    int frames = 0;
    int64_t boot_ms = esp_timer_get_time() / 1000;
    signal(SIGALRM, on_alarm);
    if (watchdog_s > 0) {
        alarm((unsigned) watchdog_s);
    }
    while (esp_timer_get_time() / 1000 - boot_ms < settle_ms) {
        lv_mem_monitor_t m;
        lv_mem_monitor(&m);
        s_lv_used = (int) m.used_pct;
        s_lv_biggest = (int) m.free_biggest_size;
        s_lv_total = (int) m.total_size;
        s_frame = frames;
        pump_tick();
        frames++;
        if (frames > 100000) {
            fprintf(stderr, "os: the boot did not settle in %d frames\n", frames);
            return 5;
        }
    }
    host_task_pump();
    alarm(0);

    host_os_apply_rotate(rotate);

    const plug_entry_t *app = app_id ? plug_open(app_id) : NULL;
    if (app_id && !app) {
        fprintf(stderr, "no app %s in this set\n", app_id);
        return 3;
    }
    if (app) {
        host_task_pump();
    }

    /* After the set has had the glass, because that is the order a person
     * meets these screens in: the panel boots into its app, and the lock
     * screen is what they come back to. Rendering it before plug_home() would
     * photograph a screen the next call was about to delete. */
    if (screen) {
        if (!strcmp(screen, "lock"))       ui_lock_show();
        else if (!strcmp(screen, "clock")) ui_clock_show();
        else if (!strcmp(screen, "wifi"))  ui_wifi_show();
        else {
            fprintf(stderr, "no screen '%s': lock, clock or wifi\n", screen);
            return 3;
        }
        /* Long enough for the screens that ask the radio something - the
         * network picker starts its first scan a second and a half in, and a
         * picture of it taken before that is a picture of "Looking for
         * networks..." and nothing else. */
        pump_ms(2500);
    }

    if (!host_board_rgb()) {
        fprintf(stderr, "os: the OS never brought a panel up - nothing to "
                        "draw. panel_config_load() found no configuration it "
                        "would accept.\n");
        return 4;
    }
    lv_refr_now(NULL);

    /* How much of LVGL's heap the OS is holding.
     *
     * plugin/host/README.md says this harness has no memory pressure, and for
     * the C heap that is true - glibc on a machine with gigabytes is not
     * IDF's heap with 96 KB left. It is *not* true of LVGL's, and that is
     * worth knowing: CONFIG_LV_MEM_SIZE_KILOBYTES comes out of the target's
     * own sdkconfig through plugin/host/lvconf.py, so LVGL allocates from a
     * pool of exactly the size it has on the panel. A screen that does not
     * fit there does not fit there either. */
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);

    /* The state a person would want to see, as protocol rather than as a log
     * line, for the reason main.c gives about @@READY: a log level is a knob
     * an operator turns and a marker that disappears when they turn it down
     * is a marker the harness cannot rely on. */
    printf("@@OS {\"booted\":true,\"frames\":%d,\"ms\":%lld,"
           "\"backlight\":%s,\"backlight_changes\":%d,\"set\":\"%s\","
           "\"apps\":%d,\"dpi\":%d,\"restarts\":%d,"
           "\"wifi_starts\":%d,\"wifi_connects\":%d,\"ota_state\":%d,"
           "\"ota_confirmed\":%s,\"sntp\":%d,\"nvs_entries\":%d,"
           "\"tasks\":%d,\"max_nodes\":%d,\"fit_nodes\":%d,"
           "\"lv_used_pct\":%d,\"lv_free_biggest\":%u,"
           "\"lv_total\":%u,\"portal\":%s,\"ap_ssid\":\"%s\","
           "\"sta_ssid\":\"%s\",\"screen\":\"%s\",\"epd_grey\":%u}\n",
           frames, (long long) (esp_timer_get_time() / 1000),
           host_board_backlight() ? "true" : "false",
           host_board_backlight_changes(), g_plug_set_id,
           (int) g_plug_count, lumilang_dpi(), fake_restart_count(),
           fake_wifi_start_count(), fake_wifi_connect_count(),
           fake_ota_state(), fake_ota_confirmed() ? "true" : "false",
           fake_sntp_init_count(), fake_nvs_entry_count(),
           host_task_pending(), lumilang_max_nodes(), lumilang_fit_nodes(),
           (int) mon.used_pct,
           (unsigned) mon.free_biggest_size, (unsigned) mon.total_size,
           fake_httpd_running() ? "true" : "false", fake_wifi_ap_ssid(),
           fake_wifi_sta_ssid(), screen ? screen : "", (unsigned) host_board_epd_grey());
    fflush(stdout);

    if (want_tree) {
        lumilang_dump_tree(lv_screen_active());
    } else {
        lumilang_dump_panel();
    }
    if (png) {
        char path[512];
        snprintf(path, sizeof(path), "%s-%dx%d.png", png,
                 host_board_width(), host_board_height());
        if (!png_write_rgb(path, host_board_rgb(), host_board_width(),
                           host_board_height())) {
            fprintf(stderr, "could not write %s\n", path);
            return 4;
        }
        printf("@@PNG {\"path\":\"%s\",\"w\":%d,\"h\":%d}\n", path,
               host_board_width(), host_board_height());
    }
    fflush(stdout);
    return 0;
}
