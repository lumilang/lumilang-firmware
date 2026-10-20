/* @req HW-158. How a board id finds its rows: the one comparison the revision table, the init overrides and the ST7701
 * sequences share. Header only, so the test builds that link one of them alone keep linking. Portable C. */
#pragma once

#include <ctype.h>
#include <stdbool.h>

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
