/* @req HW-157. The words and sentences of the reject codes; one table, so no caller composes a reason of its own. */
#include "board_io_verdict.h"

static const struct {
    const char *word, *text;
} REASONS[BOARD_IO_REJECT_COUNT] = {
    {"ok", "the line is accepted"},
    {"value", "a value is outside what its key takes, or the line is too long or not plain ASCII"},
    {"unknown", "the key is not in the setup line"},
    {"forbidden", "the key names a credential, which a setup line never carries"},
    {"repeated", "the key appears twice"},
    {"required", "a key the line cannot do without is missing"},
    {"pin_reserved", "the GPIO is reserved on this chip for flash, PSRAM, the console or USB"},
    {"pin_absent", "this chip has no such GPIO"},
    {"bus_on_chip", "this chip, or this image, opens no display bus of that kind"},
    {"no_driver", "no driver of its own drives this controller on this bus"},
};

const char *board_io_reject_word(board_io_reject_t code)
{
    return REASONS[(unsigned) code < BOARD_IO_REJECT_COUNT ? code : BOARD_IO_REJECT_SYNTAX].word;
}

const char *board_io_reject_text(board_io_reject_t code)
{
    return REASONS[(unsigned) code < BOARD_IO_REJECT_COUNT ? code : BOARD_IO_REJECT_SYNTAX].text;
}
