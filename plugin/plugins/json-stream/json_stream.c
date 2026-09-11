/* @req PLG-59
 *
 * See json_stream.h for the shape and the two real jsonsl bugs this file's
 * own tests found (fixed in third_party/jsonsl/jsonsl.c, not here).
 *
 * The design in one paragraph: jsonsl hands this file a PUSH when a key or
 * a queried value starts and a POP when it ends, with a pointer into
 * whatever chunk buffer is currently being fed - never into an earlier one,
 * because jsonsl itself keeps none of it. At most one such "leaf" token
 * (an object key, or a scalar value) is ever open at once, because neither
 * can have children - so one scratch span, open between a PUSH and the POP
 * that matches it, is enough regardless of how many paths are being
 * tracked or how deep the document nests. When a chunk ends with the span
 * still open, whatever of it this chunk held is appended and the span
 * stays open for the next one; when a chunk both opens and closes it, one
 * slice covers the whole thing. That is the entirety of the chunk-boundary
 * handling: no lookahead, no reassembly buffer sized to a guess, one flag
 * (`carried`) saying whether byte 0 of the new chunk continues something
 * or starts fresh.
 */
#include "json_stream.h"

#include <stdlib.h>
#include <string.h>

#include "jsonsl.h"

enum { ROLE_NONE = -2, ROLE_KEY = -1 };

struct json_stream {
    jsonsl_t     jsn;
    jsonsl_jpr_t jprs[JSON_STREAM_MAX_PATHS];
    size_t       n_paths;

    json_stream_value_fn on_value;
    void                 *value_ctx;

    /* One key per currently-open level, captured when an JSONSL_T_HKEY
     * closes so the *next* sibling push (the value that key belongs to)
     * can hand it to jsonsl_jpr_match_state(). Bounded and fixed: a real
     * field name is never near JSON_STREAM_KEY_MAX, and refusing a longer
     * one (silently not matching, since a query can never have named it in
     * full) is safer than growing this per document. */
    char   keybuf[JSON_STREAM_MAX_LEVELS][JSON_STREAM_KEY_MAX];
    size_t keylen[JSON_STREAM_MAX_LEVELS];

    /* An in-flight object key's own small, fixed capture area - separate
     * from `scratch` below on purpose. A key is bounded by
     * JSON_STREAM_KEY_MAX regardless of what the caller sized the *value*
     * scratch to: a caller asking for one small field ("/device/modelName",
     * scratch big enough for a model name and nothing else) must not have
     * an ordinary object key like "modelName" itself truncated by that same
     * small size before the value comparison ever runs - found by this
     * file's own truncation test, which used a scratch too small even for
     * "device" and, before this split existed, silently matched nothing at
     * all instead of the value it was actually testing. */
    char   key_scratch[JSON_STREAM_KEY_MAX];

    /* The one open span: either an object key (role == ROLE_KEY, captured
     * into key_scratch) or a matched value (role == index into
     * paths[]/jprs[], captured into the caller's scratch/scratch_cap).
     * `buf`/`cap` point at whichever of the two this span is using -
     * chosen once, in begin_span(), for the span's whole lifetime. */
    int    role;
    char   *buf;
    size_t cap;
    char   *scratch;
    size_t scratch_cap;
    size_t len;
    bool   open;
    bool   overflow;
    size_t start_off;   /* offset within the CURRENT chunk content starts at */
    bool   carried;     /* span was already open when this chunk began */

    /* This call's chunk, so PUSH/POP callbacks (which only get a pointer
     * into it) can turn that pointer back into an offset. */
    const char *chunk;
    size_t      chunk_len;

    bool started;   /* some value, of any kind, has been pushed */
    bool error;
};

static void append_bounded(json_stream_t *js, size_t from, size_t to)
{
    if (to > js->chunk_len) {
        to = js->chunk_len;
    }
    if (from > to) {
        return;
    }
    size_t n = to - from;
    size_t room = js->cap - js->len;
    if (n > room) {
        n = room;
        js->overflow = true;
    }
    memcpy(js->buf + js->len, js->chunk + from, n);
    js->len += n;
}

