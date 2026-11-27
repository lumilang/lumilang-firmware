/* @req PLG-126 - see plug_bundle.h. */
#include "plug_bundle.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char SCRIPT_KEY[] = ",\"script\":\"";

/* The index of the one entry with `role`; -1 with the reason in `why` when there is none or more than one. */
static int only_entry(const lumibundle_t *bundle, uint8_t role, const char *what, char *why, size_t why_size)
{
    int found = -1;
    lumibundle_entry_t entry;
    for (int index = 0; lumibundle_entry(bundle, index, &entry); index++) {
        if (entry.role != role) continue;
        if (found >= 0) {
            snprintf(why, why_size, "the bundle holds two %s entries", what);
            return -1;
        }
        found = index;
    }
    if (found < 0) snprintf(why, why_size, "the bundle holds no %s entry", what);
    return found;
}

/* `text` as the inside of a JSON string, as Python's json.dumps(ensure_ascii=False) writes it; returns its length,
 * and writes it when `out` is not NULL. */
static size_t escape(char *out, const uint8_t *text, size_t length)
{
    static const char HEX[] = "0123456789abcdef";
    size_t written = 0;
    for (size_t at = 0; at < length; at++) {
        uint8_t byte = text[at];
        const char *short_form = byte == '"' ? "\\\"" : byte == '\\' ? "\\\\" : byte == '\n' ? "\\n"
                               : byte == '\r' ? "\\r" : byte == '\t' ? "\\t" : byte == '\b' ? "\\b"
                               : byte == '\f' ? "\\f" : NULL;
        char wide[6] = { '\\', 'u', '0', '0', HEX[byte >> 4], HEX[byte & 15] };
        const char *form = short_form ? short_form : byte < 0x20 ? wide : NULL;
        size_t form_length = short_form ? 2 : form ? 6 : 1;
        if (out) {
            if (form) memcpy(out + written, form, form_length);
            else out[written] = (char) byte;
        }
        written += form_length;
    }
    return written;
}

static bool blank(char character)
{
    return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}

/* Where the document's closing brace is, and whether a member precedes it; false for text that is not an object. */
static bool object_end(const char *text, size_t length, size_t *brace, bool *members)
{
    size_t first = 0, last = length;
    while (first < length && blank(text[first])) first++;
    while (last > first && blank(text[last - 1])) last--;
    if (last - first < 2 || text[first] != '{' || text[last - 1] != '}') return false;
    size_t inner = last - 1;
    while (inner > first + 1 && blank(text[inner - 1])) inner--;
    *brace = last - 1;
    *members = inner > first + 1;
    return true;
}

/* The script entry decoded into a fresh block from `allocate`, or read in place when stored raw; NULL with the reason. */
static const uint8_t *script_bytes(const lumibundle_t *bundle, int index, void *(*allocate)(size_t), uint8_t **owned,
                                  char *why, size_t why_size)
{
    lumibundle_entry_t entry;
    lumibundle_entry(bundle, index, &entry);
    *owned = NULL;
    if (entry.codec == LUMIBUNDLE_CODEC_NONE) return entry.stored;
    *owned = allocate(entry.raw_len ? entry.raw_len : 1);
    if (*owned == NULL) {
        snprintf(why, why_size, "no %u bytes free to unpack the script", (unsigned) entry.raw_len);
        return NULL;
    }
    lumibundle_err_t result = lumibundle_read(bundle, index, *owned, entry.raw_len, NULL);
    if (result != LUMIBUNDLE_OK) {
        snprintf(why, why_size, "the script entry is refused: %s", lumibundle_err_name(result));
        free(*owned);
        *owned = NULL;
    }
    return *owned;
}

char *plug_bundle_join(const uint8_t *bytes, size_t length, const lumibundle_ops_t *operations, void *(*allocate)(size_t),
                       size_t *joined, char *why, size_t why_size)
{
    const lumibundle_limits_t limits = { .max_raw = PLUG_BUNDLE_JOINED_MAX };
    lumibundle_t bundle;
    lumibundle_err_t result = operations != NULL ? lumibundle_open(&bundle, bytes, length, operations, &limits) : LUMIBUNDLE_ERR_ARG;
    if (result != LUMIBUNDLE_OK) {
        snprintf(why, why_size, "the bundle is refused: %s", lumibundle_err_name(result));
        return NULL;
    }
    int document = only_entry(&bundle, LUMIBUNDLE_ROLE_DOCUMENT, "document", why, why_size);
    int script = document < 0 ? -1 : only_entry(&bundle, LUMIBUNDLE_ROLE_SCRIPT, "script", why, why_size);
    if (script < 0) return NULL;
    lumibundle_entry_t document_entry, script_entry;
    lumibundle_entry(&bundle, document, &document_entry);
    lumibundle_entry(&bundle, script, &script_entry);
    uint8_t *script_owned = NULL;
    const uint8_t *script_text = script_bytes(&bundle, script, allocate, &script_owned, why, why_size);
    if (script_text == NULL) return NULL;
    size_t escaped = escape(NULL, script_text, script_entry.raw_len);
    size_t room = (size_t) document_entry.raw_len + sizeof SCRIPT_KEY - 1 + escaped + 3;   /* the quote, brace and NUL */
    char *out = room <= PLUG_BUNDLE_JOINED_MAX ? allocate(room) : NULL;
    if (out == NULL) {
        snprintf(why, why_size, room <= PLUG_BUNDLE_JOINED_MAX ? "no %u bytes free to unpack the app"
                                                               : "the app joins to %u bytes, over the bound", (unsigned) room);
        free(script_owned);
        return NULL;
    }
    size_t brace = 0;
    bool members = false;
    result = lumibundle_read(&bundle, document, out, room, NULL);
    if (result != LUMIBUNDLE_OK || !object_end(out, document_entry.raw_len, &brace, &members)) {
        if (result != LUMIBUNDLE_OK) snprintf(why, why_size, "the document entry is refused: %s", lumibundle_err_name(result));
        else snprintf(why, why_size, "the document entry is not a JSON object");
        free(script_owned);
        free(out);
        return NULL;
    }
    size_t at = brace;
    const char *key = members ? SCRIPT_KEY : SCRIPT_KEY + 1;
    memcpy(out + at, key, strlen(key));
    at += strlen(key);
    at += escape(out + at, script_text, script_entry.raw_len);
    memcpy(out + at, "\"}", 3);
    free(script_owned);
    *joined = at + 2;
    return out;
}
