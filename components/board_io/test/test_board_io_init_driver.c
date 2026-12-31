/* @req HW-288. board_io_init_driver.c and dcs_panel.c on the host, over a fake settings flash that can fill up and lose power at any write,
 * and a fake QSPI io, clock and GPIO. Each stdin line is one command:
 *   say WORDS      the words after `lcdinit`, as a console hands them over; prints ok or the error
 *   start REASON   a start after that reset reason
 *   open NAME ID   the panel NAME brought up, its id register answering ID (hex, "-": the read fails); prints what reaches the wire
 *   clock NAME HZ  the bus clock
 *   room N         the flash holds N items from now on
 *   cut N          the power goes before write N from now; the rest up to the next start is not run
 *   later MS       time passes
 *   items          how many items the flash holds
 * Nothing here ran on a display. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_init_driver.h"
#include "dcs_wire.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "nvs.h"

enum { ITEMS = 256, HANDLES = 8 };
static struct { char space[16], key[16]; uint8_t bytes[128]; size_t length; } s_items[ITEMS];
static struct { char space[16]; bool open, writes; } s_handles[HANDLES];
static int s_room = ITEMS, s_writes_left = -1;
static jmp_buf s_power;
static esp_reset_reason_t s_reason = ESP_RST_POWERON;
static uint8_t s_id[4];
static bool s_id_answers;

esp_reset_reason_t esp_reset_reason(void) { return s_reason; }

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *bytes, uint32_t length)
{
    crc = ~crc;
    for (uint32_t at = 0; at < length; at++) {
        crc ^= bytes[at];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/* Every change of the flash passes here: the power may go before it. */
static void change(nvs_handle_t store)
{
    if (!s_handles[store].writes) {
        fprintf(stderr, "a write through a read-only handle\n");
        exit(3);
    }
    if (s_writes_left == 0) {
        longjmp(s_power, 1);
    }
    s_writes_left -= s_writes_left > 0;
}

static int items(void)
{
    int count = 0;
    for (int item = 0; item < ITEMS; item++) {
        count += s_items[item].space[0] != 0;
    }
    return count;
}

/* The item, or a free one to fill (`made`), or -1. */
static int find(nvs_handle_t store, const char *key, bool made)
{
    int free_item = -1;
    for (int item = 0; item < ITEMS; item++) {
        if (!strcmp(s_items[item].space, s_handles[store].space) && !strcmp(s_items[item].key, key)) {
            return item;
        }
        free_item = s_items[item].space[0] || free_item >= 0 ? free_item : item;
    }
    return made && items() < s_room ? free_item : -1;
}

esp_err_t nvs_open(const char *space, nvs_open_mode_t mode, nvs_handle_t *out)
{
    bool known = mode == NVS_READWRITE;
    for (int item = 0; item < ITEMS && !known; item++) {
        known = !strcmp(s_items[item].space, space);
    }
    if (!known) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    for (int handle = 1; handle < HANDLES; handle++) {
        if (!s_handles[handle].open) {
            s_handles[handle].open = true, s_handles[handle].writes = mode == NVS_READWRITE;
            snprintf(s_handles[handle].space, sizeof s_handles[handle].space, "%s", space);
            *out = handle;
            return ESP_OK;
        }
    }
    fprintf(stderr, "a handle is never closed\n");
    exit(3);
}

