/* @req HW-220. A board's SD card wiring, one row per board id or one line of `sd...=` keys; plain C. */
#pragma once

#include <stddef.h>

#define BOARD_IO_STORAGE_PINS 6   /* SDMMC clk, cmd, d0-d3; SPI sck, mosi, miso, cs */
#define BOARD_IO_STORAGE_REASON_MAX 48

typedef enum { BOARD_IO_STORAGE_NONE, BOARD_IO_STORAGE_SDMMC, BOARD_IO_STORAGE_SPI } board_io_storage_bus_t;

typedef struct {
    board_io_storage_bus_t bus;
    int width;                           /* SDMMC data lines, 1 or 4; 1 on SPI */
    int pins[BOARD_IO_STORAGE_PINS];     /* SDMMC clk, cmd, d0, d1, d2, d3; SPI sck, mosi, miso, cs; -1 unused, a SPI cs -1 held by `select` */
    int select_address, select_pin, select_level;   /* the expander output that selects the card; address 0 none */
    int supply_channel;                  /* the ESP32-P4 on-chip LDO channel that feeds the card's IO, 0 none */
} board_io_storage_wiring_t;

/* The board's row, or NULL: letter case and "_" against "-" do not count, a longer id is another board. */
const board_io_storage_wiring_t *board_io_storage_for_board(const char *board_id);

/* Keys: sdmmc=CLK,CMD,D0[,D1,D2,D3] | sdspi=SCK,MOSI,MISO,CS (CS -1 with sdcs=), sdcs=0xAA:PIN:LEVEL, sdldo=1-4; 0, or -1 with `reason`, refused whole. */
int board_io_storage_line_parse(const char *body, board_io_storage_wiring_t *wiring, char *reason, size_t reason_size);

/* The SDMMC slot for `wiring`: the slot whose fixed pins (`fixed[slot]`, clk, cmd, d0-d3; clk -1 for a slot routed through the
 * GPIO matrix) are the wiring's, else the highest routed slot; -1 when none fits. */
int board_io_storage_slot(const board_io_storage_wiring_t *wiring, const int (*fixed)[BOARD_IO_STORAGE_PINS], int slot_count);
