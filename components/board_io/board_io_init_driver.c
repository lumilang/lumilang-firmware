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
#include "esp_attr.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"

enum { ID_CLOCK_HZ = 3 * 1000 * 1000, ID_READ_OPCODE = 0x0B };
enum { TRIAL_US = 60 * 1000 * 1000 };   /* a crash this soon after the stored table was taken up is laid on it */
#define ON_TRIAL 0x4c495431u

static const char *TAG = "lcdinit";
static const char *const SPACE = "lcdinit", *const KEY = "table";

static uint8_t                *s_bytes;      /* the record held, which s_record points into */
static board_io_init_record_t *s_record;     /* on the heap: a start without a record keeps 4 B for it */
static board_io_lcd_command_t *s_commands;   /* the panel built from it keeps these */
static uint8_t                 s_id[BOARD_IO_INIT_ID_MAX];
static bool                    s_identified, s_even;
static board_io_init_feed_t    s_feed;
static RTC_NOINIT_ATTR uint32_t s_trial;   /* ON_TRIAL while the stored table is new to this start; kept across a crash */

static void trial_over(void *unused)
{
    (void) unused;
    s_trial = 0;
}

/* True once after a crash (or brownout) that came while the stored table was on trial: this start goes without it, so a table that
 * takes the panel down cannot do so again and again, and `lcdinit clear` can be typed. */
static bool crashed_on_it(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    bool crash = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT || why == ESP_RST_BROWNOUT;
    bool on_it = crash && s_trial == ON_TRIAL;
    s_trial = 0;
    return on_it;
}

static void start_trial(void)
{
    static esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {.callback = trial_over, .name = "lcdinit"};
    s_trial = ON_TRIAL;
    if (timer || esp_timer_create(&args, &timer) == ESP_OK) {
        esp_timer_start_once(timer, TRIAL_US);
    }
}

/* `bytes` (malloc'd, a record the parser took, or NULL) is held from now on. */
static void hold(uint8_t *bytes, size_t length)
{
    free(s_commands);
    free(s_bytes);
    free(s_record);
    s_commands = NULL;
    s_identified = false;
    s_bytes = bytes;
    s_record = bytes ? malloc(sizeof *s_record) : NULL;
    if (!s_record || board_io_init_record_parse(bytes, length, s_record) != NULL) {
        free(s_record);
        s_record = NULL;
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
    if (crashed_on_it()) {
        ESP_LOGE(TAG, "crashed on the stored table: skipped once; `lcdinit clear` erases it");
        return;
    }
    if (nvs_open(SPACE, NVS_READONLY, &store) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(store, KEY, NULL, &length) == ESP_OK && length <= BOARD_IO_INIT_RECORD_MAX) {
        uint8_t *bytes = malloc(length);
        if (bytes && nvs_get_blob(store, KEY, bytes, &length) == ESP_OK) {
            hold(bytes, length);
            if (s_bytes) {
                start_trial();
            }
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
    /* A complete record passed the parser: its name's length is byte 7, the name follows, the table count is 2 past it. */
    int name = bytes ? bytes[7] : 0;
    int said = snprintf(answer, size, "{\"t\":\"lcdinit\",\"stored\":%s,\"controller\":\"%.*s\",\"tables\":%u",
                        whole ? "true" : "false", name, bytes ? (const char *) bytes + 8 : "", bytes ? bytes[10 + name] : 0u);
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
    if (!board_io_init_driver(controller) || !s_record->id_register) {
        return;
    }
    if (reset_gpio >= 0) {
        gpio_config_t output = {.pin_bit_mask = 1ULL << reset_gpio, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&output);
        dcs_panel_reset_pulse(reset_gpio, s_record->flags & BOARD_IO_INIT_RESET_HIGH);
    }
    board_io_qspi_io_t slow = *config;
    slow.pclk_hz = ID_CLOCK_HZ;
    esp_lcd_panel_io_handle_t io = NULL;
    if (board_io_qspi_io_open(&slow, &io) != ESP_OK) {
        return;
    }
    int command = (int) ((unsigned) ID_READ_OPCODE << 24 | (unsigned) s_record->id_register << 8);
    memset(s_id, 0, sizeof s_id);
    s_identified = esp_lcd_panel_io_rx_param(io, command, s_id, s_record->id_length) == ESP_OK;
    esp_lcd_panel_io_del(io);
}

int board_io_init_clock_hz(const char *controller, int hz)
{
    int most = board_io_init_driver(controller) ? s_record->clock_mhz * 1000 * 1000 : 0;
    return most && most < hz ? most : hz;
}

bool board_io_init_even_windows(void)
{
    return s_even;
}

static esp_err_t create(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    if (!s_record) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    int picked = board_io_init_record_pick(s_record, s_identified ? s_id : NULL);
    if (picked < 0) {
        ESP_LOGE(TAG, "%s: no table for id %s%02x%02x%02x%02x: nothing sent", s_record->controller,
                 s_identified ? "" : "unread ", s_id[0], s_id[1], s_id[2], s_id[3]);
        return ESP_ERR_NOT_SUPPORTED;   /* never an abort: the console stays up */
    }
    const board_io_init_table_t *table = &s_record->table[picked];
    free(s_commands);
    s_commands = malloc(table->steps * sizeof *s_commands);
    if (!s_commands) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    board_io_init_record_commands(table, s_commands);
    dcs_panel_config_t config = {.dialect = DCS_DIALECT_MIPI, .reset_gpio = args->reset_gpio, .bgr = args->bgr, .quad = args->quad,
                                 .init = s_commands, .init_count = table->steps,
                                 .reset_high = s_record->flags & BOARD_IO_INIT_RESET_HIGH};
    s_even = s_record->flags & BOARD_IO_INIT_EVEN_WINDOWS;
    return dcs_panel_new(args->io, &config, out);
}

static const board_io_panel_driver_t DRIVER = {BOARD_IO_PANEL_UNKNOWN, BOARD_IO_BUS_SPI | BOARD_IO_BUS_QSPI | BOARD_IO_BUS_I80, create};

const board_io_panel_driver_t *board_io_init_driver(const char *controller)
{
    return s_bytes && controller && !strcasecmp(controller, s_record->controller) ? &DRIVER : NULL;
}

#endif
