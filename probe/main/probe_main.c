/*
 * Board probe.
 *
 * Vendor pages for these panels are thin and inconsistent, and the details
 * that matter — which ESP32 variant, how much PSRAM, which panel and touch
 * controller — are exactly the ones that decode ambiguously from a SKU. So
 * rather than guess, flash this and let the board say what it is.
 *
 * Two ways to read it. On boot it prints one JSON object per line, so the
 * unattended path stays "plug in, click flash, read". Then it opens a console
 * (see console.c), because identifying an unknown panel is a search and a
 * search you have to reflash between steps of is a search nobody runs.
 */
/* @req HW-2 begin */
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_attr.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_mac.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "bfp_esp.h"
#include "board_io.h"
#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif

#include "esp_efuse.h"

#if CONFIG_IDF_TARGET_ESP32
#include "soc/efuse_defs.h"
#endif

#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_efuse_table.h"

/* The S3 records its own in-package flash and PSRAM in efuse. Reading it is
 * free, needs no bus and - unlike esp_psram_get_size() - does not depend on
 * this build having guessed the right PSRAM mode.
 *
 * The catch: it describes silicon *inside the package*. A bare S3 with flash
 * and PSRAM sitting next to it on the module reads zero here. So "none" means
 * "not in the package", never "not on the board", and that is exactly why
 * this is printed alongside the measurement rather than instead of it. */
static const char *const PSRAM_CAP_NAME[]  = {"none", "8M", "2M", "16M"};
static const char *const FLASH_CAP_NAME[]  = {"none", "8M", "4M"};
static const char *const PSRAM_VEND_NAME[] = {"none", "AP_3v3", "AP_1v8"};
#endif

void probe_report_efuse(void)
{
    /* The package is what decides which pins even exist as GPIOs, so it is
     * worth stating on every chip, not only where we decode more. */
    probe_emitf("{\"t\":\"package\",\"pkg_ver\":%u}",
                (unsigned) esp_efuse_get_pkg_ver());
#if CONFIG_IDF_TARGET_ESP32S3
    uint8_t pcap = 0, pvend = 0, fcap = 0, fvend = 0;
    esp_efuse_read_field_blob(ESP_EFUSE_PSRAM_CAP, &pcap, 2);
    esp_efuse_read_field_blob(ESP_EFUSE_PSRAM_VENDOR, &pvend, 2);
    esp_efuse_read_field_blob(ESP_EFUSE_FLASH_CAP, &fcap, 3);
    esp_efuse_read_field_blob(ESP_EFUSE_FLASH_VENDOR, &fvend, 3);

    probe_emitf("{\"t\":\"efuse\",\"psram_cap\":\"%s\",\"psram_vendor\":\"%s\","
                "\"flash_cap\":\"%s\",\"flash_vendor\":%u,"
                "\"note\":\"in-package silicon only - none means not in the "
                "package, not absent from the board\"}",
                pcap  < 4 ? PSRAM_CAP_NAME[pcap]   : "?",
                pvend < 3 ? PSRAM_VEND_NAME[pvend] : "?",
                fcap  < 3 ? FLASH_CAP_NAME[fcap]   : "?",
                fvend);
#else
    probe_emitf("{\"t\":\"efuse\",\"note\":\"only the ESP32-S3 records package "
                "flash and PSRAM in efuse\"}");
#endif
}


/* Pin pairs these boards commonly use for the touch I2C bus.
 *
 * NONE of these may touch the SPI-flash pins. On a classic ESP32 those are
 * GPIO 6-11, and the code executes from that flash - drive one and the CPU
 * starves and the watchdog resets the board into a boot loop. On an ESP32-S3
 * the flash/PSRAM pins are higher (26-37) and vary by package.
 * probe_pin_is_dangerous() rejects them at runtime, whatever the chip. */