static esp_err_t put(nvs_handle_t store, const char *key, const void *value, size_t length)
{
    change(store);
    int item = find(store, key, true);
    if (item < 0) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    snprintf(s_items[item].space, sizeof s_items[item].space, "%s", s_handles[store].space);
    snprintf(s_items[item].key, sizeof s_items[item].key, "%s", key);
    memcpy(s_items[item].bytes, value, length);
    s_items[item].length = length;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t store, const char *key, void *out, size_t *length)
{
    int item = find(store, key, false);
    if (item < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (s_items[item].length > *length) {
        return ESP_ERR_INVALID_SIZE;
    }
    *length = s_items[item].length;
    memcpy(out, s_items[item].bytes, *length);
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t store, const char *key, uint8_t *out)
{
    size_t length = 1;
    return nvs_get_blob(store, key, out, &length);
}

esp_err_t nvs_set_blob(nvs_handle_t store, const char *key, const void *value, size_t length) { return put(store, key, value, length); }
esp_err_t nvs_set_u8(nvs_handle_t store, const char *key, uint8_t value) { return put(store, key, &value, 1); }

/* Item by item, as NVS does it: the power may go between two. */
esp_err_t nvs_erase_all(nvs_handle_t store)
{
    for (int item = 0; item < ITEMS; item++) {
        if (!strcmp(s_items[item].space, s_handles[store].space)) {
            change(store);
            memset(&s_items[item], 0, sizeof s_items[item]);
        }
    }
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t store) { (void) store; return ESP_OK; }
void nvs_close(nvs_handle_t store) { s_handles[store].open = false; }

esp_err_t board_io_qspi_io_open(const board_io_qspi_io_t *config, esp_lcd_panel_io_handle_t *out)
{
    say_wait();
    printf("id read at %d Hz\n", config->pclk_hz);
    *out = (esp_lcd_panel_io_handle_t) 1;
    return s_id_answers ? ESP_OK : ESP_FAIL;
}

static void on_read(int command, uint8_t *data, size_t length)
{
    printf("rx %08X %zu\n", (unsigned) command, length);
    memcpy(data, s_id, length);
}

static void on_tx(int command, const uint8_t *data, size_t length)
{
    char line[512];
    wire_line(line, sizeof line, command, data, length);
}

static void on_gpio(int pin, int level)
{
    say_wait();
    printf("gpio %d=%d\n", pin, level);
}

static void open_panel(char *words)
{
    char *name = strtok(words, " "), *id = strtok(NULL, " ");
    unsigned value = (unsigned) strtoul(id, NULL, 16);
    s_id_answers = id[0] != '-';
    for (int byte = 0; byte < 4; byte++) {
        s_id[byte] = (uint8_t) (value >> (24 - 8 * byte));
    }
    const board_io_panel_driver_t *driver = board_io_init_driver(name);
    if (!driver) {
        printf("no table\n");
        return;
    }
    board_io_qspi_io_t io = {.pclk_hz = 40000000};
    board_io_init_identify(name, &io, 5);
    esp_lcd_panel_handle_t panel;
    board_io_panel_args_t args = {.io = (esp_lcd_panel_io_handle_t) 1, .reset_gpio = 5, .quad = true};
    if (driver->create(&args, &panel) != ESP_OK) {
        printf("not driven\n");
        return;
    }
    panel->reset(panel);
    esp_err_t error = panel->init(panel);
    say_wait();
    uint16_t pixels[4] = {0};
    panel->draw_bitmap(panel, 2, 4, 4, 6, pixels);
    panel->del(panel);
    printf("%s, windows %s\n", error ? "init failed" : "up", board_io_init_even_windows() ? "even" : "any");
}

static void run(const char *verb, char *words)
{
    if (!strcmp(verb, "say")) {
        esp_err_t error = board_io_init_line(words);
        printf(error ? "error %x\n" : "ok\n", (unsigned) error);
    } else if (!strcmp(verb, "open")) {
        open_panel(words);
    } else if (!strcmp(verb, "clock")) {
        char *name = strtok(words, " ");
        printf("%d\n", board_io_init_clock_hz(name, atoi(strtok(NULL, " "))));
    } else if (!strcmp(verb, "room")) {
        s_room = atoi(words);
    } else if (!strcmp(verb, "cut")) {
        s_writes_left = atoi(words);
    } else if (!strcmp(verb, "later")) {
        epd_stub_advance((unsigned) atoi(words));
        s_last_ms = epd_stub_now_ms;
    } else if (!strcmp(verb, "items")) {
        printf("%d items\n", items());
    } else {
        exit(2);
    }
}

int main(void)
{
    epd_stub_on_tx = on_tx;
    epd_stub_on_color = on_color;
    epd_stub_on_gpio = on_gpio;
    epd_stub_on_read = on_read;
    static char line[2048];
    static bool off;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = '\0';
        char *words = strchr(line, ' ');
        words = words ? (*words = '\0', words + 1) : line + strlen(line);
        if (!strcmp(line, "start")) {
            off = false;
            s_writes_left = -1;
            memset(s_handles, 0, sizeof s_handles);
            s_reason = (esp_reset_reason_t) atoi(words);
            board_io_init_load();
        } else if (!off && setjmp(s_power)) {
            off = true;
            printf("power gone\n");
        } else if (!off) {
            run(line, words);
        }
    }
    return 0;
}
