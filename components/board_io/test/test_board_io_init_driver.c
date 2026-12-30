/* @req HW-288. board_io_init_driver.c on the host: a stored record over fake NVS, reset reasons, GPIO and clock. The records
 * come as `lcdinit` words in the files named on the command line. Nothing here ran on a display. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_init_driver.h"
#include "driver/gpio.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"
#include "esp_system.h"
#include "nvs.h"

static uint8_t s_stored[8192];
static size_t s_stored_length;
static esp_reset_reason_t s_reason = ESP_RST_POWERON;
static char s_levels[32];

esp_reset_reason_t esp_reset_reason(void) { return s_reason; }
const char *esp_err_to_name(esp_err_t error) { (void) error; return "error"; }
esp_err_t nvs_open(const char *space, nvs_open_mode_t mode, nvs_handle_t *out) { (void) space, (void) mode; *out = 1; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t store, const char *key, void *out, size_t *length)
{
    (void) store, (void) key;
    if (!s_stored_length) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out) {
        memcpy(out, s_stored, s_stored_length);
    }
    *length = s_stored_length;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t store, const char *key, const void *value, size_t length)
{
    (void) store, (void) key;
    memcpy(s_stored, value, length);
    s_stored_length = length;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t store, const char *key) { (void) store, (void) key; s_stored_length = 0; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t store) { (void) store; return ESP_OK; }
void nvs_close(nvs_handle_t store) { (void) store; }
esp_err_t board_io_qspi_io_open(const board_io_qspi_io_t *config, esp_lcd_panel_io_handle_t *out) { (void) config; *out = (esp_lcd_panel_io_handle_t) 1; return ESP_OK; }

static void on_gpio(int pin, int level)
{
    if (pin == 5 && strlen(s_levels) + 1 < sizeof s_levels) {
        s_levels[strlen(s_levels)] = (char) ('0' + level);
    }
}

static void say(const char *args, bool keep)
{
    char answer[160];
    board_io_init_line(args, keep, answer, sizeof answer);
}

/* A start after `reason`: the RAM record gone, the flash one loaded. */
static int start(esp_reset_reason_t reason)
{
    say("clear", false);
    s_reason = reason;
    board_io_init_load();
    return board_io_init_driver("ST77916") != NULL;
}

static void store(const char *path)
{
    static char line[256];
    FILE *file = fopen(path, "r");
    if (!file) {
        exit(2);
    }
    while (fgets(line, sizeof line, file)) {
        line[strcspn(line, "\n")] = '\0';
        say(line, true);
    }
    fclose(file);
}

int main(int count, char **paths)
{
    if (count != 3) {
        return 2;
    }
    epd_stub_on_gpio = on_gpio;
    store(paths[1]);   /* a table per id, reset pin active high, 20 MHz */
    printf("power on: %d\n", start(ESP_RST_POWERON));
    printf("panic at once: %d\n", start(ESP_RST_PANIC));
    printf("restart after that: %d\n", start(ESP_RST_SW));
    epd_stub_advance(61000);
    printf("panic after a minute: %d\n", start(ESP_RST_PANIC));
    epd_stub_advance(61000);
    printf("watchdog late, then early: %d", start(ESP_RST_TASK_WDT));
    printf(" %d\n", start(ESP_RST_TASK_WDT));
    start(ESP_RST_SW);
    printf("clock: %d %d %d\n", board_io_init_clock_hz("ST77916", 40000000), board_io_init_clock_hz("ST77916", 10000000),
           board_io_init_clock_hz("ILI9341", 40000000));
    esp_lcd_panel_handle_t panel = NULL;
    board_io_panel_args_t args = {.io = (esp_lcd_panel_io_handle_t) 1, .reset_gpio = 5};
    board_io_qspi_io_t config = {0};
    board_io_init_identify("ST77916", &config, 5);
    printf("identify reset levels: %s\n", s_levels);
    printf("id not read: %#x\n", (unsigned) board_io_init_driver("ST77916")->create(&args, &panel));
    store(paths[2]);   /* one table, reset pin active high */
    start(ESP_RST_SW);
    if (board_io_init_driver("ST77916")->create(&args, &panel) != ESP_OK) {
        return 1;
    }
    memset(s_levels, 0, sizeof s_levels);
    panel->reset(panel);
    printf("reset levels: %s\n", s_levels);
    panel->del(panel);
    say("clear", true);
    printf("after clear: %d\n", start(ESP_RST_POWERON));
    say("clear", false);
    return 0;
}
