/* @req HW-288. See board_io_init_driver.h. A table stays in flash: it is written as it arrives and read as it is sent, a piece at a time. */
#include "sdkconfig.h"

#if CONFIG_BOARD_IO_INIT_TABLE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "board_io_init_driver.h"
#include "board_io_steps.h"
#include "board_io_tokens.h"
#include "dcs_panel.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"

/* Piece 0 of a record, before the tables' own bytes: per table its id, then how many pieces it takes; the controller's name is the rest. */
enum { FORMAT, FLAGS, CLOCK_MHZ, ID_REGISTER, ID_LENGTH, TABLES, TABLE_ROWS };
enum { FORMAT_NOW = 2, ID_MAX = 4, TABLES_MAX = 4, NAME_MAX = 23, PIECES_MAX = 100 };
enum { SLOTS = 2, NO_SLOT = -1 };

enum { ID_CLOCK_HZ = 3 * 1000 * 1000, ID_READ_OPCODE = 0x0B };
enum { TRIAL_US = 60 * 1000 * 1000 };   /* a crash this soon after the stored table was taken up is laid on it */
#define ON_TRIAL 0x4c495431u

static const char *TAG = "lcdinit";
static const char KEY[] = "slot";   /* the slot in use: the one write that makes a record count */

typedef struct {
    uint8_t     bytes[BOARD_IO_PIECE_BYTES + 1];
    const char *name;
} head_t;

static uint8_t s_first, s_pieces;   /* the picked table's pieces; none before board_io_init_identify() or create() */
static bool    s_skipped, s_even;
static RTC_NOINIT_ATTR uint32_t s_trial;   /* ON_TRIAL while the stored table is new to this start; kept across a crash */

static esp_timer_handle_t s_trial_timer;

static void trial_over(void *unused)
{
    (void) unused;
    s_trial = 0;
    esp_timer_delete(s_trial_timer);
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
    const esp_timer_create_args_t args = {.callback = trial_over, .name = "lcdinit"};
    s_trial = ON_TRIAL;
    if (esp_timer_create(&args, &s_trial_timer) == ESP_OK) {
        esp_timer_start_once(s_trial_timer, TRIAL_US);
    }
}

/* A slot's own namespace, or for NO_SLOT the one that names the slot in use. */
static esp_err_t open_slot(int slot, nvs_open_mode_t mode, nvs_handle_t *store)
{
    const char space[] = {'l', 'c', 'd', 'i', 'n', 'i', 't', slot == NO_SLOT ? '\0' : (char) ('0' + slot), '\0'};
    return nvs_open(space, mode, store);
}

static int slot_in_use(void)
{
    nvs_handle_t store;
    uint8_t slot = SLOTS;
    if (open_slot(NO_SLOT, NVS_READONLY, &store) == ESP_OK) {
        nvs_get_u8(store, KEY, &slot);
        nvs_close(store);
    }
    return slot < SLOTS ? slot : NO_SLOT;
}

static int spare_slot(void)
{
    return slot_in_use() == 0 ? 1 : 0;
}

static esp_err_t closed(nvs_handle_t store, esp_err_t error)
{
    error = error ? error : nvs_commit(store);
    nvs_close(store);
    return error;
}

/* Everything in a slot (or the mark, for NO_SLOT) gone; one that never held anything is not made for it. */
static esp_err_t empty(int slot)
{
    nvs_handle_t store;
    if (open_slot(slot, NVS_READONLY, &store) != ESP_OK) {
        return ESP_OK;
    }
    nvs_close(store);
    esp_err_t error = open_slot(slot, NVS_READWRITE, &store);
    return error ? error : closed(store, nvs_erase_all(store));
}

static const char *key_of(int index, char key[3])
{
    key[0] = (char) ('0' + index / 10), key[1] = (char) ('0' + index % 10), key[2] = '\0';
    return key;
}

static int read_piece(int slot, int index, uint8_t out[BOARD_IO_PIECE_BYTES])
{
    char key[3];
    nvs_handle_t store;
    size_t size = BOARD_IO_PIECE_BYTES;
    if (open_slot(slot, NVS_READONLY, &store) != ESP_OK) {
        return -1;
    }
    esp_err_t error = nvs_get_blob(store, key_of(index, key), out, &size);
    nvs_close(store);
    return error == ESP_OK ? (int) size : -1;
}

