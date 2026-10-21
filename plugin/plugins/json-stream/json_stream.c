/* @req PLG-59
 *
 * json-stream on MaJerle/lwjson's stream parser (display-fleet#922, replacing
 * the jsonsl.c:441 out-of-bounds read). lwjson is compiled into this one TU
 * with this file's own limits and its symbols renamed, so lumilang's copy
 * (luminode.c) and this one coexist. lwjson has no pointer matcher, so this file
 * matches its per-level stack against the query paths and reassembles a
 * chunk-split value into the caller's scratch. Hazard: lwjson refuses a bare
 * root scalar; no consumer queries one, and json_stream_end() still reports
 * such a body as not-a-whole-document.
 */
#include "json_stream.h"

#include <stdlib.h>
#include <string.h>

/* This file's private copy of lwjson's stream parser: its own limits, and its
 * public entry points renamed so luminode.c's copy and this one can both live in
 * one firmware image. Must precede the lwjson include. */
#define LWJSON_IGNORE_USER_OPTS
#define LWJSON_CFG_STREAM_STACK_SIZE        (JSON_STREAM_MAX_LEVELS + 2)
#define LWJSON_CFG_STREAM_KEY_MAX_LEN       (JSON_STREAM_KEY_MAX - 1)
#define LWJSON_CFG_STREAM_STRING_MAX_LEN    256
#define LWJSON_CFG_STREAM_PRIMITIVE_MAX_LEN 64

#define lwjson_stream_init          js_lwjson_stream_init
#define lwjson_stream_set_user_data js_lwjson_stream_set_user_data
#define lwjson_stream_get_user_data js_lwjson_stream_get_user_data
#define lwjson_stream_reset         js_lwjson_stream_reset
#define lwjson_stream_parse         js_lwjson_stream_parse

#include "../lwjson/lwjson_stream.c"

/* One parsed query path: each segment is either a literal object key or the
 * `^` array wildcard. Bounded by the same ceilings json_stream.h states. */
typedef struct {
    struct {
        bool   wildcard;
        char   name[JSON_STREAM_KEY_MAX];
        size_t nlen;
    } seg[JSON_STREAM_MAX_LEVELS];
    size_t n;
} jpath_t;

struct json_stream {
    lwjson_stream_parser_t p;

    jpath_t paths[JSON_STREAM_MAX_PATHS];
    size_t  n_paths;

    json_stream_value_fn on_value;
    void                 *value_ctx;

    char   *scratch;
    size_t  scratch_cap;

    /* The one in-flight string value (lwjson delivers a long one in several
     * chunks, each its own event, the last flagged is_last). */
    bool    str_open;
    int     str_idx;     /* matched path index, or -1 while discarding */
    size_t  str_len;
    bool    str_trunc;

    bool    started;
    bool    done;
    bool    error;
};

/* Parse one query path ("/a/b/^/c") into jpath_t. Returns false if it does not
 * start with '/', has an empty or over-long segment, or is deeper than the
 * level ceiling - json_stream_open() refuses the whole query then. */
static bool parse_path(const char *s, jpath_t *out)
{
    out->n = 0;
    if (!s || s[0] != '/') {
        return false;
    }
    s++;
    while (1) {
        if (out->n >= JSON_STREAM_MAX_LEVELS) {
            return false;
        }
        const char *slash = strchr(s, '/');
        size_t len = slash ? (size_t) (slash - s) : strlen(s);
        if (len == 0 || len >= JSON_STREAM_KEY_MAX) {
            return false;
        }
        if (len == 1 && s[0] == '^') {
            out->seg[out->n].wildcard = true;
            out->seg[out->n].nlen = 0;
        } else {
            out->seg[out->n].wildcard = false;
            memcpy(out->seg[out->n].name, s, len);
            out->seg[out->n].nlen = len;
        }
        out->n++;
        if (!slash) {
            break;
        }
        s = slash + 1;
    }
    return true;
}

/* Build the current path from lwjson's stack (KEY -> its name, ARRAY -> a
 * wildcard, OBJECT -> nothing of its own) and return the index of the query
 * it matches, or -1. The value whose event is firing is the deepest segment:
 * its own KEY (object member) or ARRAY (array element) is already on top. */
