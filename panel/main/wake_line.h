#pragma once
/* The setup line's wake= (and NVS `wake`): up to eight id.class.pin.level.pull.modes.action tokens in 96 bytes. The letters are
 * tools/boardgen.py WAKE_LETTERS; pure logic, no IDF (@req HW-173 @req PWR-9). */
#include <stdbool.h>

#include "wake_source.h"

#define WAKE_LINE_MAX 96          /* bytes of text, without the terminator */
#define WAKE_LINE_NAME 9          /* an id of 1-8 characters and its terminator */

/* Whole or nothing: the number of sources (0 for an empty text), or -1 for any token that is not whole, an id or a pin twice, or
 * more than WAKE_SOURCE_MAX. Each source's name points into names[its index]; the rest of the rows are not touched. */
int wake_line_parse(const char *text, char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME], wake_source_config_t sources[WAKE_SOURCE_MAX]);