/* The pieces the head counts, itself included, and its name at `*name`; 0 for a head this image does not take. */
static int head_pieces(const uint8_t *head, int size, int *name)
{
    if (size <= TABLE_ROWS || head[FORMAT] != FORMAT_NOW || head[ID_LENGTH] > ID_MAX || !head[TABLES] || head[TABLES] > TABLES_MAX
        || (head[TABLES] > 1 && !head[ID_REGISTER]) || !head[ID_REGISTER] != !head[ID_LENGTH]) {
        return 0;
    }
    int row = head[ID_LENGTH] + 1, pieces = 1;
    *name = TABLE_ROWS + head[TABLES] * row;
    for (int at = TABLE_ROWS + head[ID_LENGTH]; at < *name && at < size; at += row) {
        pieces += head[at];
    }
    return size > *name && size - *name <= NAME_MAX ? pieces : 0;
}

static bool whole_steps(const uint8_t *steps, int size)
{
    int at = 0;
    while (at + BOARD_IO_STEP_HEAD <= size) {
        at += BOARD_IO_STEP_HEAD + steps[at + 1];
    }
    return at == size;
}

/* The slot read back: `count` pieces with `sum` over them, each of whole steps, as many as the head says. */
static bool slot_good(int slot, int count, uint32_t sum)
{
    uint8_t piece[BOARD_IO_PIECE_BYTES];
    uint32_t got = 0;
    int size = 1, name = 0, wanted = 0;
    for (int index = 0; index < count && size > 0; index++) {
        size = read_piece(slot, index, piece);
        if (size <= 0 || (index && !whole_steps(piece, size))) {
            return false;
        }
        wanted = index ? wanted : head_pieces(piece, size, &name);
        got = esp_rom_crc32_le(got, piece, (uint32_t) size);
    }
    return count > 1 && wanted == count && got == sum;
}

/* The bytes of `hex` over itself: how many, or 0 for anything else than 1 to BOARD_IO_PIECE_BYTES pairs. */
static size_t unhex(char *hex)
{
    size_t digits = strlen(hex);
    if (digits % 2 || digits > 2 * BOARD_IO_PIECE_BYTES) {
        return 0;
    }
    for (size_t at = 0; at < digits; at += 2) {
        int high = board_io_hex_digit(hex[at]), low = board_io_hex_digit(hex[at + 1]);
        if (high < 0 || low < 0) {
            return 0;
        }
        hex[at / 2] = (char) (high << 4 | low);
    }
    return digits / 2;
}

static esp_err_t write_piece(int slot, int index, char *hex)
{
    char key[3];
    nvs_handle_t store;
    size_t size = unhex(hex);
    esp_err_t error = size && index < PIECES_MAX ? ESP_OK : ESP_ERR_INVALID_ARG;
    error = error || index ? error : empty(slot);   /* piece 0 starts over */
    error = error ? error : open_slot(slot, NVS_READWRITE, &store);
    return error ? error : closed(store, nvs_set_blob(store, key_of(index, key), hex, size));
}

static esp_err_t use_slot(int slot)
{
    nvs_handle_t store;
    esp_err_t error = open_slot(NO_SLOT, NVS_READWRITE, &store);
    return error ? error : closed(store, nvs_set_u8(store, KEY, (uint8_t) slot));
}

esp_err_t board_io_init_forget(void)
{
    esp_err_t error = empty(NO_SLOT);
    for (int slot = 0; slot < SLOTS; slot++) {
        esp_err_t emptied = empty(slot);
        error = error ? error : emptied;
    }
    return error;
}

esp_err_t board_io_init_line(char *args)
{
    if (!strcmp(args, "clear")) {
        return board_io_init_forget();
    }
    int spare = spare_slot();
    bool end = !strncmp(args, "end ", 4);
    char *number = end ? args + 4 : args, *rest;
    unsigned long count = strtoul(number, &rest, 10);
    esp_err_t error = ESP_ERR_INVALID_ARG;
    if (rest != number && *rest == ' ' && count <= PIECES_MAX) {
        if (!end) {
            error = write_piece(spare, (int) count, rest + 1);
        } else if (slot_good(spare, (int) count, (uint32_t) strtoul(rest + 1, NULL, 16))) {
            error = use_slot(spare);
        } else {
            error = ESP_ERR_INVALID_CRC;
        }
    }
    if (error || end) {
        empty(spare_slot());   /* the old record, or half a new one: neither takes room from the settings */
    }
    return error;
}