static void begin_span(json_stream_t *js, int role, size_t off, bool skip_quote)
{
    js->role = role;
    if (role == ROLE_KEY) {
        js->buf = js->key_scratch;
        js->cap = sizeof(js->key_scratch);
    } else {
        js->buf = js->scratch;
        js->cap = js->scratch_cap;
    }
    js->open = true;
    js->len = 0;
    js->overflow = false;
    js->start_off = off + (skip_quote ? 1 : 0);
    js->carried = false;
}

static void on_push(jsonsl_t jsn, jsonsl_action_t action,
                    struct jsonsl_state_st *state, const jsonsl_char_t *at)
{
    (void) action;
    json_stream_t *js = jsn->data;
    unsigned level = state->level;
    size_t off = (size_t) (at - js->chunk);

    if (level == 1) {
        js->started = true;      /* the document's own root push */
    }

    if (state->type == JSONSL_T_HKEY) {
        begin_span(js, ROLE_KEY, off, true);
        return;
    }

    /* NULL for the document's own root push (level 1: nothing is nested
     * inside anything yet, so jsonsl_last_state() has nothing to return) -
     * that call still has to happen, with key=NULL/nkey=0, because it is
     * what seeds the match table row every deeper level reads from
     * (jsonsl_jpr_match()'s own parent_level==0 special case ignores the
     * key entirely for exactly this call). Skipping it here was a real bug
     * this file's own test suite caught: every match came back NOMATCH,
     * because the very first level's row was never populated. */
    struct jsonsl_state_st *parent = jsonsl_last_state(jsn, state);
    if (parent && parent->type != JSONSL_T_OBJECT && parent->type != JSONSL_T_LIST) {
        return;
    }

    const char *key = NULL;
    size_t nkey = 0;
    if (parent && parent->type == JSONSL_T_OBJECT && level < JSON_STREAM_MAX_LEVELS) {
        key = js->keybuf[level];
        nkey = js->keylen[level];
    }
    /* For a list parent, jsonsl_jpr_match_state() recomputes nkey itself
     * from parent->nelem and ignores what is passed here - confirmed by
     * reading jsonsl.c's own body, not assumed. */
    jsonsl_jpr_match_t out;
    jsonsl_jpr_t hit = jsonsl_jpr_match_state(jsn, state, key, nkey, &out);
    if (!hit) {
        return;
    }
    if (state->type != JSONSL_T_STRING && state->type != JSONSL_T_SPECIAL) {
        /* A complete match on a container path (no consumer of this file
         * queries one) - nothing to span-capture. */
        return;
    }
    for (size_t i = 0; i < js->n_paths; i++) {
        if (js->jprs[i] == hit) {
            begin_span(js, (int) i, off, state->type == JSONSL_T_STRING);
            break;
        }
    }
}

static void on_pop(jsonsl_t jsn, jsonsl_action_t action,
                   struct jsonsl_state_st *state, const jsonsl_char_t *at)
{
    (void) action;
    json_stream_t *js = jsn->data;
    unsigned level = state->level;
    size_t off = (size_t) (at - js->chunk);

    if (!js->open) {
        return;
    }
    bool is_hkey = state->type == JSONSL_T_HKEY;
    bool is_val = state->type == JSONSL_T_STRING || state->type == JSONSL_T_SPECIAL;
    if (!is_hkey && !is_val) {
        return;
    }

    size_t from = js->carried ? 0 : js->start_off;
    append_bounded(js, from, off);
    js->open = false;

