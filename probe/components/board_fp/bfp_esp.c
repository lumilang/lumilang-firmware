/* @req HW-34 @req HW-37
 * Step 1 read off the silicon, and the pin primitives step 2 measures with. A pin is only ever
 * put into input mode under an internal ~45k pull (<= 73 uA, cannot contend with anything), then
 * released as a plain input (probe/PROBING.md §8). */
#include "bfp_esp.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_efuse.h"
#include "esp_flash.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/efuse_hal.h"
#include "sdkconfig.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_efuse_table.h"
#endif
#if CONFIG_SPIRAM
#include "esp_psram.h"
/* The size the driver decoded from the part's own mode/ID register (MR2 density on octal).
 * Declared in esp_psram's private device header, which is not on a component's include path. */
esp_err_t esp_psram_impl_get_physical_size(uint32_t *out_size_bytes);
#endif

bfp_chip_t bfp_esp_chip(void)
{
    esp_chip_info_t c;
    esp_chip_info(&c);
    switch (c.model) {
    case CHIP_ESP32:   return BFP_ESP32;
    case CHIP_ESP32S2: return BFP_ESP32S2;
    case CHIP_ESP32S3: return BFP_ESP32S3;
    case CHIP_ESP32C3: return BFP_ESP32C3;
    case CHIP_ESP32C6: return BFP_ESP32C6;
    case CHIP_ESP32H2: return BFP_ESP32H2;
    case CHIP_ESP32P4: return BFP_ESP32P4;
    default:           return BFP_CHIP_UNKNOWN;
    }
}

/* In-package PSRAM recorded in eFuse: the S3 only. 8M/16M parts are octal, 2M/4M quad. */
static bool psram_from_efuse(bfp_record_t *r)
{
#if CONFIG_IDF_TARGET_ESP32S3
    uint8_t cap = 0;
    if (esp_efuse_read_field_blob(ESP_EFUSE_PSRAM_CAP, &cap, 3) != ESP_OK) {
        return false;
    }
    static const uint8_t MB[] = {0, 8, 2, 16, 4};
    if (cap == 0 || cap >= sizeof(MB)) {
        return false;
    }
    r->psram_bytes = (uint32_t) MB[cap] << 20;
    r->psram_mode = MB[cap] >= 8 ? "oct" : "quad";
    r->psram_src = "efuse";
    return true;
#else
    (void) r;
    return false;
#endif
}

/* A part that answered this build's mode: its size is the density its register reported. A part
 * that did not answer leaves the question open (src none), never a 0 (board E's quad build). */
static void psram_from_part(bfp_record_t *r)
{
#if CONFIG_SPIRAM
    uint32_t phys = 0;
    if (esp_psram_is_initialized() && esp_psram_impl_get_physical_size(&phys) == ESP_OK && phys) {
        r->psram_bytes = phys;
#if CONFIG_SPIRAM_MODE_OCT
        r->psram_mode = "oct";
#elif defined(CONFIG_SPIRAM_MODE_HEX) && CONFIG_SPIRAM_MODE_HEX
        r->psram_mode = "hex";
#else
        r->psram_mode = "quad";
#endif
        r->psram_src = "mr";
    }
#else
    (void) r;
#endif
}

void bfp_esp_flash_id(int *mfr, int *dev)
{
    uint32_t id = 0;
    bool ok = esp_flash_read_id(NULL, &id) == ESP_OK && id && id != 0xFFFFFF;
    *mfr = ok ? (int) (id >> 16 & 0xFF) : BFP_NULL;
    *dev = ok ? (int) (id & 0xFFFF) : BFP_NULL;
}

int bfp_esp_strap(void)
{
    return (int) (REG_READ(GPIO_STRAP_REG) & 0xFFFF);
}

int bfp_esp_reset_reason(void)
{
    return (int) esp_rom_get_reset_reason(0);
}

void bfp_esp_silicon(bfp_record_t *r, const char *src)
{
    esp_chip_info_t c;
    esp_chip_info(&c);
    bfp_record_init(r, src, bfp_esp_chip(), (unsigned) esp_efuse_get_pkg_ver());
    const esp_app_desc_t *d = esp_app_get_description();
    strlcpy(r->fw, d && d->version[0] ? d->version : "unknown", sizeof(r->fw));
    r->rev = (int) efuse_hal_chip_revision();
    r->cores = c.cores;
    r->blk = (int) efuse_hal_blk_version();
    r->strap = bfp_esp_strap();
    r->rst = bfp_esp_reset_reason();

    /* Physical, never the image header: the probe's header says 2 MB on a 16 MB part. */
    uint32_t size = 0;
    if (esp_flash_get_physical_size(NULL, &size) == ESP_OK) {
        r->flash_bytes = size;
    }
    bfp_esp_flash_id(&r->flash_mfr, &r->flash_dev);
    if (!psram_from_efuse(r)) {
        psram_from_part(r);
    }
}

/* Watched for 24 ms against one pull, so a PWM, a clock or a bus between transactions is
 * caught moving rather than read once and called free. */
int bfp_esp_read_level(int gpio, bool up, bool down, bool *moved)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = down ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
    };
    if (gpio_config(&cfg) != ESP_OK) {
        return -1;
    }
    vTaskDelay(pdMS_TO_TICKS(3));
    int first = gpio_get_level(gpio);
    for (int i = 0; i < 24; i++) {
        if (gpio_get_level(gpio) != first && moved) {
            *moved = true;
        }
        esp_rom_delay_us(1000);
    }
    return first;
}

int bfp_esp_read_pull(int gpio, bool up, bool *moved)
{
    return bfp_esp_read_level(gpio, up, !up, moved);
}

/* gpio_reset_pin() revokes the reservation an output config took (HW-8) and leaves a pull-up
 * on, so the plain floating input goes back on after it. */
void bfp_esp_release(int gpio)
{
    gpio_reset_pin(gpio);
    gpio_config_t in = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
}
