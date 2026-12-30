/* @req HW-1. The probe's NVS, mounted at boot: the expander blacklist (HW-84) lives there. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "logic.h"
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

/* The app description follows the image header and the first segment's header in an app partition. */
#define APP_DESCRIPTION_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))
#define BESIDE_FORMAT ",\"beside\":{\"slot\":\"ota_0\",\"version\":\"%s\",\"build\":\"%s\"}"

/* @req WEB-105. The hello's `,"beside":{...}` for the panel in ota_0 beside this probe: its version and the first 8 bytes of
 * its ELF hash, as hex the way the probe's own `build` is printed; "" with no other app there. Reads only those fields. */
void probe_panel_beside(char *out, size_t size)
{
    const esp_partition_t *panel = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    struct description_head {
        uint32_t magic_word, secure_version, reserved[2];
        char version[sizeof ((esp_app_desc_t *) 0)->version + 1];
    } head;
    _Static_assert(offsetof(esp_app_desc_t, magic_word) == 0 &&
                   offsetof(struct description_head, version) == offsetof(esp_app_desc_t, version),
                   "the head read must match esp_app_desc_t's layout");
    const size_t head_size = offsetof(struct description_head, version) + sizeof head.version - 1;
    unsigned char hash[8];
    char version[2 * sizeof head.version], build[2 * sizeof hash + 1];
    out[0] = '\0';
    head.version[sizeof head.version - 1] = '\0';
    if (!panel || panel == esp_ota_get_running_partition() ||
        esp_partition_read(panel, APP_DESCRIPTION_OFFSET, &head, head_size) != ESP_OK || head.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        esp_partition_read(panel, APP_DESCRIPTION_OFFSET + offsetof(esp_app_desc_t, app_elf_sha256), hash, sizeof hash) != ESP_OK) {
        return;
    }
    pl_hex(build, hash, sizeof hash);
    _Static_assert(sizeof BESIDE_FORMAT - 4 + sizeof version - 1 + sizeof build - 1 < PROBE_BESIDE_SIZE,
                   "a cut fragment would end the hello as invalid JSON");
    snprintf(out, size, BESIDE_FORMAT, pl_json_escape(version, sizeof version, head.version), build);
}

/* @req WEB-39. The first flash puts the panel in ota_0 beside this probe; a panel that never confirms rolls back here. */
void probe_boot_panel(void)
{
    const esp_partition_t *panel = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (!panel || panel == esp_ota_get_running_partition()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no panel beside the probe: this flash has no ota_0 slot to boot\"}");
        return;
    }
    nvs_handle_t trial;   /* @req HW-73: the panel's next boot is an install, tested, never grandfathered as an update */
    if (nvs_open("setuprvt", NVS_READWRITE, &trial) == ESP_OK) {
        nvs_set_u8(trial, "fresh", 1);
        nvs_commit(trial);
        nvs_close(trial);
    }
    esp_err_t refused = esp_ota_set_boot_partition(panel);
    if (refused != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the panel in ota_0 did not verify (%s); still the probe\"}",
                    esp_err_to_name(refused));
        return;
    }
    probe_emitf("{\"t\":\"boot\",\"to\":\"panel\",\"slot\":\"ota_0\",\"at\":%lu}", (unsigned long) panel->address);
    probe_rail_release();   /* a held strap pin would be sampled by the reset */
    probe_pads_restore();   /* @req HW-8: a pad's strength outlives this reset, and the panel never sets one */
    vTaskDelay(pdMS_TO_TICKS(100));   /* the line above must leave the UART before the reset cuts it */
    esp_restart();
}
