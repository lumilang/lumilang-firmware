/* @req HW-1 @req OTA-4
 *
 * The one road from boot to a board's pins. It is a table of steps so a host
 * test can watch each one: with no board known, the display and the
 * coprocessor steps must not run, whatever else does.
 */
#include "crash_report.h"
#include "esp_attr.h"
#include "esp_log.h"

#include "panel.h"
#include "panel_wdog.h"

static const char *TAG = "boot";

#define DISPLAY_TRIES 3
#define TRIES_MAGIC 0x54525953u   /* "TRYS": the count survived a reset, not power-on noise */
enum { TRY_NONE, TRY_RUNS, TRY_FAILED };   /* the display starts or draws its first screen; this start gave up on it */
static RTC_NOINIT_ATTR struct { uint32_t magic, phase, count; } s_tries;   /* count: starts in a row that failed there */
static bool s_dark;

bool panel_display_dark(void) { return s_dark; }

void panel_boot_failed(const char *cause)
{
    s_tries.phase = TRY_FAILED;
    crash_report_restart(cause);
}

void panel_boot_overdue(void)
{
    if (s_tries.phase == TRY_RUNS) {
        s_tries.phase = TRY_FAILED;
    }
    crash_report_restart("the start did not finish");
}

/* Only the display's own part counts: not a fault elsewhere in the start, nor a restart somebody asked for. */
static bool last_try_failed(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    return s_tries.magic == TRIES_MAGIC
        && (s_tries.phase == TRY_FAILED ? why == ESP_RST_SW : s_tries.phase == TRY_RUNS && reset_was_fault(why));
}

void panel_display_boot(esp_err_t (*start)(const panel_config_t *config), void (*dark)(const panel_config_t *config),
                        const panel_config_t *config)
{
    s_tries.count = last_try_failed() ? s_tries.count + 1 : 0;
    s_tries.magic = TRIES_MAGIC;
    s_tries.phase = TRY_RUNS;
    panel_boot_guard_start();
    bool tried = s_tries.count < DISPLAY_TRIES;
    esp_err_t err = tried ? start(config) : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the display did not start (%s)", esp_err_to_name(err));
        /* A setting this image cannot drive fails the same way each time, and a restart takes an unconfirmed image back. */
        if (tried && err != ESP_ERR_NOT_SUPPORTED && !panel_ota_unconfirmed()) {
            panel_boot_failed("the display did not start");
        }
        ESP_LOGE(TAG, "running on without it: the network, updates and this console work");
        s_dark = true;
        dark(config);
    }
    s_tries.phase = TRY_NONE;
}

void panel_boot_draws(void)
{
    s_tries.phase = TRY_RUNS;
    panel_wdog_start();
}

void panel_boot_done(void)
{
    s_tries.phase = TRY_NONE;
    panel_boot_guard_stop();
}

bool panel_boot_board(const panel_boot_steps_t *steps, panel_config_t *config)
{
    bool known = steps->load(config) == ESP_OK;
    steps->console(config);
    if (!known) {
        steps->wait_for_setup(config->unset_why ? config->unset_why : "no board is known");
        return false;
    }
    if (steps->outputs) {
        steps->outputs(config);
    }
    panel_display_boot(steps->display, steps->dark, config);
    steps->coprocessor(config);
    return true;
}

/* @req HW-88. No compiled-in pins: without all seven stated, nothing is driven, the reset line included. */
bool panel_coprocessor_bring_up(const panel_config_t *config, bool (*link)(const int pins[7]), const char **why)
{
    for (int line = 0; line < 7; line++) {
        if (config->coprocessor_pins[line] < 0) {
            *why = "This board's configuration has no sdio= pins, so its Wi-Fi chip is not started.";
            ESP_LOGW(TAG, "%s", *why);
            return false;
        }
    }
    if (!link(config->coprocessor_pins)) {
        *why = "The Wi-Fi chip did not answer.";
        return false;
    }
    return true;
}
