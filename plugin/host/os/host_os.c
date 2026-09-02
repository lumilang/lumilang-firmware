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
#include "lumilang.h"
#include "lumilang_dump.h"
#include "freertos/task.h"
#include "host_board.h"
#include "panel.h"
#include "platform.h"
#include "plug.h"
#include "png_write.h"

void app_main(void);

/* ----------------------------------------------------------- the scenario */

/* A board the probe has measured. Every key is the one panel_config.c reads,
 * written from here rather than through panel_config_store() on purpose: a
 * scenario that had to go through the OS's own writer could only ever
 * describe boards the OS's own writer can produce, and the interesting cases
 * - a namespace with no `id`, an rgb map with no pixel clock, a width of
 * zero - are exactly the ones it cannot. */
static void store_board(int w, int h, const char *id)
{
    fake_nvs_put_str("panelcfg", "id", id);
    fake_nvs_put_str("panelcfg", "ctrl", "ILI9488");
    fake_nvs_put_i32("panelcfg", "bus", (int32_t) PANEL_BUS_I80);
    fake_nvs_put_i32("panelcfg", "w", w);
    fake_nvs_put_i32("panelcfg", "h", h);
    fake_nvs_put_i32("panelcfg", "dw", 16);
    static const int sig[7] = {18, 48, 45, -1, -1, 46, -1};
    for (int i = 0; i < 7; i++) {
        char k[8];
        snprintf(k, sizeof(k), "s%d", i);
        fake_nvs_put_i32("panelcfg", k, sig[i]);
    }
    static const int data[16] = {47, 21, 14, 13, 12, 11, 10, 9,
                                 3, 8, 16, 15, 7, 6, 5, 4};
    for (int i = 0; i < 16; i++) {
        char k[8];
        snprintf(k, sizeof(k), "d%d", i);
        fake_nvs_put_i32("panelcfg", k, data[i]);
    }
    fake_nvs_put_u8("panelcfg", "swap_xy", 1);
    fake_nvs_put_u8("panelcfg", "mirror_y", 1);
    fake_nvs_put_u8("panelcfg", "bgr", 1);
    fake_nvs_put_i32("panelcfg", "tsda", 38);
    fake_nvs_put_i32("panelcfg", "tscl", 39);
}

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
        "          [--version V] [--project NAME] [--settle MS] [--no-tree]\n"
        "          [--fresh] [--no-creds] [--ssid S] [--join|--no-join]\n"
        "          [--watchdog SECONDS]\n"
        "          [--manifest URL=BODY] [--probation]\n");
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
    bool provisioned = true, creds = true, join = false, probation = false;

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
        else if (!strcmp(a, "--settle") && i + 1 < argc)  settle_ms = atoi(argv[++i]);
        else if (!strcmp(a, "--watchdog") && i + 1 < argc) watchdog_s = atoi(argv[++i]);
        else if (!strcmp(a, "--fresh"))                   provisioned = false;
        else if (!strcmp(a, "--no-creds"))                creds = false;
        else if (!strcmp(a, "--join"))                    join = true;
        else if (!strcmp(a, "--no-join"))                 join = false;
        else if (!strcmp(a, "--probation"))               probation = true;
        else if (!strcmp(a, "--no-tree"))                 want_tree = 0;
        else { usage(); return 2; }
    }

    /* Everything refusing, and then exactly what this run asked for. The
     * order matters: reset first, so a flag that is absent is a refusal
     * rather than whatever the last run left behind. */
    fake_platform_reset_all();
    host_board_reset();
    host_board_set_shape(shape);
    host_clock_set_us(0);

    fake_app_desc(version, project);
    if (probation) {
        /* An image the bootloader has not been told about yet - OTA-4's
         * probation. main.c confirms it only once the panel has proved it can
         * still reach the network. */
        fake_ota_set_state(1 /* ESP_OTA_IMG_PENDING_VERIFY */);
    }
    if (provisioned) {
        store_board(w, h, "dlc35010r");
    }
    if (creds) {
        fake_nvs_put_str("wifi", "ssid", ssid);
        fake_nvs_put_str("wifi", "pass", "hunter2");
    }
    if (join) {
        fake_wifi_join_succeeds(0x0A00A8C0u);      /* 192.168.0.10 */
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
        host_task_pump();
        host_clock_advance_us(33 * 1000);
        frames++;
        if (frames > 100000) {
            fprintf(stderr, "os: the boot did not settle in %d frames\n", frames);
            return 5;
        }
    }
    host_task_pump();
    alarm(0);

    const plug_entry_t *app = app_id ? plug_open(app_id) : NULL;
    if (app_id && !app) {
        fprintf(stderr, "no app %s in this set\n", app_id);
        return 3;
    }
    if (app) {
        host_task_pump();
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
           "\"tasks\":%d,\"lv_used_pct\":%d,\"lv_free_biggest\":%u,"
           "\"lv_total\":%u,\"portal\":%s,\"ap_ssid\":\"%s\","
           "\"sta_ssid\":\"%s\"}\n",
           frames, (long long) (esp_timer_get_time() / 1000),
           host_board_backlight() ? "true" : "false",
           host_board_backlight_changes(), g_plug_set_id,
           (int) g_plug_count, lumilang_dpi(), fake_restart_count(),
           fake_wifi_start_count(), fake_wifi_connect_count(),
           fake_ota_state(), fake_ota_confirmed() ? "true" : "false",
           fake_sntp_init_count(), fake_nvs_entry_count(),
           host_task_pending(), (int) mon.used_pct,
           (unsigned) mon.free_biggest_size, (unsigned) mon.total_size,
           fake_httpd_running() ? "true" : "false", fake_wifi_ap_ssid(),
           fake_wifi_sta_ssid());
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