    if (js->role == ROLE_KEY) {
        if (level < JSON_STREAM_MAX_LEVELS) {
            size_t n = js->len < JSON_STREAM_KEY_MAX - 1
                          ? js->len : JSON_STREAM_KEY_MAX - 1;
            memcpy(js->keybuf[level], js->key_scratch, n);
            js->keylen[level] = n;
        }
    } else if (js->role >= 0 && js->on_value) {
        js->on_value(js->value_ctx, (size_t) js->role, js->scratch,
                     js->len, js->overflow);
    }
}

static int on_error(jsonsl_t jsn, jsonsl_error_t err,
                    struct jsonsl_state_st *state, jsonsl_char_t *at)
{
    (void) state;
    (void) at;
    json_stream_t *js = jsn->data;
    js->error = true;
    (void) err;
    return 0;   /* do not try to recover */
}

json_stream_t *json_stream_open(const char *const paths[], size_t n_paths,
                                char *value_scratch, size_t value_scratch_cap,
                                json_stream_value_fn on_value, void *ctx)
{
    if (n_paths > JSON_STREAM_MAX_PATHS || !value_scratch || value_scratch_cap == 0) {
        return NULL;
    }
    json_stream_t *js = calloc(1, sizeof(*js));
    if (!js) {
        return NULL;
    }
    js->jsn = jsonsl_new(JSON_STREAM_MAX_LEVELS);
    if (!js->jsn) {
        free(js);
        return NULL;
    }
    for (size_t i = 0; i < n_paths; i++) {
        jsonsl_error_t perr;
        js->jprs[i] = jsonsl_jpr_new(paths[i], &perr);
        if (!js->jprs[i]) {
            for (size_t k = 0; k < i; k++) {
                jsonsl_jpr_destroy(js->jprs[k]);
            }
            jsonsl_destroy(js->jsn);
            free(js);
            return NULL;
        }
    }
    js->n_paths = n_paths;
    jsonsl_jpr_match_state_init(js->jsn, js->jprs, n_paths);
    js->jsn->action_callback_PUSH = on_push;
    js->jsn->action_callback_POP = on_pop;
    js->jsn->error_callback = on_error;
    js->jsn->data = js;
    jsonsl_enable_all_callbacks(js->jsn);

    js->on_value = on_value;
    js->value_ctx = ctx;
    js->scratch = value_scratch;
    js->scratch_cap = value_scratch_cap;
    js->role = ROLE_NONE;
    return js;
}

bool json_stream_feed(json_stream_t *js, const void *data, size_t len)
{
    if (!js || js->error) {
        return false;
    }
    js->chunk = data;
    js->chunk_len = len;
    jsonsl_feed(js->jsn, (const jsonsl_char_t *) data, len);
    if (js->open) {
        size_t from = js->carried ? 0 : js->start_off;
        append_bounded(js, from, len);
        js->carried = true;
    }
    return !js->error;
}

bool json_stream_end(json_stream_t *js)
{
    if (!js) {
        return false;
    }
    /* A root-level scalar (`123`, `true`) carries no closing delimiter, so
     * jsonsl is still holding it open waiting for whatever comes next. One
     * synthetic space is what comes next - and popping the token is also
     * where jsonsl checks its spelling, so a body that stopped at `tru` or
     * `1e` fails here instead of passing as a finished scalar. Trailing
     * whitespace is legal after any document, so this is a no-op otherwise. */
    if (!js->error && js->jsn->level == 1
        && js->jsn->stack[1].type == JSONSL_T_SPECIAL) {
        json_stream_feed(js, " ", 1);
    }
    /* Something opened, and everything that opened has closed. */
    if (!js->started || js->jsn->level != 0) {
        js->error = true;
    }
    return !js->error;
}

bool json_stream_error(const json_stream_t *js)
{
    return js && js->error;
}

void json_stream_close(json_stream_t *js)
{
    if (!js) {
        return;
    }
    jsonsl_jpr_match_state_cleanup(js->jsn);
    for (size_t i = 0; i < js->n_paths; i++) {
        jsonsl_jpr_destroy(js->jprs[i]);
    }
    jsonsl_destroy(js->jsn);
    free(js);
}
