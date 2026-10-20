/* @req HW-1
 *
 * The one road from boot to a board's pins. It is a table of steps so a host
 * test can watch each one: with no board known, the display and the
 * coprocessor steps must not run, whatever else does.
 */
#include "esp_log.h"

#include "panel.h"

static const char *TAG = "boot";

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
    if (steps->display(config) != ESP_OK) {
        ESP_LOGE(TAG, "the panel did not come up - nothing else here is useful without it");
        return false;
    }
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
