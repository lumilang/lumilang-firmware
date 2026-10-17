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

#include "esp_attr.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "bfp_esp.h"
#include "board_io.h"
#include "panel_map.h"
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

/* Strap pins: usable like any pin, with a consequence the report names. Never part of
 * probe_pin_is_dangerous: our own 7" board drives its pixel clock from GPIO0. */
const char *probe_pin_caution(int gpio)
{
    return pl_pin_caution(probe_chip_kind(), gpio);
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

/* Set once 43/44 were offered for driving: a release after UART0 input reserves them again must still let go. */
static bool s_console_uart_freed;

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
    if (pl_console_uart_pin_free(probe_chip_kind(), probe_console_uart0_input_seen(), probe_console_usj_input_seen(), gpio)) {
        s_console_uart_freed = true;
        return false;
    }
    return pl_pin_reserved(probe_chip_kind(), pkg, gpio);
}

bool probe_pin_release_allowed(int gpio)
{
    return !probe_pin_is_dangerous(gpio) || (s_console_uart_freed && pl_console_uart_pin(probe_chip_kind(), gpio));
}

/* @req HW-80. The name the address table gives an address that answered, or "unlisted". */
static const char *known_name(uint8_t address)
{
    for (int entry = 0; entry < BOARD_IO_KNOWN_I2C_COUNT; entry++) {
        if (BOARD_IO_KNOWN_I2C[entry].address == address) {
            return BOARD_IO_KNOWN_I2C[entry].chip;
        }
    }
    return "unlisted";
}

/* A touch part's name up to its first space, "GT911", which a driver is selected by; false for any other part. */
static bool touch_name(const char *name, char *out, size_t size)
{
    if (!strstr(name, "capacitive") && !strstr(name, "resistive")) {
        return false;
    }
    size_t length = strcspn(name, " ");
    snprintf(out, size, "%.*s", (int) (length < size ? length : size - 1), name);
    return true;
}

/* @req HW-80. Why a scan leaves this pair out because of the console, or NULL. */
const char *probe_i2c_skip_reason(int sda, int scl)
{
    return logic_scan_skips_pair(probe_console_is_native_usb(), sda, scl) ? "native_usb_console" : NULL;
}

/* @req HW-80. The record of a pair the scan will not drive; `skipped` names the console that owns its pins. */
void probe_i2c_emit_reserved(int sda, int scl)
{
    const char *skipped = probe_i2c_skip_reason(sda, scl);
    probe_emitf("{\"t\":\"i2cscan\",\"sda\":%d,\"scl\":%d,\"outcome\":\"reserved\"%s%s%s}", sda, scl,
                skipped ? ",\"skipped\":\"" : "", skipped ? skipped : "", skipped ? "\"" : "");
}

/* @req HW-80. Returns the addresses kept, or -1 when refused; `silent` when only the short list was asked and nobody answered. */
static int scan_pair(int sda, int scl, probe_i2c_mode_t mode, bool *silent)
{
    *silent = false;
    if (probe_pin_is_dangerous(sda) || probe_pin_is_dangerous(scl)) {
        probe_i2c_emit_reserved(sda, scl);
        return -1;
    }
    probe_i2c_found_t found;
    probe_i2c_scan_options_t options = {.interrupt_gpio = -1, .mode = mode};
    probe_i2c_scan(sda, scl, &options, &found);
    *silent = found.short_only;
    if (strcmp(found.outcome, "ok")) {
        return -1;
    }
    char chip[sizeof s_last_chip];
    bool touch = false;
    for (int index = 0; index < found.count; index++) {
        const char *name = known_name(found.address[index]);
        probe_emitf("{\"t\":\"i2c\",\"sda\":%d,\"scl\":%d,\"addr\":\"0x%02X\",\"likely\":\"%s\",\"confirmed\":true}",
                    sda, scl, found.address[index], name);
        touch = touch || touch_name(name, chip, sizeof chip);
    }
    /* A touch part's bus wins the slot stages 3 and 7 read; any other answering bus takes it only while it is empty. */
    if (found.count && (touch || !s_last_chip[0])) {
        s_last_sda = sda;
        s_last_scl = scl;
        snprintf(s_last_chip, sizeof s_last_chip, "%s", touch ? chip : "");
    }
    return found.count;
}