static const struct { int sda, scl; } I2C_CANDIDATES[] = {
    /* Traced from the vendor schematics of boards we own - these come first
     * because a hit here is a hit on a bus we can name. */
    {38, 39},   /* DLC35010R 3.5" - FT6236 */
    {19, 20},   /* DIS08070H 7.0"  - GT911, and the PCA9557 on V3.0 */
    {22, 21},   /* DIS03024H 2.4"  - Crowtail I2C header */
    /* The other live board files' touch buses (tools/test_boards.py holds
     * this list to them). 19 is native USB D-: reached once UART0 has input. */
    {19, 45},   /* ESP32-4848S040 4.0" - GT911 */
    {11, 12},   /* M5Stack Dial - FT3267 */
    {7, 8},     /* Waveshare P4 7B - GT911 */
    {18, 17},   /* LilyGO T-Display-S3 - CST816 (arduino-esp32 variant: SDA 18, SCL 17) */
    {31, 32},   /* M5Stack Tab5 - PI4IOE5V6408 x2, then GT911 or ST7123 touch (HW-90) */
    {47, 48},   /* Waveshare ESP32-S3-Touch-LCD-4B (Smart 86 Box) - TCA9554, GT911 */
    /* Common on other cheap panels. */
    {21, 22}, {17, 18}, {15, 16}, {33, 32}, {19, 18}, {4, 5},
    {13, 14}, {25, 26}, {26, 27}, {8, 9},        /* 8/9 are safe on S3 only */
};

/* The last bus that survived every check. Kept so "which board is this" can
 * be asked without re-scanning, and because it is the single most
 * identifying thing the probe can learn without driving a panel. */
static int s_last_sda = -1, s_last_scl = -1;
/* And which part answered on it. The pins alone are half the answer: two
 * boards can share a touch bus and carry different controllers, and the next
 * firmware has to open one of them by name. Getting that wrong is a board
 * with a working screen and a dead touchscreen, which reads as a hardware
 * fault and is not one. */
static char s_last_chip[24];

const char *probe_last_i2c_chip(void)
{
    return s_last_chip;
}

bool probe_last_i2c_bus(int *sda, int *scl)
{
    if (s_last_sda < 0) {
        return false;
    }
    *sda = s_last_sda;
    *scl = s_last_scl;
    return true;
}

/* Pins that are usable but come with a consequence. Deliberately NOT part of
 * probe_pin_is_dangerous: our own 7" board drives the pixel clock from GPIO0,
 * the BOOT strap, so refusing to drive straps would refuse a real design. The
 * caution belongs in the report, not in the gate. */
const char *probe_pin_caution(int gpio)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    if (chip.model == CHIP_ESP32) {
        switch (gpio) {
            case 0:  return "BOOT strap - held low at reset enters the bootloader";
            case 2:  return "boot strap - must be low or floating at reset";
            case 5:
            case 15: return "boot strap - sampled at reset";
            case 12: return "MTDI strap - selects flash voltage; wrong level can brick boot";
            default: break;
        }
    } else {
        switch (gpio) {
            case 0:  return "BOOT strap - held low at reset enters the bootloader";
            case 45: return "VDD_SPI strap - sets flash voltage at reset";
            case 46: return "boot strap - sampled at reset, input-only on some packages";
            /* 19/20 (native USB D-/D+) used to be named here rather than
             * blocked - dead code now that pl_pin_reserved() refuses them
             * outright (probe/main/logic.c). Never reaches this switch:
             * every caller here checks probe_pin_is_dangerous() first. */
            default: break;
        }
    }
    return NULL;
}

/* One place that turns esp_chip_info into the decision layer's idea of a chip.
 *
 * The S3 is named apart from the S2 here, and only here, because exactly one
 * decision now depends on telling them apart: an rgb panel is clocked out of
 * the LCD_CAM peripheral, SOC_LCD_RGB_SUPPORTED is defined for the S3 and not
 * for the S2 or the classic ESP32, and no measurement on the pins would ever
 * say so. Everything else - which pins the chip keeps for flash and PSRAM,
 * which one is the flash-voltage strap - treats S2 and S3 alike, and
 * pl_pin_reserved still does. */
pl_chip_t probe_chip_kind(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    if (chip.model == CHIP_ESP32) {
        return PL_CHIP_ESP32;
    }
    if (chip.model == CHIP_ESP32C3) {
        return PL_CHIP_C3;
    }
#if CONFIG_IDF_TARGET_ESP32S3
    if (chip.model == CHIP_ESP32S3) {
        return PL_CHIP_S3;
    }
#endif
#if CONFIG_IDF_TARGET_ESP32P4
    return PL_CHIP_P4;
#endif
    return PL_CHIP_S2_S3;
}

