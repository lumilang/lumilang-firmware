/* @req PLG-198 */
#include "screen_over.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "builtin_doc.h"
#include "esp_log.h"
#include "lumilang.h"
#include "lumilang_dump.h"
#include "panel_gesture.h"

static const char *TAG = "screen_over";
#define AWAKE_SECONDS 30

bool screen_over(const char *name, const char *state_json)
{
    if (!state_json) {
        lumilang_layer_close(name);
        return true;
    }
    panel_screen_on(AWAKE_SECONDS);   /* a dark panel shows no question, and its first touch only wakes it */
    if (lumilang_layer_patch(name, state_json) == LUMILANG_OK) return true;
    lumilang_err_t result = builtin_layer(name, state_json);   /* first, or after the display went */
    if (result != LUMILANG_OK) ESP_LOGW(TAG, "%s did not load (%s)", name, lumilang_err_name(result));
    return result == LUMILANG_OK;
}

#if LUMILANG_TREE_DUMP
/* `key` and its text, left out when there is none. */
static size_t text_field(char *out, size_t room, const char *key, const char *text)
{
    if (!text || !text[0]) return 0;
    size_t used = (size_t) snprintf(out, room, ",\"%s\":\"", key);
    lumilang_json_escape(out + used, room - used - 1, text);
    used += strlen(out + used);
    out[used++] = '"';
    out[used] = '\0';
    return used;
}

bool screen_rows(plug_sink_fn sink, void *context)
{
    lumilang_dump_record_t row;
    int shut = INT_MAX;   /* the depth of a hidden row, which hides those under it */
    for (int index = 0; lumilang_dump_row(false, index, &row); index++) {
        if (row.depth > shut) continue;
        shut = row.hidden ? row.depth : INT_MAX;
        if (row.hidden) continue;
        char line[560];   /* the box, an id, a text of 96 bytes as it may be escaped, a verb */
        char text[97];
        snprintf(text, sizeof text, "%s", row.text ? row.text : "");
        size_t used = (size_t) snprintf(line, sizeof line, "{\"type\":\"%s\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d", row.type,
                                        (int) row.area.x1, (int) row.area.y1, (int) (row.area.x2 - row.area.x1 + 1),
                                        (int) (row.area.y2 - row.area.y1 + 1));
        used += text_field(line + used, 80, "id", row.id);
        used += text_field(line + used, 200, "text", text);
        used += text_field(line + used, 80, "tap", row.tap);
        memcpy(line + used, "}\n", 3);
        if (!sink(context, line, used + 2)) break;
    }
    return true;
}
#endif