/* @req HW-148 */
int probe_scan_i2c_pair(int sda, int scl)
{
    bool silent;
    int kept = scan_pair(sda, scl, PROBE_I2C_SHORT, &silent);
    return silent ? scan_pair(sda, scl, PROBE_I2C_FULL, &silent) : kept;
}

int probe_i2c_candidates(int (*out)[2], int most)
{
    int count = 0;
    for (; count < most && count < (int) (sizeof I2C_CANDIDATES / sizeof I2C_CANDIDATES[0]); count++) {
        out[count][0] = I2C_CANDIDATES[count].sda;
        out[count][1] = I2C_CANDIDATES[count].scl;
    }
    return count;
}

int probe_scan_i2c(void)
{
    if (probe_panel_is_up() || probe_safe_mode()) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no I2C sweep while a panel is driven or in safe mode\"}");
        return 0;
    }
    int found = 0, scanned = 0, refused = 0, answering = 0, second = 0;
    enum { PAIRS = sizeof I2C_CANDIDATES / sizeof I2C_CANDIDATES[0] };
    bool silent[PAIRS] = {false};
    for (size_t pair = 0; pair < PAIRS; pair++) {
        int kept = scan_pair(I2C_CANDIDATES[pair].sda, I2C_CANDIDATES[pair].scl, PROBE_I2C_SHORT, &silent[pair]);
        scanned += kept >= 0;
        refused += kept < 0;
        answering += kept > 0;
        found += kept > 0 ? kept : 0;
    }
    /* @req HW-148: a bus whose only parts sit off the list is found by the sweep of the pairs that rose and stayed silent. */
    bool sweep_silent = answering == 0;
    for (size_t pair = 0; pair < PAIRS && sweep_silent; pair++) {
        bool again;
        int kept = silent[pair] ? scan_pair(I2C_CANDIDATES[pair].sda, I2C_CANDIDATES[pair].scl, PROBE_I2C_FULL, &again) : 0;
        second += silent[pair];
        scanned -= kept < 0;
        refused += kept < 0;
        answering += kept > 0;
        found += kept > 0 ? kept : 0;
    }
    probe_emitf("{\"t\":\"i2c_sweep\",\"scanned\":%d,\"refused\":%d,\"answering\":%d,\"addresses\":%d,\"second\":%d}",
                scanned, refused, answering, found, second);
    return found;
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

    /* The flash part's JEDEC id, the strap word and the reset reason, as the fingerprint
     * reads them (board_fp); null when the id read failed. @req HW-34 */
    int mfr, dev;
    char jedec[64] = "\"flash_mfr\":null,\"flash_dev\":null";
    bfp_esp_flash_id(&mfr, &dev);
    if (mfr != BFP_NULL) {
        snprintf(jedec, sizeof(jedec), "\"flash_mfr\":\"%02x\",\"flash_dev\":\"%04x\"", mfr, dev);
    }

    /* No MAC in this line, or any other (SEC-24). */
    probe_emitf("{\"t\":\"board\",\"chip\":\"%s\",\"rev\":%d,\"cores\":%d,"
                "\"flash_mb\":%.1f,\"psram_kb\":%s,\"psram_mode\":\"%s\","
                "\"flash_src\":\"%s\",%s,\"strap\":%d,\"rst\":%d,\"free_heap_kb\":%u}",
                model, chip.revision, chip.cores,
                flash_size / (1024.0 * 1024.0), psram_kb, psram_mode,
                flash_src, jedec, bfp_esp_strap(), bfp_esp_reset_reason(),
                (unsigned) (esp_get_free_heap_size() / 1024));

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
