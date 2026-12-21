/* @req HW-158. How a board id finds its rows: the one comparison the revision table, the init overrides and the ST7701
 * sequences share. Header only, so the test builds that link one of them alone keep linking. Portable C. */
#pragma once

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>

/* Whether `id` names the board a table row is keyed by: letter case and "_" against "-" do not count, nothing else
 * is forgiven (a longer id is another board), and no copy is made, so an id of any length is safe. */
static inline bool board_io_id_equal(const char *table_id, const char *id)
{
    if (!table_id || !id) {
        return false;
    }
    for (; *table_id && *id; table_id++, id++) {
        char wanted = *table_id == '_' ? '-' : *table_id, given = *id == '_' ? '-' : *id;
        if (tolower((unsigned char) wanted) != tolower((unsigned char) given)) {
            return false;
        }
    }
    return !*table_id && !*id;
}

/* The row `id` names among `count` rows `stride` bytes apart, each starting with its board id (a const char *); NULL for none. */
static inline const void *board_io_id_row(const void *rows, size_t count, size_t stride, const char *id)
{
    for (size_t row = 0; id && row < count; row++) {
        const char *const *table_id = (const char *const *) (const void *) ((const char *) rows + row * stride);
        if (board_io_id_equal(*table_id, id)) {
            return table_id;
        }
    }
    return NULL;
}
