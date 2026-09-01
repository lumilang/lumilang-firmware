/* @req HW-1
 *
 * What a board does once the probe has told it what it is.
 *
 * The order here is the whole design. The panel comes up first, because a
 * board that shows nothing while it thinks about Wi-Fi looks broken. Wi-Fi
 * comes second and does not block: a panel with no network is still a panel.
 * The clock waits for the network because it has to. And confirming the
 * firmware comes last, once enough of the system has proved it works that
 * keeping it is a better bet than rolling back.
 */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "panel.h"

static const char *TAG = "panel";

void ui_clock_sync_time(void);
void panel_ota_confirm(void);

static volatile bool s_net_up;
static bool s_watching;

void ui_ota_progress(int pct, const char *state);

static void on_wifi(bool connected)
{
    s_net_up = connected;
    if (!connected) {
        return;
    }
    ui_clock_sync_time();
    /* Started on the first connection and never again: the watch task handles
     * losing the network by itself, and a second one would double the polling
     * every time a router hiccups. */
    if (!s_watching) {
        s_watching = true;
        panel_ota_watch_start(ui_ota_progress);
    }
}

/* LVGL wants one thread and only one. Everything that touches a widget runs
 * here; everything else leaves a value behind for a timer to pick up. */
static void lvgl_task(void *arg)
{
    ui_clock_create();
    ui_lock_create();
    ui_wifi_create();
    /* A board with no credentials comes up on the screen that fixes that.
     * Reading NVS rather than waiting for the radio is what lets this be
     * decided here, before panel_wifi_start() has been called - and it is the
     * same question that decides whether the access point goes up, so the two
     * routes cannot disagree about whether this board is provisioned. */
    if (panel_wifi_have_creds()) {
        ui_lock_show();
    } else {
        ui_wifi_show();
    }
    panel_display_backlight(true);

    /* What has to be true before an image is kept.
     *
     * "The panel drew something" was the old answer and it is the wrong one,
     * because it is not the property whose loss cannot be undone. The
     * bootloader's rollback catches an image that crashes. It does not catch
     * an image that boots, draws a screen, marks itself valid and cannot
     * reach the network - and that image is the real brick: it works, it is
     * permanent, and no future update can ever reach it to replace it. A
     * device is recoverable exactly as long as it can still be updated, so
     * that is the thing probation has to test.
     *
     * The exception is a board with no credentials at all. It has nothing to
     * connect to, so demanding a connection would refuse every image on a
     * fresh board - and rolling back would only reach an equally unprovisioned
     * one. A panel in that state is reachable by the person standing at it,
     * which is the recoverable case, so it confirms.
     *
     * An image that meets neither is simply never confirmed. It keeps running
     * - it may be perfectly usable - and the next reboot returns to the last
     * image that could reach the network. Nothing here forces that reboot:
     * the conservative action is to do nothing and let the fault be undone by
     * the first thing that restarts the board. @req OTA-4 */
    bool confirmed = false;
    int ticks = 0;

    for (;;) {
        uint32_t wait = lv_timer_handler();
        if (wait > 100) {
            wait = 100;
        }
        vTaskDelay(pdMS_TO_TICKS(wait ? wait : 5));
        if (confirmed || ++ticks <= 600) {
            continue;
        }
        if (s_net_up || !panel_wifi_have_creds()) {
            panel_ota_confirm();
            confirmed = true;
        } else if (ticks == 601 || ticks % 3000 == 0) {
            ESP_LOGW(TAG, "this image has not reached the network, so it is "
                          "not being confirmed - it keeps running, and a "
                          "reboot returns to the last image that could");
        }
    }
}

void app_main(void)
{
    panel_config_t cfg;
    esp_err_t got = panel_config_load(&cfg);
    panel_config_report(&cfg);

    /* The console comes up before the panel does, and says who this board is
     * before anything is driven. That ordering is the point: the flashing page
     * has just written this image over the probe - erasing, in the process,
     * whatever the probe stored - and is holding the configuration it measured.
     * It needs to know which board answered before it sends a pin map to it.
     * @req WEB-3 */
    panel_setup_start(got == ESP_OK);
    panel_setup_announce(&cfg);

    if (got != ESP_OK) {
        ESP_LOGW(TAG, "running on a compiled-in board description. Flash the "
                      "probe, run it once, and flash this again to replace it "
                      "with what the hardware actually says.");
        /* And wait, briefly, before doing it. A configuration is on its way
         * from the page in the ordinary case, and starting the compiled-in pin
         * map first means driving sixteen pins on a guess about hardware
         * nobody has identified - which is the one thing the probe refuses to
         * do without asking. If nothing arrives, the fallback still runs: a
         * panel on a wall whose store was erased has nobody to answer, and is
         * better off showing something and saying so. */
        if (panel_setup_wait(30)) {
            /* A stored configuration restarts the board, so reaching here
             * means the wait ended some other way. */
            panel_config_load(&cfg);
            panel_config_report(&cfg);
        }
    }

    if (panel_display_start(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "the panel did not come up - nothing else here is "
                      "useful without it");
        return;
    }

    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8192, NULL, 5, NULL, 0);

    /* Started after the UI exists, so the first connection callback has
     * something to draw on. */
    panel_wifi_start(on_wifi);
}
