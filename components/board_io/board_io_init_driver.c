/* @req HW-288. See board_io_init_driver.h. */
#include "sdkconfig.h"

#if CONFIG_BOARD_IO_INIT_TABLE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "board_io_init_driver.h"
#include "board_io_init_table.h"
#include "dcs_panel.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

enum { ID_CLOCK_HZ = 3 * 1000 * 1000, ID_READ_OPCODE = 0x0B, RESET_LOW_MS = 20, RESET_SETTLE_MS = 120 };

static const char *TAG = "lcdinit";
static const char *const SPACE = "lcdinit", *const KEY = "table";

static uint8_t                *s_bytes;      /* the record held, which s_record points into */
static board_io_init_record_t  s_record;
static board_io_lcd_command_t *s_commands;   /* the panel built from it keeps these */
static uint8_t                 s_id[BOARD_IO_INIT_ID_MAX];
static bool                    s_identified, s_even;
static board_io_init_feed_t    s_feed;

/* `bytes` (malloc'd, a record the parser took, or NULL) is held from now on. */
static void hold(uint8_t *bytes, size_t length)
{
    free(s_commands);
    free(s_bytes);
    s_commands = NULL;
    s_identified = false;
    s_bytes = bytes;
    if (board_io_init_record_parse(bytes, length, &s_record) != NULL) {
        free(s_bytes);
        s_bytes = NULL;
    }
}

static esp_err_t stored(uint8_t *bytes, size_t length)
{
    nvs_handle_t store;
    esp_err_t error = nvs_open(SPACE, NVS_READWRITE, &store);
    if (error != ESP_OK) {
        return error;
    }
    error = bytes ? nvs_set_blob(store, KEY, bytes, length) : nvs_erase_key(store, KEY);
    error = error == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : error;
    error = error ? error : nvs_commit(store);
    nvs_close(store);
    return error;
}

void board_io_init_load(void)
{
    nvs_handle_t store;
    size_t length = 0;
    if (nvs_open(SPACE, NVS_READONLY, &store) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(store, KEY, NULL, &length) == ESP_OK && length <= BOARD_IO_INIT_RECORD_MAX) {
        uint8_t *bytes = malloc(length);
        if (bytes && nvs_get_blob(store, KEY, bytes, &length) == ESP_OK) {
            hold(bytes, length);
        } else {
            free(bytes);
        }
    }
    nvs_close(store);
}

void board_io_init_line(const char *args, bool keep, char *answer, size_t size)
{
    const char *why;
    board_io_init_fed_t fed = board_io_init_feed(&s_feed, args, &why);
    if (fed == BOARD_IO_INIT_REFUSED) {
        snprintf(answer, size, "{\"t\":\"lcdinit\",\"stored\":false,\"err\":\"%s\"}", why);
        return;
    }
    if (fed == BOARD_IO_INIT_MORE) {
        snprintf(answer, size, "{\"t\":\"lcdinit\",\"got\":%u,\"of\":%u}", (unsigned) s_feed.got, (unsigned) s_feed.total);
        return;
    }
    bool whole = fed == BOARD_IO_INIT_COMPLETE;
    uint8_t *bytes = whole ? s_feed.bytes : NULL;
    size_t length = whole ? s_feed.total : 0;
    s_feed = (board_io_init_feed_t) {0};
    board_io_init_record_t record = {0};
    board_io_init_record_parse(bytes, length, &record);
    int said = snprintf(answer, size, "{\"t\":\"lcdinit\",\"stored\":%s,\"controller\":\"%s\",\"tables\":%u",
                        whole ? "true" : "false", record.controller, (unsigned) record.tables);
    if (keep) {
        esp_err_t error = stored(bytes, length);
        free(bytes);
        if (error != ESP_OK) {
            snprintf(answer, size, "{\"t\":\"lcdinit\",\"stored\":false,\"err\":\"%s\"}", esp_err_to_name(error));
            return;
        }
        snprintf(answer + said, size - (size_t) said, ",\"note\":\"used from the next start\"}");
    } else {
        hold(bytes, length);
        snprintf(answer + said, size - (size_t) said, "}");
    }
}

void board_io_init_identify(const char *controller, const board_io_qspi_io_t *config, int reset_gpio)
{
    s_identified = false;
    if (!board_io_init_driver(controller) || !s_record.id_register) {
        return;
    }
    if (reset_gpio >= 0) {
        gpio_config_t output = {.pin_bit_mask = 1ULL << reset_gpio, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&output);
        gpio_set_level(reset_gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(RESET_LOW_MS));
        gpio_set_level(reset_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(RESET_SETTLE_MS));
    }
    board_io_qspi_io_t slow = *config;
    slow.pclk_hz = ID_CLOCK_HZ;
    esp_lcd_panel_io_handle_t io = NULL;
    if (board_io_qspi_io_open(&slow, &io) != ESP_OK) {
        return;
    }
    int command = (int) ((unsigned) ID_READ_OPCODE << 24 | (unsigned) s_record.id_register << 8);
    memset(s_id, 0, sizeof s_id);
    s_identified = esp_lcd_panel_io_rx_param(io, command, s_id, s_record.id_length) == ESP_OK;
    esp_lcd_panel_io_del(io);
}

bool board_io_init_even_windows(void)
{
    return s_even;
}

static esp_err_t create(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    int picked = board_io_init_record_pick(&s_record, s_identified ? s_id : NULL);
    if (picked < 0) {
        ESP_LOGE(TAG, "%s: no start-up table for the id read (%s%02x %02x %02x %02x): nothing is sent", s_record.controller,
                 s_identified ? "" : "not read, ", s_id[0], s_id[1], s_id[2], s_id[3]);
        return ESP_ERR_NOT_FOUND;
    }
    const board_io_init_table_t *table = &s_record.table[picked];
    free(s_commands);
    s_commands = malloc(table->steps * sizeof *s_commands);
    if (!s_commands) {
        return ESP_ERR_NO_MEM;
    }
    board_io_init_record_commands(table, s_commands);
    dcs_panel_config_t config = {.dialect = DCS_DIALECT_MIPI, .reset_gpio = args->reset_gpio, .bgr = args->bgr, .quad = args->quad,
                                 .init = s_commands, .init_count = table->steps};
    s_even = s_record.flags & BOARD_IO_INIT_EVEN_WINDOWS;
    return dcs_panel_new(args->io, &config, out);
}

static const board_io_panel_driver_t DRIVER = {BOARD_IO_PANEL_UNKNOWN, BOARD_IO_BUS_SPI | BOARD_IO_BUS_QSPI | BOARD_IO_BUS_I80, create};

const board_io_panel_driver_t *board_io_init_driver(const char *controller)
{
    return s_bytes && controller && !strcasecmp(controller, s_record.controller) ? &DRIVER : NULL;
}

#endif
