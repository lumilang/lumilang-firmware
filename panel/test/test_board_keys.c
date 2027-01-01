/* @req HW-42 @req HW-172. A configuration stored without k0 or part takes its board file's keys or parts; one with them keeps its own. */
#include <stdlib.h>

#include "../main/panel_config.c"
#include "board_io_motion.h"
#include "platform.h"
#include "config_host.h"

esp_log_level_t host_log_level = ESP_LOG_INFO;   /* the shim's log gate: the report's lines are shown */
bool panel_ota_unconfirmed(void) { return false; }   /* a USB flash: no probation */

static int s_failures;

static void check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += !ok;
}

/* The rows a setup line stores for a 400x300 SPI panel with no touch, and no key. */
static void store_board(const char *id)
{
    fake_nvs_reset(), panel_nvs_start();
    fake_nvs_put_str(NS, "id", id);
    fake_nvs_put_i32(NS, "bus", PANEL_BUS_SPI);
    fake_nvs_put_i32(NS, "w", 400);
    fake_nvs_put_i32(NS, "h", 300);
    fake_nvs_put_i32(NS, "s0", 12);
}

static bool loads_keys(panel_config_t *config, int first, int second)
{
    static const int none[4] = {-1, -1, -1, -1};
    return panel_config_load(config) == ESP_OK && config->keys[0] == first && config->keys[1] == second &&
           !memcmp(&config->keys[2], none, sizeof none);
}

int main(void)
{
    panel_config_t config;
    static panel_config_t unlit = {.bus = PANEL_BUS_SPI, .sig = {-1, -1, -1, -1, -1, -1, -1}};
    check(!panel_darkens(&unlit), "no backlight pin and no rail: nothing goes dark");   /* @req HW-285 */
    strcpy(unlit.parts, "cores3bl:touch:0x34:-");
    check(panel_darkens(&unlit), "the CoreS3's light is its power chip's rail, so the panel goes dark");
    strcpy(unlit.parts, "ws206pwr:touch:0x34:-");
    check(!panel_darkens(&unlit), "the 2.06's rail is a supply, not a light");
    store_board("nm-epd-420");
    check(loads_keys(&config, 45, 0), "nm-epd-420 with no k0 stored gets the board file's USER 45, BOOT 0");
    check(!strcmp(key_source(&config), "from the board file (none stored)"), "the report names the board file as the source");
    panel_config_report(&config);

    store_board("nm-epd-420");
    fake_nvs_put_i32(NS, "k0", 7);
    check(loads_keys(&config, 7, -1), "a stored k0 wins over the board file");
    check(!strcmp(key_source(&config), "stored"), "the report names NVS as the source");

    store_board("nm-epd-420");
    fake_nvs_put_i32(NS, "k0", -1);
    check(loads_keys(&config, -1, -1), "a stored k0 of -1 is no key, not the board file's");

    store_board("m5dial");
    check(loads_keys(&config, 42, -1) && config.knob[0] == 41 && config.knob[1] == 40, "an M5Dial with neither stored gets the board file's press and knob");
    store_board("m5dial");
    fake_nvs_put_i32(NS, "k0", 42);
    check(loads_keys(&config, 42, -1) && config.knob[0] == 41, "set up with its key before the line carried a knob, it gets the knob");
    fake_nvs_put_i32(NS, "kn0", -1);
    check(loads_keys(&config, 42, -1) && config.knob[0] == -1, "a stored knob of none stays none");
    store_board("m5dial");
    fake_nvs_put_i32(NS, "k0", 41);
    check(loads_keys(&config, 41, -1) && config.knob[0] == -1, "with keys of a person's own, no knob is taken");

    store_board("dlc35010r");
    check(loads_keys(&config, -1, -1) && !strcmp(key_source(&config), "none stored"), "a board file with no keys gives none");
    panel_config_report(&config);

    store_board("m5stack-tab5");
    check(panel_config_load(&config) == ESP_OK && !strcmp(config.parts, "bmi270:touch:0x68:-,rx8130:touch:0x32:-,ina226:touch:0x41:-:5000:-1:2"),
          "a Tab5 with no part stored gets the board file's motion sensor, clock and INA226");
    const char *board_file = panel_config_board_parts("m5stack-tab5");
    store_board("m5stack-tab5");
    fake_nvs_put_str(NS, "part", "rx8130:touch:0x32:-,ina226:touch:0x41:-:5000:-1:2");   /* @req DEV-44: what the page writes */
    check(panel_config_load(&config) == ESP_OK && board_io_part_source(config.parts, board_file, BOARD_IO_MOTION_CHIPS) == board_file,
          "a Tab5 whose stored line names no motion sensor takes the board file's");
    store_board("m5stack-tab5");
    fake_nvs_put_str(NS, "part", "");
    check(panel_config_load(&config) == ESP_OK && !config.parts[0] && !board_io_part_source(config.parts, board_file, BOARD_IO_MOTION_CHIPS),
          "a stored empty part is none, not the board file's");
    store_board("nm-epd-420");
    check(panel_config_load(&config) == ESP_OK && !board_io_part_source(config.parts, panel_config_board_parts(config.id), BOARD_IO_MOTION_CHIPS),
          "a board that declares no motion sensor has none to open");
    return s_failures ? 1 : 0;
}
