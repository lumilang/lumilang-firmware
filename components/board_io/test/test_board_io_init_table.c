/* @req HW-288. The start-up record on the host: each stdin line is an `lcdinit` line's words, fed as the console feeds them; a complete
 * record is printed and each of its tables goes out through dcs_panel.c on a fake QSPI io, clock and GPIO. Nothing here ran on a display. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_init_table.h"
#include "dcs_panel.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"

static unsigned s_last_ms;

static void say_wait(void)
{
    if (epd_stub_now_ms != s_last_ms) {
        printf("wait %u\n", epd_stub_now_ms - s_last_ms);
        s_last_ms = epd_stub_now_ms;
    }
}

static void on_tx(int command, const uint8_t *data, size_t length)
{
    say_wait();
    printf("tx %08X", (unsigned) command);
    for (size_t index = 0; data && index < length; index++) {
        printf(" %02X", data[index]);
    }
    printf("\n");
}

static void on_color(int command, const void *color, size_t length)
{
    (void) color;
    say_wait();
    printf("color %08X bytes=%zu\n", (unsigned) command, length);
}

static void send_table(const board_io_init_table_t *table)
{
    board_io_lcd_command_t *commands = malloc(table->steps * sizeof *commands);
    board_io_init_record_commands(table, commands);
    dcs_panel_config_t config = {.dialect = DCS_DIALECT_MIPI, .reset_gpio = -1, .quad = true, .init = commands, .init_count = table->steps};
    esp_lcd_panel_handle_t panel;
    if (dcs_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) != ESP_OK) {
        printf("no panel\n");
        return;
    }
    panel->init(panel);
    say_wait();
    uint16_t pixels[4] = {0};
    panel->draw_bitmap(panel, 2, 4, 4, 6, pixels);
    panel->del(panel);
    free(commands);
}

int main(void)
{
    epd_stub_on_tx = on_tx;
    epd_stub_on_color = on_color;
    board_io_init_feed_t feed = {0};
    static char line[9000];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = '\0';
        const char *why;
        board_io_init_fed_t fed = board_io_init_feed(&feed, line, &why);
        if (fed == BOARD_IO_INIT_REFUSED) {
            printf("refused: %s\n", why);
        } else if (fed == BOARD_IO_INIT_CLEARED) {
            printf("cleared\n");
        }
        if (fed != BOARD_IO_INIT_COMPLETE) {
            continue;
        }
        board_io_init_record_t record;
        board_io_init_record_parse(feed.bytes, feed.total, &record);
        printf("record %s flags=%u register=%u tables=%u\n", record.controller, record.flags, record.id_register, record.tables);
        for (int index = 0; index < record.tables; index++) {
            const uint8_t *id = record.table[index].id;
            printf("table %d picked=%d without_id=%d\n", index, board_io_init_record_pick(&record, record.id_register ? id : NULL),
                   board_io_init_record_pick(&record, NULL));
            send_table(&record.table[index]);
        }
        const uint8_t unknown[4] = {0xDE, 0xAD, 0xBE, 0xEF};
        printf("unknown_id=%d\n", board_io_init_record_pick(&record, unknown));
        free(feed.bytes);
        feed = (board_io_init_feed_t) {0};
    }
    free(feed.bytes);
    return 0;
}
