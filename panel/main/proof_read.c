/* @req HW-39
 * @req DEV-21
 * dn/setup/proof's {"url","digits","colours"} read with json-stream (PLG-59): one allocation sized to
 * three paths, a body nested past JSON_STREAM_MAX_LEVELS refused. */
#include "proof_read.h"

#include <stdbool.h>
#include <string.h>

#include "json_stream.h"

enum { FIELD_URL, FIELD_DIGITS, FIELD_COLOURS, FIELD_COUNT };

typedef struct {
    const json_stream_t *stream;
    char *out[FIELD_COUNT];
    size_t size[FIELD_COUNT];
    bool seen[FIELD_COUNT];
    const char *why[FIELD_COUNT];
} proof_fields_t;

/* The first of a repeated field counts and a \u0000 ends one, as with cJSON. */
static void on_field(void *context, size_t field, const char *data, size_t length, bool truncated)
{
    proof_fields_t *fields = context;
    if (fields->seen[field]) {
        return;
    }
    fields->seen[field] = true;
    size_t text = strnlen(data, length);
    if (!json_stream_value_is_string(fields->stream)) {
        fields->why[field] = "url, digits and colours are strings";
    } else if (text >= fields->size[field] || (text == length && truncated)) {
        fields->why[field] = "a field is too long";
    } else {
        memcpy(fields->out[field], data, text);
        fields->out[field][text] = '\0';
    }
}

const char *proof_read(const char *json, bfp_proof_t *proof)
{
    static const char *const paths[FIELD_COUNT] = {"/url", "/digits", "/colours"};
    *proof = (bfp_proof_t) {0};
    proof_fields_t fields = {.out = {proof->url, proof->digits, proof->colours},
                             .size = {sizeof proof->url, sizeof proof->digits, sizeof proof->colours}};
    char scratch[sizeof proof->url];
    json_stream_t *stream = json_stream_open(paths, FIELD_COUNT, scratch, sizeof scratch, on_field, &fields);
    if (!stream) {
        return "no memory";
    }
    fields.stream = stream;
    bool whole = json_stream_feed(stream, json, strlen(json)) && json_stream_end(stream);
    json_stream_close(stream);
    const char *why = json[strspn(json, " \t\r\n")] != '{' ? "not a JSON object"
                    : !whole ? "not JSON, or nested too deep"
                    : !fields.seen[FIELD_DIGITS] ? "digits are missing" : NULL;
    for (int field = 0; !why && field < FIELD_COUNT; field++) {
        why = fields.why[field];
    }
    return why ? why : bfp_proof_check(proof);
}
