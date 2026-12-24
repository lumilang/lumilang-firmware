/* @req HW-67 @req HW-152. The sequence panel_display.c ran at start, here so the probe runs the same one. */
#include <string.h>

#include "board_io_expander_lines.h"
#include "board_io_i2c.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "expander_lines";

static board_io_expander_wiring_t s_wiring;
static board_io_expander_handle_t s_chip;
static i2c_master_bus_handle_t s_bus;
/* The exhold= chips at addresses other than the line's own (the Tab5's C6 supply is on a second PI4IOE5V6408). */
typedef struct {
    int                        address;
    board_io_expander_handle_t handle;
} held_chip_t;
static held_chip_t s_held[BOARD_IO_HOLD_MAX];
static int s_held_count;

board_io_expander_handle_t board_io_expander_lines_chip(void)
{
    return s_chip;
}

const board_io_expander_wiring_t *board_io_expander_lines_wiring(void)
{
    return s_chip ? &s_wiring : NULL;
}

bool board_io_expander_lines_role(board_io_expander_role_t role, bool on)
{
    int pin = s_wiring.pins[role];
    if (!s_chip || pin < 0) {
        return false;
    }
    bool level = (s_wiring.low & (1 << role)) ? !on : on;
    esp_err_t result = level && (s_wiring.pull_up & (1 << role)) ? board_io_expander_release(s_chip, pin)
                                                                  : board_io_expander_set(s_chip, pin, level);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "expander pin %d (role %d) refused (%s)", pin, (int) role, esp_err_to_name(result));
    }
    return true;
}

static void init_pin(void *context, int which, int level)
{
    (void) context;
    int pin = s_wiring.pins[BOARD_IO_EXPANDER_INIT_CS + which];
#if BOARD_IO_ST7701_MIXED_BUS
    if (pin < 0) {
        gpio_set_level(s_wiring.init_gpio[which], level);
        esp_rom_delay_us(1);
        return;
    }
#endif
    board_io_expander_set(s_chip, pin, level);
}