/* The supply rail this run switched on and holds (HW-79), or -1, and its level. */
static int s_rail_gpio = -1, s_rail_level = 1;

void probe_rail_hold(int gpio, int level)
{
    s_rail_gpio = gpio;
    s_rail_level = level;
}

int probe_rail_held(int *level)
{
    if (level) {
        *level = s_rail_level;
    }
    return s_rail_gpio;
}

bool probe_pin_is_dangerous(int gpio)
{
    /* The rule itself is in logic.c, where it can be asked about a board that
     * is not on the desk. This reads the two facts it needs from the silicon
     * and hands them over. */
    if (gpio >= 0 && gpio == s_rail_gpio) {
        return true;    /* @req HW-79: a reconfigure here powers the panel down */
    }
    unsigned pkg = 0;
#if CONFIG_IDF_TARGET_ESP32
    pkg = esp_efuse_get_pkg_ver();
#endif
    if (pl_native_usb_relaxed(probe_chip_kind(), probe_console_uart0_input_seen(), gpio)) {
        return false;
    }
    return pl_pin_reserved(probe_chip_kind(), pkg, gpio);
}

/* A device interrupted mid-byte holds SDA low and will hold it until it sees
 * enough clocks to finish. Nine of them covers a byte plus the ACK, and a STOP
 * closes it out. Without this, our *own* previous probe run can leave a bus
 * looking permanently empty - which is the most misleading possible result. */
static bool i2c_unstick(int sda, int scl)
{
    gpio_config_t in = {
        .pin_bit_mask = (1ULL << sda),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&in);
    if (gpio_get_level(sda)) {
        return false;                       /* not stuck; nothing to do */
    }

    /* Open-drain only: never drive a line of unknown wiring high. */
    gpio_set_level(scl, 1);
    gpio_config_t od = {
        .pin_bit_mask = (1ULL << scl),
        .mode = GPIO_MODE_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&od);
    for (int i = 0; i < 9 && !gpio_get_level(sda); i++) {
        gpio_set_level(scl, 0);
        esp_rom_delay_us(5);
        gpio_set_level(scl, 1);
        esp_rom_delay_us(5);
    }

    /* STOP: SDA released while SCL is high. */
    od.pin_bit_mask = (1ULL << sda);
    gpio_config(&od);
    gpio_set_level(sda, 0);
    esp_rom_delay_us(5);
    gpio_set_level(sda, 1);
    esp_rom_delay_us(5);

    /* Both lines were open-drain *outputs* just now, so both carry a
     * reservation that configuring them back to inputs would not return - see
     * probe_release_one(). This is the first place in a run that drives
     * anything, which is why "conflict found for GPIO[38]" started at the I2C
     * sweep and never stopped. */
    probe_release_one(scl);
    probe_release_one(sda);
    gpio_config(&in);
    bool freed = gpio_get_level(sda);
    probe_emitf("{\"t\":\"note\",\"msg\":\"SDA was held low - clocked the bus to "
                "release a device left mid-transaction\",\"sda\":%d,\"scl\":%d,"
                "\"freed\":%s}", sda, scl, freed ? "true" : "false");
    return freed;
}

int probe_scan_i2c_pins(int sda, int scl)
{
    return probe_scan_i2c_pins_collect(sda, scl, NULL, 0);
}

