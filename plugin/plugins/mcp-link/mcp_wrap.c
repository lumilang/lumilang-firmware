/* @req SEC-29 */
#include "mcp_wrap.h"

#include <string.h>

#include "cap_mcp.h"

static const char BEFORE[] = "{\"type\":\"box\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[";
static const char AFTER[] =
    ",{\"type\":\"row\",\"id\":\"mcp_mark\",\"at\":[91,11],\"width\":\"7mm\",\"height\":\"7mm\",\"align\":\"center\",\"justify\":\"center\","
    "\"when\":{\"round\":{\"at\":[50,11]},\"wide\":{\"at\":[96,6]}},\"on\":{\"tap\":{\"emit\":\"" CAP_MCP_MARK "\"}},"
    "\"style\":{\"background-color\":\"surface-3\",\"border-color\":\"fg\",\"border-width\":1,\"border-radius\":\"3.5mm\",\"color\":\"fg\","
    "\"font\":\"caption\"},\"children\":[{\"type\":\"label\",\"text\":\"AI\"}]}]}";

/* Where the string that opens at `at` ends: past its closing quote, or the end. */
static size_t string_end(const char *json, size_t length, size_t at)
{
    for (at++; at < length && json[at] != '"'; at++) {
        at += json[at] == '\\';
    }
    return at < length ? at + 1 : length;
}

static size_t blank_end(const char *json, size_t length, size_t at)
{
    while (at < length && strchr(" \t\r\n", json[at]) && json[at]) {
        at++;
    }
    return at;
}

/* Past the value that opens at `at`, whose brackets are counted outside its strings. */
static size_t value_end(const char *json, size_t length, size_t at)
{
    size_t depth = 0;
    while (at < length) {
        char letter = json[at];
        if (letter == '"') {
            at = string_end(json, length, at);
        } else if (letter == '{' || letter == '[') {
            depth++;
            at++;
        } else if (letter == '}' || letter == ']') {
            if (!depth) {
                return at;
            }
            depth--;
            at++;
        } else if (letter == ',' && !depth) {
            return at;
        } else {
            at++;
        }
        if (!depth && (letter == '"' || letter == '}' || letter == ']')) {
            return at;
        }
    }
    return length;
}

/* One member of the document from its name at `at`: where its value begins and ends. False for a name with an escape, which could be a
 * second spelling of `root` or `script`, and for `script` itself: the renderer runs it, and showing a screen is no permission to. @req SEC-44 */
static bool member_read(const char *json, size_t length, size_t at, bool *is_root, size_t *value, size_t *end)
{
    size_t name_end = string_end(json, length, at), colon = blank_end(json, length, name_end);
    bool is_script = name_end - at == 8 && !memcmp(json + at, "\"script\"", 8);
    if (memchr(json + at, '\\', name_end - at) || is_script || colon == length || json[colon] != ':') {
        return false;
    }
    *is_root = name_end - at == 6 && !memcmp(json + at, "\"root\"", 6);
    *value = blank_end(json, length, colon + 1);
    *end = value_end(json, length, *value);
    return !*is_root || (*value < length && json[*value] == '{');
}

/* Where the document's one `root` begins and ends; false when it has none or two, or is no document. */
static bool root_find(const char *json, size_t length, size_t *root, size_t *root_end)
{
    size_t at = blank_end(json, length, 0);
    if (at == length || json[at] != '{') {
        return false;
    }
    at = blank_end(json, length, at + 1);
    *root = 0;
    while (at < length && json[at] == '"') {
        bool is_root;
        size_t value, end;
        if (!member_read(json, length, at, &is_root, &value, &end) || (is_root && *root)) {
            return false;
        }
        if (is_root) {
            *root = value;
            *root_end = end;
        }
        at = blank_end(json, length, end);
        if (at < length && json[at] == ',') {
            at = blank_end(json, length, at + 1);
        }
    }
    return *root && at < length && json[at] == '}' && blank_end(json, length, at + 1) == length;
}

bool mcp_wrap(const char *json, size_t length, bool (*sink)(void *context, const char *bytes, size_t count), void *context)
{
    size_t root, root_end;
    return root_find(json, length, &root, &root_end) && sink(context, json, root) && sink(context, BEFORE, sizeof BEFORE - 1) &&
           sink(context, json + root, root_end - root) && sink(context, AFTER, sizeof AFTER - 1) && sink(context, json + root_end, length - root_end);
}
