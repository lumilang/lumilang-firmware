/* @req HW-288. A panel's start-up commands carried by the setup, for a controller this image has no init for: the binary record,
 * its limits and the line by line way it arrives. Portable C; the record is outside input. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io.h"

/* The record, little-endian: "LIT1", u16 its whole length, u8 flags, u8 name length, the controller name, u8 id register (0: none is
 * read), u8 id length, u8 tables, u8 the fastest bus clock in MHz
 * (0: the image's); each table: its id (id length bytes), u16 body length, the body of steps (u8 command, u8 data
 * length, u8 pause in ms, the data); u32 CRC-32 (IEEE) of everything before it. */
#define BOARD_IO_INIT_RECORD_MAX    4096
#define BOARD_IO_INIT_TABLE_MAX     2048   /* one table's body, bytes */
#define BOARD_IO_INIT_STEPS_MAX     512    /* one table's commands */
#define BOARD_IO_INIT_DATA_MAX      64     /* one command's data bytes */
#define BOARD_IO_INIT_PAUSES_MS_MAX 2000   /* one table's pauses, summed; one pause is a byte, at most 255 */
#define BOARD_IO_INIT_TABLES_MAX    4
#define BOARD_IO_INIT_ID_MAX        4
#define BOARD_IO_INIT_NAME_MAX      23
#define BOARD_IO_INIT_EVEN_WINDOWS  0x01   /* flags: the controller takes a window from an even pixel to an odd one only */
#define BOARD_IO_INIT_RESET_HIGH    0x02   /* flags: the board holds the panel in reset while the pin is high */

typedef struct {
    uint8_t        id[BOARD_IO_INIT_ID_MAX];
    const uint8_t *body;
    uint16_t       length, steps;
} board_io_init_table_t;

typedef struct {
    char                  controller[BOARD_IO_INIT_NAME_MAX + 1];
    uint8_t               flags, id_register, id_length, tables, clock_mhz;
    board_io_init_table_t table[BOARD_IO_INIT_TABLES_MAX];
} board_io_init_record_t;

/* NULL and `record` filled (it points into `bytes`), or why the record is refused; refused whole, `record` cleared. */
const char *board_io_init_record_parse(const uint8_t *bytes, size_t length, board_io_init_record_t *record);
/* The table for the id the controller answered: the only one of a record that reads none (`id` unused), else the one whose id
 * matches; -1 for none, and for `id` NULL where one is needed. */
int board_io_init_record_pick(const board_io_init_record_t *record, const uint8_t *id);
/* `table`'s steps as commands into `out`, which holds at least `table->steps`; their data points into the record. */
void board_io_init_record_commands(const board_io_init_table_t *table, board_io_lcd_command_t *out);

/* A record arriving over a console, in lines: "<offset> <total> <hex>", in order, offset 0 starting over; "clear". */
typedef struct {
    uint8_t *bytes;        /* malloc'd at offset 0; the caller's to keep or free after COMPLETE */
    uint16_t total, got;
} board_io_init_feed_t;

typedef enum { BOARD_IO_INIT_REFUSED, BOARD_IO_INIT_MORE, BOARD_IO_INIT_COMPLETE, BOARD_IO_INIT_CLEARED } board_io_init_fed_t;

/* COMPLETE only for a record board_io_init_record_parse() takes. REFUSED drops what had arrived and sets `*why`. */
board_io_init_fed_t board_io_init_feed(board_io_init_feed_t *feed, const char *args, const char **why);
