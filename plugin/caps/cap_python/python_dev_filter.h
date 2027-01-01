/* A jq filter over a JSON document that arrives in pieces (python_dev_filter.c): lumilang.json.stream(filter) and an
 * answer's each(filter). MicroPython-facing. @req PLG-193 */
#pragma once

#include "py/obj.h"

typedef struct python_filter python_filter_t;

/* `text`, a str, read as a filter; ValueError naming the part that is not supported, OSError past the streams a session holds. */
python_filter_t *python_filter_new(mp_obj_t text);
/* The next result these bytes complete, *used of them read; MP_OBJ_NULL once all are. An exception closes the filter. */
mp_obj_t python_filter_feed(python_filter_t *filter, const char *data, size_t length, size_t *used);
/* The document ended: its last result, MP_OBJ_NULL for none; ValueError when it was cut. The filter is closed. */
mp_obj_t python_filter_end(python_filter_t *filter);
void python_filter_close(python_filter_t *filter);
/* xml.stream(['/items/^/id'], scratch=1024), and json.stream() so, the call before filters: (index, value, truncated) of each scalar (python_dev_stream.c). */
mp_obj_t python_paths_open(bool xml, size_t count, const mp_obj_t *positional, mp_map_t *keywords);