void board_io_init_load(void)
{
    int slot = slot_in_use();
    s_skipped = crashed_on_it();
    empty(spare_slot());   /* what a transfer cut short left */
    if (s_skipped) {
        ESP_LOGE(TAG, "crashed on the stored table: skipped once; `lcdinit clear` erases it");
    } else if (slot != NO_SLOT) {
        start_trial();
    }
}

/* The head of the record in use where it names `controller` (NULL: any). */
static bool head_read(const char *controller, head_t *head)
{
    int slot = s_skipped ? NO_SLOT : slot_in_use(), name = 0;
    int size = slot == NO_SLOT ? 0 : read_piece(slot, 0, head->bytes);
    if (!head_pieces(head->bytes, size, &name)) {
        return false;
    }
    head->bytes[size] = '\0';
    head->name = (const char *) head->bytes + name;
    return !controller || !strcasecmp(controller, head->name);
}

/* The table whose id is `id`, or the only one of a record that reads none, is the one sent. */
static void pick(const uint8_t *head, const uint8_t *id)
{
    int length = head[ID_LENGTH], first = 1;
    s_pieces = 0;
    for (const uint8_t *row = head + TABLE_ROWS, *end = row + head[TABLES] * (length + 1); row < end; row += length + 1) {
        if (!length || !memcmp(row, id, (size_t) length)) {
            s_first = (uint8_t) first;
            s_pieces = row[length];
            return;
        }
        first += row[length];
    }
}

void board_io_init_identify(const char *controller, const board_io_qspi_io_t *config, int reset_gpio)
{
    head_t head;
    s_pieces = 0;
    if (!head_read(controller, &head) || !head.bytes[ID_REGISTER]) {
        return;
    }
    if (reset_gpio >= 0) {
        gpio_config_t output = {.pin_bit_mask = 1ULL << reset_gpio, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&output);
        dcs_panel_reset_pulse(reset_gpio, head.bytes[FLAGS] & BOARD_IO_INIT_RESET_HIGH);
    }
    board_io_qspi_io_t slow = *config;
    slow.pclk_hz = ID_CLOCK_HZ;
    esp_lcd_panel_io_handle_t io = NULL;
    if (board_io_qspi_io_open(&slow, &io) != ESP_OK) {
        return;
    }
    int command = (int) ((unsigned) ID_READ_OPCODE << 24 | (unsigned) head.bytes[ID_REGISTER] << 8);
    uint8_t id[ID_MAX] = {0};
    if (esp_lcd_panel_io_rx_param(io, command, id, head.bytes[ID_LENGTH]) == ESP_OK) {
        pick(head.bytes, id);
    }
    esp_lcd_panel_io_del(io);
    if (!s_pieces) {
        ESP_LOGE(TAG, "no table for id %02x%02x%02x%02x: nothing sent", id[0], id[1], id[2], id[3]);
    }
}

int board_io_init_clock_hz(const char *controller, int hz)
{
    head_t head;
    int most = head_read(controller, &head) ? head.bytes[CLOCK_MHZ] * 1000 * 1000 : 0;
    return most && most < hz ? most : hz;
}

bool board_io_init_even_windows(void)
{
    return s_even;
}

static int table_piece(int index, uint8_t out[BOARD_IO_PIECE_BYTES])
{
    return index < s_pieces ? read_piece(slot_in_use(), s_first + index, out) : 0;
}

static esp_err_t create(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    head_t head;
    if (!head_read(NULL, &head)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!head.bytes[ID_REGISTER]) {
        pick(head.bytes, NULL);
    }
    if (!s_pieces) {
        return ESP_ERR_NOT_SUPPORTED;   /* never an abort: the console stays up */
    }
    uint8_t flags = head.bytes[FLAGS];
    dcs_panel_config_t config = {.dialect = DCS_DIALECT_MIPI, .reset_gpio = args->reset_gpio, .bgr = args->bgr, .quad = args->quad,
                                 .piece = table_piece, .reset_high = flags & BOARD_IO_INIT_RESET_HIGH};
    s_even = flags & BOARD_IO_INIT_EVEN_WINDOWS;
    return dcs_panel_new(args->io, &config, out);
}

static const board_io_panel_driver_t DRIVER = {BOARD_IO_PANEL_UNKNOWN, BOARD_IO_BUS_SPI | BOARD_IO_BUS_QSPI | BOARD_IO_BUS_I80, create};

const board_io_panel_driver_t *board_io_init_driver(const char *controller)
{
    head_t head;
    return controller && head_read(controller, &head) ? &DRIVER : NULL;
}

#endif