int probe_scan_i2c_pins_collect(int sda, int scl, uint8_t *out, int max)
{
    /* The whole reason the first build boot-looped: never drive a pin the
     * flash is on. */
    if (probe_pin_is_dangerous(sda) || probe_pin_is_dangerous(scl)) {
        return -1;
    }

    /* Look at the wires before believing the bus. An idle I2C line reads either
     * free (no external pull-up) or held_high (the usual 4.7k); anything else
     * is not a bus. GPIO17 on the 3.5" board is a battery divider parked at
     * mid-rail, and a line sitting at mid-rail ACKs whatever you ask it. */
    int mv_a = -1, mv_b = -1;
    const char *st_a = probe_pin_observe(sda, &mv_a);
    const char *st_b = probe_pin_observe(scl, &mv_b);
    bool ok_a = !strcmp(st_a, "free") || !strcmp(st_a, "held_high");
    bool ok_b = !strcmp(st_b, "free") || !strcmp(st_b, "held_high");
    if (!ok_a && !strcmp(st_a, "held_low") && i2c_unstick(sda, scl)) {
        st_a = probe_pin_observe(sda, &mv_a);
        ok_a = !strcmp(st_a, "free") || !strcmp(st_a, "held_high");
    }
    if (!ok_a || !ok_b) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"not scanned - a line is not idling "
                    "like a bus\",\"sda\":%d,\"sda_state\":\"%s\",\"sda_mv\":%d,"
                    "\"scl\":%d,\"scl_state\":\"%s\",\"scl_mv\":%d}",
                    sda, st_a, mv_a, scl, st_b, mv_b);
        return 0;
    }

    i2c_master_bus_config_t cfg = {
        .i2c_port = -1,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) {
        return -1;                          /* pins not usable on this chip */
    }

    /* An empty bus NACKs, which is fast and quiet. A bus whose pins are not
     * an I2C bus at all *times out* - and the 3.5" board taught us that the
     * first transaction on such a bus can come back as a false ACK. (GPIO17
     * there is a battery divider sitting near VBAT/2, which drags SDA to a
     * level the first probe misreads.) So: count timeouts, and never believe
     * a single ACK - a real device answers every time it is asked. */
    struct { uint8_t addr; const char *chip; } hits[8];
    int found = 0, timeouts = 0;
    for (int k = 0; k < BOARD_IO_KNOWN_I2C_COUNT; k++) {   /* @req HW-64 */
        esp_err_t r = i2c_master_probe(bus, BOARD_IO_KNOWN_I2C[k].address, 50);
        if (r == ESP_ERR_TIMEOUT) {
            timeouts++;
            continue;
        }
        if (r != ESP_OK) {
            continue;                       /* NACK - nothing at this address */
        }
        if (i2c_master_probe(bus, BOARD_IO_KNOWN_I2C[k].address, 50) != ESP_OK) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"address answered once then "
                        "did not answer again - treating as a false ACK, not a "
                        "device\",\"sda\":%d,\"scl\":%d,\"addr\":\"0x%02X\"}",
                        sda, scl, BOARD_IO_KNOWN_I2C[k].address);
            continue;
        }
        if (found < (int) (sizeof(hits) / sizeof(hits[0]))) {
            hits[found].addr = BOARD_IO_KNOWN_I2C[k].address;
            hits[found].chip = BOARD_IO_KNOWN_I2C[k].chip;
        }
        found++;
    }

    /* Only now decide whether to believe any of it. A healthy bus with nothing
     * on it NACKs quietly; one that times out is not a bus, and a hit on it is
     * an artefact of whatever else those pins are wired to. Asking twice was
     * not enough - 17/18 on the 3.5" board ACKs repeatably, because GPIO17 is
     * a battery divider holding SDA near a level the master reads as low. */
    if (timeouts) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"bus did not release - not an I2C "
                    "bus, so any address that answered on it is discarded\","
                    "\"sda\":%d,\"scl\":%d,\"timeouts\":%d,\"discarded\":%d}",
                    sda, scl, timeouts, found);
        i2c_del_master_bus(bus);
        return 0;
    }

    /* Real devices are sparse. A panel carries a touch controller and maybe an
     * RTC - never most of a lookup table. A line that answers to everything is
     * answering to nothing, and it does it without a single timeout, so
     * sparsity has to be checked separately from bus health. */
    if (found > 2) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d of %d addresses answered - a bus "
                    "with that many devices does not exist, so the line is stuck "
                    "rather than populated. All discarded.\",\"sda\":%d,\"scl\":%d}",
                    found, BOARD_IO_KNOWN_I2C_COUNT, sda, scl);
        i2c_del_master_bus(bus);
        return 0;
    }
    for (int h = 0; h < found && h < (int) (sizeof(hits) / sizeof(hits[0])); h++) {
        probe_emitf("{\"t\":\"i2c\",\"sda\":%d,\"scl\":%d,\"addr\":\"0x%02X\","
                    "\"likely\":\"%s\",\"confirmed\":true}",
                    sda, scl, hits[h].addr, hits[h].chip);
        if (out && h < max) {
            out[h] = hits[h].addr;
        }
    }
    if (found > 0) {
        s_last_sda = sda;
        s_last_scl = scl;
        /* The part name up to its first space: "GT911 (capacitive)" travels as
         * "GT911", which is what a driver is selected by. An RTC is not a
         * touch controller, so it does not claim the slot. */
        s_last_chip[0] = '\0';
        for (int h = 0; h < found && h < (int) (sizeof(hits) / sizeof(hits[0])); h++) {
            if (strstr(hits[h].chip, "capacitive") == NULL
                && strstr(hits[h].chip, "resistive") == NULL) {
                continue;
            }
            size_t k = 0;
            while (hits[h].chip[k] && hits[h].chip[k] != ' '
                   && k < sizeof(s_last_chip) - 1) {
                s_last_chip[k] = hits[h].chip[k];
                k++;
            }
            s_last_chip[k] = '\0';
            break;
        }
    }
    i2c_del_master_bus(bus);
    return found;
}

