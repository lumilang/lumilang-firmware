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
    if (steps->display(config) != ESP_OK) {
        ESP_LOGE(TAG, "the panel did not come up - nothing else here is useful without it");
        return false;
    }
    steps->coprocessor(config);
    return true;
}
