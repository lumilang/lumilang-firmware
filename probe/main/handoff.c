/* @req HW-1. The probe's NVS, mounted at boot: the expander blacklist (HW-84) lives there. */
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "probe.h"

static const char *TAG = "handoff";

/* Erased and retried: a store another firmware filled, or a newer NVS wrote, must not keep the probe from booting. */
bool probe_handoff_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs erasing (%s) - doing that and retrying",
                 esp_err_to_name(err));
        if (nvs_flash_erase() == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        probe_emitf("{\"t\":\"warn\",\"msg\":\"NVS did not mount (%s): nothing the probe keeps "
                    "across a reset (the expander blacklist) survives one\"}", esp_err_to_name(err));
        return false;
    }
    return true;
}