int probe_scan_i2c(void)
{
    int found = 0;
    for (size_t p = 0; p < sizeof(I2C_CANDIDATES) / sizeof(I2C_CANDIDATES[0]); p++) {
        int n = probe_scan_i2c_pins(I2C_CANDIDATES[p].sda, I2C_CANDIDATES[p].scl);
        if (n > 0) {
            found += n;
        }
    }
    return found;
}

/* @req HW-1 */
void probe_report_boards(void)
{
    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        const probe_board_t *b = &PROBE_BOARDS[i];
        probe_emitf("{\"t\":\"boardspec\",\"id\":\"%s\",\"panel\":\"%dx%d\","
                    "\"bus\":%d,\"controller\":\"%s\",\"touch\":\"%s\","
                    "\"touch_sda\":%d,\"touch_scl\":%d,\"panel_pins_known\":%s}",
                    b->id, b->width, b->height, (int) b->bus, b->controller,
                    b->touch_controller, b->touch[0], b->touch[1],
                    b->sig[0] == PIN_UNKNOWN ? "false" : "true");
    }
}

void probe_report_board(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    const char *model = "unknown";
    switch (chip.model) {
        case CHIP_ESP32:   model = "ESP32";     break;
        case CHIP_ESP32S2: model = "ESP32-S2";  break;
        case CHIP_ESP32S3: model = "ESP32-S3";  break;
        case CHIP_ESP32C3: model = "ESP32-C3";  break;
        case CHIP_ESP32C6: model = "ESP32-C6";  break;
        case CHIP_ESP32H2: model = "ESP32-H2";  break;
        default: break;
    }

    /* Two different numbers. esp_flash_get_size() returns the size in *this
     * app's* image header, which is whatever the probe was built for - it says
     * 2 MB on a 16 MB chip and the board gets written down wrong. The board
     * question is how big the chip is, which is the physical size. */
    uint32_t flash_size = 0;
    const char *flash_src = "physical";
    if (esp_flash_get_physical_size(NULL, &flash_size) != ESP_OK || flash_size == 0) {
        flash_src = "header";
        if (esp_flash_get_size(NULL, &flash_size) != ESP_OK) {
            flash_src = "unknown";
            flash_size = 0;
        }
    }

    /* Only a build with SPIRAM support can answer this. Printing 0 from a
     * build without it is how a board with 8 MB gets recorded as having none,
     * so say null instead and let the reader know the question is still open. */
    char psram_kb[24];
#if CONFIG_SPIRAM
#if CONFIG_SPIRAM_MODE_OCT
    const char *psram_mode = "oct";
#else
    const char *psram_mode = "quad";
#endif
    snprintf(psram_kb, sizeof(psram_kb), "%u", (unsigned) (esp_psram_get_size() / 1024));
#else
    const char *psram_mode = "disabled";
    snprintf(psram_kb, sizeof(psram_kb), "null");
#endif

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    /* The flash part's JEDEC id, the strap word and the reset reason, as the fingerprint
     * reads them (board_fp); null when the id read failed. @req HW-34 */
    int mfr, dev;
    char jedec[64] = "\"flash_mfr\":null,\"flash_dev\":null";
    bfp_esp_flash_id(&mfr, &dev);
    if (mfr != BFP_NULL) {
        snprintf(jedec, sizeof(jedec), "\"flash_mfr\":\"%02x\",\"flash_dev\":\"%04x\"", mfr, dev);
    }

    probe_emitf("{\"t\":\"board\",\"chip\":\"%s\",\"rev\":%d,\"cores\":%d,"
                "\"flash_mb\":%.1f,\"psram_kb\":%s,\"psram_mode\":\"%s\","
                "\"flash_src\":\"%s\",%s,\"strap\":%d,\"rst\":%d,\"free_heap_kb\":%u,"
                "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\"}",
                model, chip.revision, chip.cores,
                flash_size / (1024.0 * 1024.0), psram_kb, psram_mode,
                flash_src, jedec, bfp_esp_strap(), bfp_esp_reset_reason(),
                (unsigned) (esp_get_free_heap_size() / 1024),
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

#if CONFIG_SPIRAM
    if (esp_psram_get_size() == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no PSRAM answered in %s mode. Mode "
                    "is a compile-time choice and an octal module is invisible to "
                    "a quad build (and vice versa) - so this is 'not in this "
                    "mode', not 'not present'. Read the efuse line.\"}",
                    psram_mode);
    }
#else
    probe_emitf("{\"t\":\"note\",\"msg\":\"psram_kb is null: this build has no "
                "CONFIG_SPIRAM and cannot see PSRAM at all\"}");
#endif
}