static int match_current(json_stream_t *js)
{
    const lwjson_stream_parser_t *p = &js->p;
    for (size_t pi = 0; pi < js->n_paths; pi++) {
        const jpath_t *q = &js->paths[pi];
        size_t pj = 0;
        bool ok = true;
        for (size_t k = 0; k < p->stack_pos; k++) {
            lwjson_stream_type_t t = p->stack[k].type;
            if (t == LWJSON_STREAM_TYPE_OBJECT) {
                continue;
            }
            if (pj >= q->n) {
                ok = false;
                break;
            }
            if (t == LWJSON_STREAM_TYPE_ARRAY) {
                if (!q->seg[pj].wildcard) {
                    ok = false;
                    break;
                }
            } else if (t == LWJSON_STREAM_TYPE_KEY) {
                const char *name = p->stack[k].meta.name;
                if (q->seg[pj].wildcard || strlen(name) != q->seg[pj].nlen
                    || memcmp(name, q->seg[pj].name, q->seg[pj].nlen) != 0) {
                    ok = false;
                    break;
                }
            } else {
                ok = false;
                break;
            }
            pj++;
        }
        if (ok && pj == q->n) {
            return (int) pi;
        }
    }
    return -1;
}

/* Copy one value chunk into scratch, bounded, flagging truncation. */
static void capture(json_stream_t *js, const char *src, size_t n, bool *trunc,
                    size_t *len)
{
    size_t room = js->scratch_cap - *len;
    if (n > room) {
        n = room;
        *trunc = true;
    }
    memcpy(js->scratch + *len, src, n);
    *len += n;
}

/* A string value arrives as one or more chunks, the last flagged is_last.
 * Decide the match on the first chunk; the stack does not move across the rest. */
static void on_string_chunk(json_stream_t *js, const lwjson_stream_parser_t *p)
{
    if (!js->str_open) {
        js->str_open = true;
        js->str_idx = match_current(js);
        js->str_len = 0;
        js->str_trunc = false;
    }
    if (js->str_idx >= 0) {
        capture(js, p->data.str.buff, p->data.str.buff_pos, &js->str_trunc,
                &js->str_len);
    }
    if (p->data.str.is_last) {
        if (js->str_idx >= 0 && js->on_value) {
            js->on_value(js->value_ctx, (size_t) js->str_idx, js->scratch,
                         js->str_len, js->str_trunc);
        }
        js->str_open = false;
    }
}

/* A primitive (true/false/null/number) arrives whole, its text in prim.buff. */
static void on_primitive(json_stream_t *js, const lwjson_stream_parser_t *p)
{
    int idx = match_current(js);
    if (idx < 0 || !js->on_value) {
        return;
    }
    size_t len = 0;
    bool trunc = false;
    capture(js, p->data.prim.buff, p->data.prim.buff_pos, &trunc, &len);
    js->on_value(js->value_ctx, (size_t) idx, js->scratch, len, trunc);
}

static void on_event(lwjson_stream_parser_t *p, lwjson_stream_type_t type)
{
    json_stream_t *js = lwjson_stream_get_user_data(p);
    if (js->error) {
        return;
    }
    if (type == LWJSON_STREAM_TYPE_OBJECT || type == LWJSON_STREAM_TYPE_ARRAY) {
        js->started = true;
    } else if (type == LWJSON_STREAM_TYPE_STRING) {
        on_string_chunk(js, p);
    } else if (type == LWJSON_STREAM_TYPE_TRUE || type == LWJSON_STREAM_TYPE_FALSE
               || type == LWJSON_STREAM_TYPE_NULL || type == LWJSON_STREAM_TYPE_NUMBER) {
        on_primitive(js, p);
    }
    /* KEY / OBJECT_END / ARRAY_END need nothing: the key is now on the stack. */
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
    for (size_t i = 0; i < n_paths; i++) {
        if (!parse_path(paths[i], &js->paths[i])) {
            free(js);
            return NULL;
        }
    }
    js->n_paths = n_paths;
    js->on_value = on_value;
    js->value_ctx = ctx;
    js->scratch = value_scratch;
    js->scratch_cap = value_scratch_cap;
    js->str_idx = -1;
    lwjson_stream_init(&js->p, on_event);
    lwjson_stream_set_user_data(&js->p, js);
    return js;
}

bool json_stream_feed(json_stream_t *js, const void *data, size_t len)
{
    if (!js || js->error) {
        return false;
    }
    const char *b = data;
    for (size_t i = 0; i < len; i++) {
        lwjsonr_t r = lwjson_stream_parse(&js->p, b[i]);
        if (r == lwjsonSTREAMINPROG || r == lwjsonSTREAMWAITFIRSTCHAR) {
            if (r == lwjsonSTREAMINPROG) {
                js->done = false;   /* content after a completed document */
            }
            continue;
        }
        if (r == lwjsonSTREAMDONE) {
            js->started = true;
            js->done = true;
            continue;
        }
        js->error = true;
        return false;
    }
    return true;
}

bool json_stream_end(json_stream_t *js)
{
    if (!js) {
        return false;
    }
    if (!js->error && (!js->started || !js->done)) {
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
    free(js);
}