static void init_wait(void *context, int ms)
{
    (void) context;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

#if BOARD_IO_ST7701_MIXED_BUS
static uint64_t s_init_outputs;   /* the init lines on GPIOs, turned to outputs once and reset by stop */

static bool init_gpio_ready(void)
{
    uint64_t mask = 0;
    for (int line = 0; line < 3; line++) {
        mask |= s_wiring.pins[BOARD_IO_EXPANDER_INIT_CS + line] < 0 ? 1ULL << s_wiring.init_gpio[line] : 0;
    }
    if (mask & ~s_init_outputs) {
        gpio_config_t outputs = {.pin_bit_mask = mask, .mode = GPIO_MODE_OUTPUT};
        if (gpio_config(&outputs) != ESP_OK) {
            return false;
        }
        s_init_outputs = mask;
    }
    return true;
}
#endif

const st7701_port_t *board_io_expander_lines_init_port(void)
{
    static const st7701_port_t PORT = {.pin = init_pin, .wait_ms = init_wait};
    const int *wired = &s_wiring.pins[BOARD_IO_EXPANDER_INIT_CS];
#if BOARD_IO_ST7701_MIXED_BUS
    return s_chip && (wired[0] >= 0 || wired[1] >= 0 || wired[2] >= 0) && board_io_st7701_lines_wired(s_wiring.init_gpio, wired) &&
           init_gpio_ready() ? &PORT : NULL;
#else
    return s_chip && wired[0] >= 0 && wired[1] >= 0 && wired[2] >= 0 ? &PORT : NULL;
#endif
}

/* exhold= then chg=, a pin in both once at chg's level. A hold that cannot be driven is said and skipped. */
static void holds_drive(board_io_expander_kind_t kind, i2c_master_bus_handle_t bus)
{
    board_io_expander_hold_t plain[BOARD_IO_HOLD_MAX], holds[BOARD_IO_HOLD_MAX * 2];
    int plain_count = board_io_expander_holds_parse(s_wiring.holds, plain);
    int count = board_io_holds_merge(plain, plain_count > 0 ? plain_count : 0, s_wiring.charge, s_wiring.charge_count, holds);
    for (int index = 0; index < count; index++) {
        int address = holds[index].address;
        board_io_expander_handle_t chip = address == s_wiring.address ? s_chip : NULL;
        for (int known = 0; !chip && known < s_held_count; known++) {
            chip = s_held[known].address == address ? s_held[known].handle : NULL;
        }
        esp_err_t result = ESP_OK;
        if (!chip) {
            result = board_io_expander_open(bus, kind, (uint8_t) address, &chip);
            if (result == ESP_OK) {
                s_held[s_held_count++] = (held_chip_t) {address, chip};
            }
        }
        result = result == ESP_OK ? board_io_expander_set(chip, holds[index].pin, holds[index].level) : result;
        ESP_LOGI(TAG, "expander 0x%02x P%d held %s: %s", address, holds[index].pin,
                 holds[index].level ? "high" : "low", esp_err_to_name(result));
    }
}

/* A GT911 behind it latches its address from INT as reset rises, so INT is driven for the board's address (low 0x5D,
 * high 0x14) from 10 ms before reset until 200 ms after, then let go - Espressif's ESP32_Display_Panel board headers
 * for the Waveshare 4.3/7 and the CrowPanel 7.0 do the same. Reset is held 100 ms. */
static void resets_pulse(void)
{
    int irq = s_wiring.pins[BOARD_IO_EXPANDER_TOUCH_RESET] >= 0 ? s_wiring.touch_interrupt : -1;
    if (irq >= 0) {
        gpio_config_t config = {.pin_bit_mask = 1ULL << irq, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&config);
        gpio_set_level(irq, s_wiring.touch_address == BOARD_IO_GT911_ADDRESS_BACKUP);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bool resets = board_io_expander_lines_role(BOARD_IO_EXPANDER_LCD_RESET, true)
                  | board_io_expander_lines_role(BOARD_IO_EXPANDER_TOUCH_RESET, true);
    if (resets) {
        vTaskDelay(pdMS_TO_TICKS(100));
        board_io_expander_lines_role(BOARD_IO_EXPANDER_LCD_RESET, false);
        board_io_expander_lines_role(BOARD_IO_EXPANDER_TOUCH_RESET, false);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (irq >= 0) {
        gpio_set_direction(irq, GPIO_MODE_INPUT);
    }
}

esp_err_t board_io_expander_lines_start(const board_io_expander_wiring_t *wiring)
{
    board_io_expander_lines_stop();
    s_wiring = *wiring;
    if (!s_wiring.chip[0]) {
        return ESP_OK;
    }
    board_io_expander_kind_t kind = board_io_expander_kind(s_wiring.chip);
    i2c_master_bus_handle_t bus = s_bus = board_io_i2c_lease(s_wiring.bus[0], s_wiring.bus[1], BOARD_IO_I2C_UNFILTERED);
    esp_err_t error = kind == BOARD_IO_EXPANDER_KIND_COUNT ? ESP_ERR_NOT_SUPPORTED
                      : bus ? board_io_expander_open(bus, kind, (uint8_t) s_wiring.address, &s_chip)
                            : ESP_ERR_INVALID_STATE;
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "io expander %s at 0x%02x on sda %d scl %d: %s - the panel behind it cannot be driven",
                 s_wiring.chip, s_wiring.address, s_wiring.bus[0], s_wiring.bus[1], esp_err_to_name(error));
        return error;
    }
    board_io_expander_lines_role(BOARD_IO_EXPANDER_BACKLIGHT, false);
    holds_drive(kind, bus);
    if (board_io_expander_lines_role(BOARD_IO_EXPANDER_LCD_POWER, true)) {
        vTaskDelay(pdMS_TO_TICKS(50));   /* the supply settles before reset moves (Seeed reTerminal D1001 BSP) */
    }
    resets_pulse();
    ESP_LOGW(TAG, "io expander %s at 0x%02x: unverified on glass", s_wiring.chip, s_wiring.address);
    return ESP_OK;
}

void board_io_expander_lines_stop(void)
{
    board_io_expander_lines_role(BOARD_IO_EXPANDER_BACKLIGHT, false);
    board_io_expander_lines_role(BOARD_IO_EXPANDER_LCD_POWER, false);
    while (s_held_count) {
        board_io_expander_close(s_held[--s_held_count].handle);
    }
    board_io_expander_close(s_chip);
    s_chip = NULL;
#if BOARD_IO_ST7701_MIXED_BUS
    for (int pin = 0; s_init_outputs; pin++, s_init_outputs >>= 1) {   /* the probe's next map may want these pins */
        if (s_init_outputs & 1) {
            gpio_reset_pin(pin);
        }
    }
#endif
    if (s_bus) {
        board_io_i2c_release(s_bus);   /* the last lease frees the pair for the probe's bit-banged scans */
        s_bus = NULL;
    }
}

#if BOARD_IO_EXPANDER_HELPER
bool board_io_expander_lines_dims(void)
{
    return s_chip && s_wiring.pins[BOARD_IO_EXPANDER_BACKLIGHT] == BOARD_IO_HELPER_BACKLIGHT_LINE
           && board_io_helper_commands_of(board_io_expander_kind(s_wiring.chip));
}

bool board_io_expander_lines_dim(int level)
{
    if (!board_io_expander_lines_dims()) {
        return false;
    }
    esp_err_t result = board_io_expander_dim(s_chip, BOARD_IO_HELPER_BACKLIGHT_LINE, level);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "backlight level %d refused (%s)", level, esp_err_to_name(result));
    }
    return true;
}
#endif