/* Survives a reset but not a power cycle, which is exactly the distinction
 * wanted: a board resetting in a loop keeps counting, and a board someone has
 * unplugged and brought back starts clean. */
RTC_NOINIT_ATTR static uint32_t s_boot_magic;
RTC_NOINIT_ATTR static uint32_t s_boot_count;

#define BOOT_MAGIC   0x9B0A7EDCu
#define BOOT_LIMIT   3

static bool s_safe_mode;

bool probe_safe_mode(void)
{
    return s_safe_mode;
}

/* Clears the counter once a run has lasted long enough to be a run rather
 * than a crash. Nothing else clears it, so a probe that resets before this
 * fires is counted every time. */
static void survived_task(void *arg)
{
    (void) arg;
    vTaskDelay(pdMS_TO_TICKS(20000));
    s_boot_count = 0;
    vTaskDelete(NULL);
}

void app_main(void)
{
    /* A probe that drives pins can reset the board it is driving - a pin tied
     * to ground, driven high, browns out the regulator - and then it does it
     * again on the next boot, and the operator is left holding a board that
     * reboots faster than it can be erased. So count resets, and after a few
     * of them stop driving anything at all. Measuring is still safe, and the
     * report still says what the board is; only the parts that drive stop.
     *
     * This does not survive a power cycle, so the way out is also the obvious
     * one: unplug it. */
    if (s_boot_magic != BOOT_MAGIC) {
        s_boot_magic = BOOT_MAGIC;
        s_boot_count = 0;
    }
    s_boot_count++;
    s_safe_mode = (s_boot_count > BOOT_LIMIT);
    xTaskCreate(survived_task, "probe_ok", 2048, NULL, 1, NULL);

    /* Mount the store before anything can want to write to it. It is not on
     * the critical path of a run - the result is emitted on the console either
     * way - but a probe that cannot save its own answer is a bug regardless of
     * who ends up carrying it. */
    probe_handoff_init();

    /* Give the host's serial console a moment to attach before the report. */
    vTaskDelay(pdMS_TO_TICKS(1500));

    if (s_safe_mode) {
        probe_emitf("{\"t\":\"warn\",\"msg\":\"this board has reset %lu times "
                    "without a run completing, which is what happens when "
                    "driving a pin resets it. Nothing will be driven this "
                    "time - measurement and identification still work. Power "
                    "the board off and on to clear this.\",\"boots\":%lu}",
                    (unsigned long) s_boot_count, (unsigned long) s_boot_count);
    }

    probe_expander_boot();   /* @req HW-84: a switch the last boot never finished was a power latch */

    /* Runs stages 1-3 (measure/identify, ask nothing) unattended, then stops
     * before stage 4 (which asks). At boot, stage 4 would block on a question
     * nobody can see: the flashing page isn't listening yet (esp-web-tools is
     * still closing its dialog), so it sends `run` to break the silence and
     * the open question eats it as a wrong answer. `run` restarts guided
     * bring-up from stage 1, on a console with nothing pending. @req HW-3 */
    probe_console_start(probe_boot_report);
}
/* @req end */
