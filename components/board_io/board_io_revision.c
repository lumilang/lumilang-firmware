/* @req HW-90. Boards whose panel changed between production runs under one name, told apart on the touch bus.
 * Portable C: the host test reads these tables. */
#include <stddef.h>
#include <string.h>

#include "board_io.h"
#include "board_io_id.h"

/* M5Stack Tab5, from Espressif's esp-bsp m5stack_tab5 at f259a6a: bsp_display.c bsp_get_board_version() probes 0x55
 * and reads its firmware byte (3 ST7123, 1 ST7121), else a GT911 at its backup address 0x14 (lines 140-193); timing
 * and clocks from the dpi configs (242-304) and the ST7121's 965 Mbps lane (45, 415-417); the GT911 board's INT,
 * GPIO 23, held low because a pull-up on it blocks the GT911 (497-516). Touch powers up in 500 ms (154). */
static const board_io_revision_t TAB5[] = {
    {"ST7123 with its touch", 0x55, 0x0000, 3, "ST7123", "ST7123", 0x55, -1, 1000, 70000000, 2, 40, 40, 2, 8, 220},
    {"ST7121 with ST7123 touch", 0x55, 0x0000, 1, "ST7121", "ST7123", 0x55, -1, 965, 70000000, 2, 40, 40, 20, 24, 200},
    {"ILI9881C with GT911", 0x14, -1, -1, "ILI9881C", "GT911", 0x14, 23, 1000, 60000000, 40, 140, 40, 4, 20, 20},
};

static const board_io_revisions_t REVISIONS[] = {
    {"m5stack-tab5", 500, TAB5, (int) (sizeof TAB5 / sizeof TAB5[0])},
};

const board_io_revisions_t *board_io_revisions(const char *board)
{
    for (size_t entry = 0; board && entry < sizeof REVISIONS / sizeof REVISIONS[0]; entry++) {
        if (board_io_id_equal(REVISIONS[entry].board, board)) {
            return &REVISIONS[entry];
        }
    }
    return NULL;
}

const board_io_revision_t *board_io_revision_pick(const board_io_revisions_t *table, const board_io_revision_bus_t *bus)
{
    for (int index = 0; table && index < table->count; index++) {
        const board_io_revision_t *revision = &table->revisions[index];
        uint8_t value = 0;
        if (!bus->answers(bus->context, revision->probe_address)) {
            continue;
        }
        if (revision->probe_register < 0 || (bus->read(bus->context, revision->probe_address,
                                                       (uint16_t) revision->probe_register, &value)
                                             && value == revision->probe_value)) {
            return revision;
        }
    }
    return NULL;
}
