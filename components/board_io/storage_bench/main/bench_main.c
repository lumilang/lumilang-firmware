/* @req HW-220. Storage bench: mount the card a row or a line wires, write a file, read it back, unmount; in no default image. */
#include <stdio.h>
#include <string.h>

#include "board_io_storage_esp.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"

static const char *TAG = "storage_bench";
static const char *TEXT = "board_io storage bench\n";

/* The panel hands its open expander over; the bench opens one on the configured bus. NULL when none is configured. */
static board_io_expander_handle_t expander_open(int address)
{
    i2c_master_bus_handle_t bus;
    board_io_expander_handle_t expander = NULL;
    const i2c_master_bus_config_t config = {.i2c_port = -1, .sda_io_num = CONFIG_BENCH_STORAGE_I2C_SDA, .scl_io_num = CONFIG_BENCH_STORAGE_I2C_SCL,
                                            .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    if (CONFIG_BENCH_STORAGE_I2C_SDA < 0 || i2c_new_master_bus(&config, &bus) != ESP_OK
        || board_io_expander_open(bus, board_io_expander_kind(CONFIG_BENCH_STORAGE_EXPANDER), (uint8_t) address, &expander) != ESP_OK) {
        ESP_LOGE(TAG, "the card is selected through expander 0x%02x, which the bench could not open", address);
    }
    return expander;
}

/* The file written and read back whole; true when the bytes match. */
static bool round_trip(const char *path)
{
    char back[64] = {0};
    FILE *file = fopen(path, "w");
    bool written = file && fputs(TEXT, file) >= 0;
    if (file) {
        fclose(file);
    }
    file = fopen(path, "r");
    bool read = file && fgets(back, sizeof back, file);
    if (file) {
        fclose(file);
    }
    return written && read && !strcmp(back, TEXT);
}

void app_main(void)
{
    board_io_storage_wiring_t from_line;
    char reason[BOARD_IO_STORAGE_REASON_MAX];
    const board_io_storage_wiring_t *wiring = board_io_storage_for_board(CONFIG_BENCH_STORAGE_BOARD);
    if (CONFIG_BENCH_STORAGE_LINE[0]) {
        wiring = board_io_storage_line_parse(CONFIG_BENCH_STORAGE_LINE, &from_line, reason, sizeof reason) ? NULL : &from_line;
    }
    if (!wiring) {
        ESP_LOGE(TAG, "no wiring: board '%s', line '%s'%s%s", CONFIG_BENCH_STORAGE_BOARD, CONFIG_BENCH_STORAGE_LINE,
                 CONFIG_BENCH_STORAGE_LINE[0] ? ", " : "", CONFIG_BENCH_STORAGE_LINE[0] ? reason : "");
        return;
    }
    board_io_storage_t *storage;
    esp_err_t error = board_io_storage_mount(wiring, wiring->select_address ? expander_open(wiring->select_address) : NULL, "/sdcard", &storage);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(error));
        return;
    }
    sdmmc_card_print_info(stdout, board_io_storage_card(storage));
    ESP_LOGI(TAG, "round trip %s", round_trip("/sdcard/bench.txt") ? "ok" : "FAILED");
    board_io_storage_unmount(storage);
    ESP_LOGI(TAG, "done");
}
