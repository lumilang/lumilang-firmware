/* A jq filter over JSON as it streams: `.a.b[].c`, then at most one `| {name, other: .path, list: [filter]}`; the results are jq's.
 * It is a tree. An EACH node is a path up to its last `[]`: it gives one result per element, to the script or, inside `[...]`,
 * to a list. A VALUE node is the names after that, with the object made of what they reach. Both follow json_stream's
 * tokens; only what the filter names is built, and only the element that is arriving is held. @req PLG-193 @req PLG-121 */
#include <string.h>

#include "py/gc.h"
#include "py/nlr.h"
#include "py/objlist.h"
#include "py/objstr.h"
#include "py/runtime.h"

#include "json_stream.h"
#include "python_dev.h"
#include "python_dev_filter.h"
#include "python_vm.h"
#include "python_json.h"
#include "python_lumilang_core.h"

#define DOCUMENTS_MAX 4u               /* documents a session reads at once */
#define NESTED_MAX 4u             /* lists of objects in lists of objects */
#define DEPTH_MAX 16u             /* the document's, as json.loads has it */
#define RESULT_MAX 16384u         /* one result: its text, and for each value and container in it what follows; r.json()'s bound */
#define VALUE_BYTES 16u
#define CONTAINER_BYTES 48u
#define PART_SHOWN 24u            /* of a refused filter, in the message */

typedef struct {
    json_path_step_t step;
    uint16_t past;                /* the filter's offset after it */
} filter_step_t;

typedef struct {
    bool each;                    /* EACH; its VALUE is the next node */
    bool object;                  /* a VALUE with `{...}`: its fields are the nodes from the next to `past` */
    uint16_t first, steps;        /* its path in filter->steps */
    uint16_t from, to;            /* its text in the filter, for messages */
    uint16_t past;                /* the node after its last descendant */
    mp_obj_t key;                 /* a field's name; MP_OBJ_NULL for no field */
    /* where the document is, for this node */
    bool active, done;            /* inside its base; a VALUE's path was reached */
    bool hit, seen;               /* the member that arrives is the next step; an EACH's next step has come in this object */
    uint8_t base, at;             /* containers open at its base, and steps matched below that */
    mp_obj_t value;               /* a VALUE's, or the list an EACH fills */
    mp_obj_t open;                /* the containers of a value taken whole, a list; MP_OBJ_NULL outside one */
} node_t;

struct python_filter {
    mp_obj_base_t base;
    int slot;                     /* index into s_open, -1 once closed */
    mp_obj_t source;
    const char *text;             /* the source's */
    size_t node_count, step_count, longest;   /* the longest name in the filter */
    node_t *nodes;
    filter_step_t *steps;
    vstr_t word;                  /* the name or string that arrives */
    bool in_word, wanted, started, ending;
    size_t depth, fed, held;      /* containers open, the wrapper included; bytes read; bytes of the result being built */
    size_t building;              /* the node that last took something, for a MemoryError */
    mp_obj_t name;                /* the member that arrives, where a value is taken whole */
    mp_obj_t result;              /* complete, not yet handed out; MP_OBJ_NULL */
};

static json_stream_t *s_open[DOCUMENTS_MAX];   /* outside the interpreter's heap: a finaliser, close() or the session's end frees one */

void python_filter_close(python_filter_t *filter)
{
    if (filter->slot < 0) return;
    json_stream_close(s_open[filter->slot]);
    s_open[filter->slot] = NULL;
    filter->slot = -1;
}

void python_dev_filter_release_all(void)
{
    for (size_t slot = 0; slot < DOCUMENTS_MAX; slot++) {
        json_stream_close(s_open[slot]);
        s_open[slot] = NULL;
    }
}

/* ------------------------------------------------------------------------------------- the filter's text -- */

static MP_NORETURN void refuse(const char *part)
{
    size_t length = strlen(part);
    bool cut = length > PART_SHOWN;
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: '%s%s' is not supported in a filter; this part of jq is: .a.\"odd key\"[].b, then | {name, other: .path, list: [.path[].name]}"),
                      mp_obj_str_get_str(python_device_text(part, cut ? PART_SHOWN : length, cut)), cut ? "..." : "");
}

static const char *past_space(const char *at)
{
    return at + strspn(at, " \t\r\n");
}

static size_t node_new(python_filter_t *filter, bool each, const char *from)
{
    size_t index = filter->node_count;
    filter->nodes = m_renew(node_t, filter->nodes, index, index + 1);
    filter->nodes[index] = (node_t) { .each = each, .from = (uint16_t) (from - filter->text), .first = (uint16_t) filter->step_count };
    filter->node_count++;
    return index;
}

static void step_new(python_filter_t *filter, json_path_step_t step, const char *past)
{
    filter->steps = m_renew(filter_step_t, filter->steps, filter->step_count, filter->step_count + 1);
    filter->steps[filter->step_count++] = (filter_step_t) { step, (uint16_t) (past - filter->text) };
    if (step.length > filter->longest) filter->longest = step.length;
}

/* The path at `at` into the steps, `.` being none; how many of them end with the last `[]` in *each. Where it ends. */
static const char *path_read(python_filter_t *filter, const char *at, size_t *each)
{
    const char *from = at;
    json_path_step_t step;
    size_t count = 0;
    *each = 0;
    while (*at != '/' && json_path_step(&at, count == 0, &step)) {
        step_new(filter, step, at);
        count++;
        if (!step.name) *each = count;
    }
    if (!count && (*at != '.' || (at[1] && !strchr(" \t\r\n|]},", at[1])))) refuse(from);
    return count ? at : at + 1;
}

static void value_ends(python_filter_t *filter, size_t index, const char *at)
{
    node_t *node = &filter->nodes[index];
    node->steps = (uint16_t) (filter->step_count - node->first);
    node->to = (uint16_t) (at - filter->text);
}

static const char *filter_read(python_filter_t *filter, const char *at, size_t nested);

/* `name`, `"odd name"`, either with `: .path` or `: [filter]`: one field of an object. */
static const char *field_read(python_filter_t *filter, const char *at, size_t nested)
{
    const char *from = at, *name = at + (*at == '"');
    size_t length = *at == '"' ? strcspn(name, "\"\\") : json_path_word(name);
    if (*at == '"' ? name[length] != '"' : !length) refuse(from);
    mp_obj_t key = mp_obj_new_str(name, length);
    const char *past = name + length + (*at == '"');
    at = past_space(past);
    size_t index = filter->node_count;
    if (*at != ':') {
        node_new(filter, false, from);
        step_new(filter, (json_path_step_t) { name, length }, past);
        value_ends(filter, index, past);
    } else if (*(at = past_space(at + 1)) == '[') {
        if (nested == NESTED_MAX) refuse(at);
        at = filter_read(filter, past_space(at + 1), nested + 1);
        if (*at != ']') refuse(at);
        at++;
    } else {
        size_t each;
        from = at;
        node_new(filter, false, at);
        at = path_read(filter, at, &each);
        if (each) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: '%s' can give many values, so it goes in a list: %s: [%s]"),
                                    mp_obj_str_get_str(mp_obj_new_str(from, (size_t) (at - from))), mp_obj_str_get_str(key), mp_obj_str_get_str(mp_obj_new_str(from, (size_t) (at - from))));
        value_ends(filter, index, at);
    }
    filter->nodes[index].key = key;
    filter->nodes[index].past = (uint16_t) filter->node_count;
    return past_space(at);
}

/* A path, an object, or a path `|` an object: an EACH node and its VALUE. Where it ends, past the space. */
static const char *filter_read(python_filter_t *filter, const char *at, size_t nested)
{
    size_t index = node_new(filter, true, at), each = 0;
    bool path = *at != '{';
    if (path) at = path_read(filter, at, &each);
    size_t value = node_new(filter, false, filter->text + filter->nodes[index].from);
    filter->nodes[index].steps = (uint16_t) each;
    filter->nodes[index].to = filter->nodes[value].to = (uint16_t) (at - filter->text);
    filter->nodes[value].first = (uint16_t) (filter->nodes[index].first + each);
    filter->nodes[value].steps = (uint16_t) (filter->step_count - filter->nodes[value].first);
    at = past_space(at);
    if (path && *at == '|') {
        at = past_space(at + 1);
        if (*at != '{') refuse(at);
        path = false;
    }
    if (!path) {
        filter->nodes[value].object = true;
        do at = field_read(filter, past_space(at + 1), nested);
        while (*at == ',');
        if (*at != '}') refuse(at);
        at = past_space(at + 1);
    }
    filter->nodes[index].past = filter->nodes[value].past = (uint16_t) filter->node_count;
    return at;
}

/* ------------------------------------------------------------------------------------- the document -- */

static const char *const KINDS[] = {   /* jq's words */
    [JSON_STREAM_TOKEN_OBJECT] = "object", [JSON_STREAM_TOKEN_ARRAY] = "array", [JSON_STREAM_TOKEN_STRING] = "string",
    [JSON_STREAM_TOKEN_NUMBER] = "number", [JSON_STREAM_TOKEN_TRUE] = "boolean", [JSON_STREAM_TOKEN_FALSE] = "boolean",
    [JSON_STREAM_TOKEN_NULL] = "null",
};

static bool holds(json_stream_token_t kind)
{
    return kind == JSON_STREAM_TOKEN_OBJECT || kind == JSON_STREAM_TOKEN_ARRAY;
}

/* The filter's text from a node's start to `to`, for a message. */
static const char *part(const python_filter_t *filter, const node_t *node, size_t to)
{
    return to == node->from ? "." : mp_obj_str_get_str(mp_obj_new_str(filter->text + node->from, to - node->from));
}

static const filter_step_t *step_of(const python_filter_t *filter, const node_t *node, size_t step)
{
    return &filter->steps[node->first + step];
}

/* The result being built grows by `bytes` for this node. */
static void hold(python_filter_t *filter, size_t index, size_t bytes)
{
    filter->building = index;
    filter->held += bytes;
    if (filter->held > RESULT_MAX)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: %s makes one result larger than %d bytes"),
                          part(filter, &filter->nodes[index], filter->nodes[index].to), (int) RESULT_MAX);
}

/* The value a node's step `step` starts from is of `kind`. True: the step goes into it. False: null, so null is what a
 * VALUE finds. Else what jq says of it, raised. */
static bool enters(const python_filter_t *filter, const node_t *node, size_t step, json_stream_token_t kind)
{
    const filter_step_t *next = step_of(filter, node, step);
    if (next->step.name ? kind == JSON_STREAM_TOKEN_OBJECT : holds(kind)) return true;
    bool null = kind == JSON_STREAM_TOKEN_NULL;
    if (null && !node->each) return false;
    while (null && next->step.name) next++;   /* null's members are null, down to the `[]` */
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: cannot %s %s: %s"), next->step.name ? "index" : "iterate over", KINDS[kind],
                      part(filter, node, next->past));
}

static void begin(python_filter_t *filter, size_t index, json_stream_token_t kind, mp_obj_t value);

/* The object a VALUE makes of its fields, once their base is over. */
static void assemble(python_filter_t *filter, size_t index)
{
    size_t past = filter->nodes[index].past;
    mp_obj_t made = mp_obj_new_dict(0);
    hold(filter, index, CONTAINER_BYTES);
    for (size_t field = index + 1; field < past; field = filter->nodes[field].past)
        mp_obj_dict_store(made, filter->nodes[field].key, filter->nodes[field].value);
    filter->nodes[index].value = made;
}

/* A VALUE's path is reached, by a value that is whole or a container that opens. */
static void reached(python_filter_t *filter, size_t index, json_stream_token_t kind, mp_obj_t value)
{
    node_t *node = &filter->nodes[index];
    node->done = true;
    if (node->object) {
        for (size_t field = index + 1; field < node->past; field = filter->nodes[field].past) begin(filter, field, kind, value);
        if (!holds(kind)) assemble(filter, index);
        return;
    }
    hold(filter, index, holds(kind) ? CONTAINER_BYTES : VALUE_BYTES);
    if (holds(kind)) {
        value = kind == JSON_STREAM_TOKEN_OBJECT ? mp_obj_new_dict(0) : mp_obj_new_list(0, NULL);
        node->open = mp_obj_new_list(1, &value);
    }
    node->value = value;
}

/* A VALUE's base is over: a path never reached is null, and an element's value goes to its EACH. */
static void over(python_filter_t *filter, size_t index)
{
    if (!filter->nodes[index].done && filter->nodes[index].object) reached(filter, index, JSON_STREAM_TOKEN_NULL, mp_const_none);
    if (!index || !filter->nodes[index - 1].each) return;
    mp_obj_t value = filter->nodes[index].value;
    filter->nodes[index].value = mp_const_none;
    if (index > 1) {
        mp_obj_list_append(filter->nodes[index - 1].value, value);
        return;
    }
    filter->result = value;
    filter->held = 0;
}

/* The value a node looks into arrives: whole, or a container that opens. */
static void begin(python_filter_t *filter, size_t index, json_stream_token_t kind, mp_obj_t value)
{
    node_t *node = &filter->nodes[index];
    node->base = (uint8_t) (filter->depth + 1);
    node->at = 0;
    node->hit = node->seen = node->done = false;
    node->value = mp_const_none;
    node->open = MP_OBJ_NULL;
    node->active = holds(kind);
    if (node->each && index) {
        hold(filter, index, CONTAINER_BYTES);
        node->value = mp_obj_new_list(0, NULL);
    }
    if (node->steps) enters(filter, node, 0, kind);
    else if (node->each) begin(filter, index + 1, kind, value);
    else reached(filter, index, kind, value);
    if (!node->each && !holds(kind)) over(filter, index);
}

/* A value at the step a node waits for. */
static void matched(python_filter_t *filter, size_t index, json_stream_token_t kind, mp_obj_t value)
{
    node_t *node = &filter->nodes[index];
    size_t next = node->at + 1u;
    if (next < node->steps) {
        if (!enters(filter, node, next, kind)) return;
        node->seen = false;
    } else if (node->each) {
        begin(filter, index + 1, kind, value);
    } else {
        reached(filter, index, kind, value);
    }
    if (holds(kind)) node->at++;
}

/* A value inside one that is taken whole. */
static void taken(python_filter_t *filter, size_t index, json_stream_token_t kind, mp_obj_t value)
{
    node_t *node = &filter->nodes[index];
    mp_obj_list_t *open = MP_OBJ_TO_PTR(node->open);
    mp_obj_t parent = open->items[open->len - 1];
    hold(filter, index, holds(kind) ? CONTAINER_BYTES : VALUE_BYTES);
    if (holds(kind)) value = kind == JSON_STREAM_TOKEN_OBJECT ? mp_obj_new_dict(0) : mp_obj_new_list(0, NULL);
    if (mp_obj_is_type(parent, &mp_type_dict)) mp_obj_dict_store(parent, filter->name, value);
    else mp_obj_list_append(parent, value);
    if (holds(kind)) mp_obj_list_append(node->open, value);
}

/* The node waits for the member or element that arrives in the innermost container. */
static bool waits(const python_filter_t *filter, const node_t *node)
{
    return node->active && node->open == MP_OBJ_NULL && node->base + node->at == (int) filter->depth && node->at < node->steps;
}

static bool wants(const python_filter_t *filter, const node_t *node)
{
    return waits(filter, node) && (node->hit || !step_of(filter, node, node->at)->step.name);
}

static void value_arrives(python_filter_t *filter, json_stream_token_t kind, mp_obj_t value)
{
    if (filter->depth == 1) {
        if (filter->started) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: the document is malformed by byte %d"), (int) filter->fed);   /* a second one */
        filter->started = true;
        begin(filter, 0, kind, value);
        return;
    }
    for (size_t index = filter->node_count; index-- > 0;) {   /* a node's own come after it: what it begins here waits for the next value */
        node_t *node = &filter->nodes[index];
        if (node->active && node->open != MP_OBJ_NULL) taken(filter, index, kind, value);
        else if (wants(filter, node)) matched(filter, index, kind, value);
    }
}

static void container_closes(python_filter_t *filter)
{
    for (size_t index = filter->node_count; index-- > 0;) {
        node_t *node = &filter->nodes[index];
        if (!node->active) continue;
        if (node->open != MP_OBJ_NULL) {
            mp_obj_list_t *open = MP_OBJ_TO_PTR(node->open);
            open->items[--open->len] = MP_OBJ_NULL;
            if (open->len) continue;
            node->open = MP_OBJ_NULL;
        }
        if (node->base + node->at != (int) filter->depth) continue;
        if (node->object && node->at == node->steps) assemble(filter, index);
        if (node->each && node->at < node->steps && step_of(filter, node, node->at)->step.name && !node->seen) enters(filter, node, node->at, JSON_STREAM_TOKEN_NULL);
        node->seen = true;
        if (node->at) {
            node->at--;
            continue;
        }
        node->active = false;
        if (!node->each) over(filter, index);
    }
}

/* A name starts: it is wanted whole while a value that holds it is taken. */
static void name_starts(python_filter_t *filter)
{
    filter->wanted = false;
    for (size_t index = 0; index < filter->node_count; index++)
        if (filter->nodes[index].active && filter->nodes[index].open != MP_OBJ_NULL) {
            filter->wanted = true;
            filter->building = index;
        }
}

/* The name is whole in filter->word: whether it is the one this node waits for. */
static void name_met(python_filter_t *filter, node_t *node)
{
    const filter_step_t *step = step_of(filter, node, node->at);
    node->hit = step->step.name && step->step.length == filter->word.len && !memcmp(step->step.name, filter->word.buf, filter->word.len);
    if (!node->hit) return;
    if (node->each && node->seen)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: the document has %s twice in one object"), part(filter, node, step->past));
    node->seen = true;
    node->done = false;   /* the last of a name that comes twice counts, as in jq */
    if (!node->each) node->value = mp_const_none;
}

/* A member's name, in pieces: kept whole where its value may be taken whole, else as far as it can still be one of the filter's. */
static void name_arrives(python_filter_t *filter, const char *data, size_t length, bool last)
{
    if (!filter->in_word) name_starts(filter);
    filter->in_word = !last;
    if (filter->wanted) hold(filter, filter->building, length);
    if (filter->wanted || filter->word.len <= filter->longest) vstr_add_strn(&filter->word, data, length);
    if (!last) return;
    if (filter->wanted) filter->name = python_device_text(filter->word.buf, filter->word.len, false);
    for (size_t index = 0; index < filter->node_count; index++) {
        node_t *node = &filter->nodes[index];
        if (waits(filter, node)) name_met(filter, node);
    }
    vstr_reset(&filter->word);
}

static bool any_wants(python_filter_t *filter)
{
    bool wanted = filter->depth == 1;
    for (size_t index = 0; index < filter->node_count; index++) {
        const node_t *node = &filter->nodes[index];
        if ((node->active && node->open != MP_OBJ_NULL) || wants(filter, node)) {
            filter->building = index;
            wanted = true;
        }
    }
    return wanted;
}

static void on_token(void *context, json_stream_token_t token, const char *data, size_t length, bool last)
{
    python_filter_t *filter = context;
    if (!filter->depth) {   /* the wrapper python_filter_new() opens, so a bare scalar parses */
        filter->depth = 1;
        return;
    }
    if (token == JSON_STREAM_TOKEN_NAME) {
        name_arrives(filter, data, length, last);
        return;
    }
    if (token == JSON_STREAM_TOKEN_CLOSE) {
        if (filter->depth == 1 && !filter->ending) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: the document is malformed by byte %d"), (int) filter->fed);
        container_closes(filter);
        filter->depth--;
        return;
    }
    if (holds(token)) {
        if (filter->depth > DEPTH_MAX) mp_raise_ValueError(MP_ERROR_TEXT("json: nested deeper than 16"));
        value_arrives(filter, token, MP_OBJ_NULL);
        filter->depth++;
        return;
    }
    if (!filter->in_word) filter->wanted = any_wants(filter);
    mp_obj_t value = mp_const_none;
    if (token == JSON_STREAM_TOKEN_STRING) {
        filter->in_word = !last;
        if (filter->wanted) {
            hold(filter, filter->building, length);
            vstr_add_strn(&filter->word, data, length);
        }
        if (!last) return;
        if (filter->wanted) value = python_device_text(filter->word.buf, filter->word.len, false);
        vstr_reset(&filter->word);
    } else if (filter->wanted) {
        value = (mp_obj_t) python_json_scalar(data, length);
    }
    if (filter->wanted) value_arrives(filter, token, value);
}

/* ------------------------------------------------------------------------------------- lumilang.json.stream(filter) -- */

static const mp_obj_type_t filter_type;

static size_t free_slot(void)
{
    size_t slot = 0;
    while (slot < DOCUMENTS_MAX && s_open[slot]) slot++;
    return slot;
}

python_filter_t *python_filter_new(mp_obj_t source)
{
    python_filter_t *filter = mp_obj_malloc_with_finaliser(python_filter_t, &filter_type);
    memset((char *) filter + sizeof filter->base, 0, sizeof *filter - sizeof filter->base);
    filter->slot = -1;
    filter->source = source;
    size_t length;
    if (!mp_obj_is_str(source)) mp_raise_TypeError(MP_ERROR_TEXT("json: a filter is one str, as jq has it: '.items[].id'"));
    filter->text = mp_obj_str_get_data(source, &length);
    if (length != strlen(filter->text) || length > UINT16_MAX) mp_raise_ValueError(MP_ERROR_TEXT("json: a filter is under 64 KB and holds no NUL"));
    const char *end = filter_read(filter, past_space(filter->text), 1);
    if (*end) refuse(end);
    filter->name = mp_const_none;
    vstr_init(&filter->word, 32);
    if (free_slot() == DOCUMENTS_MAX) gc_collect();   /* closes those the script dropped */
    size_t slot = free_slot();
    if (slot == DOCUMENTS_MAX) mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("json: 4 documents are being read; close one"));
    s_open[slot] = json_stream_open_tokens(on_token, filter);
    if (!s_open[slot]) mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("json: no memory for a stream"));
    filter->slot = (int) slot;
    json_stream_feed(s_open[slot], "[", 1);
    return filter;
}

/* Raised while the document was read: the filter is closed, and a heap that ran out names what took the last of it. */
static MP_NORETURN void broke(python_filter_t *filter, void *raised)
{
    python_filter_close(filter);
    if (((mp_obj_base_t *) raised)->type == &mp_type_MemoryError) {
        const node_t *node = &filter->nodes[filter->building];
        for (size_t index = 0; index < filter->node_count; index++) filter->nodes[index].value = filter->nodes[index].open = MP_OBJ_NULL;
        gc_collect();
        mp_raise_msg_varg(&mp_type_MemoryError, MP_ERROR_TEXT("json: no memory left for %s"), part(filter, node, node->to));
    }
    nlr_jump(raised);
}

/* One byte at a time: a result is handed out before the next is begun. */
#define FEED_ASKS 256u   /* bytes between two looks at the bound */

mp_obj_t python_filter_feed(python_filter_t *filter, const char *data, size_t length, size_t *used)
{
    if (filter->slot < 0) mp_raise_ValueError(MP_ERROR_TEXT("json: the stream is closed"));
    nlr_buf_t jump;
    if (nlr_push(&jump)) broke(filter, jump.ret_val);
    size_t at = 0;
    bool good = true;
    while (at < length && good && filter->result == MP_OBJ_NULL) {
        if (++filter->fed % FEED_ASKS == 0) python_vm_ask();   /* a wide filter visits each of its nodes for every token */
        good = json_stream_feed(s_open[filter->slot], data + at++, 1);
    }
    if (!good) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: the document is malformed by byte %d"), (int) filter->fed);
    nlr_pop();
    *used = at;
    mp_obj_t result = filter->result;
    filter->result = MP_OBJ_NULL;
    return result;
}

mp_obj_t python_filter_end(python_filter_t *filter)
{
    if (filter->slot < 0) mp_raise_ValueError(MP_ERROR_TEXT("json: the stream is closed"));
    nlr_buf_t jump;
    if (nlr_push(&jump)) broke(filter, jump.ret_val);
    filter->ending = true;
    json_stream_t *stream = s_open[filter->slot];
    if (filter->depth != 1 || !json_stream_feed(stream, "]", 1) || !json_stream_end(stream) || !filter->started)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: the document ends unfinished at byte %d"), (int) filter->fed);
    nlr_pop();
    python_filter_close(filter);
    mp_obj_t result = filter->result;
    filter->result = MP_OBJ_NULL;
    return result;
}

/* A filter is one str; a list of paths is the call before filters. */
static mp_obj_t json_open(size_t count, const mp_obj_t *arguments, mp_map_t *named)
{
    bool filter = count == 1 && !named->used && mp_obj_is_str(arguments[0]);
    return filter ? MP_OBJ_FROM_PTR(python_filter_new(arguments[0])) : python_paths_open(false, count, arguments, named);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(json_open_obj, 1, json_open);   // namecheck: ok MicroPython's macro

/* close(): a document that is not read to its end. */
static mp_obj_t stream_close(mp_obj_t self)
{
    python_filter_close(MP_OBJ_TO_PTR(self));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(stream_close_obj, stream_close);   // namecheck: ok MicroPython's macro

/* feed(chunk): the results this str or bytes chunk completes. */
static mp_obj_t stream_feed(mp_obj_t self, mp_obj_t chunk)
{
    size_t length;
    const char *data = mp_obj_str_get_data(chunk, &length);
    mp_obj_t results = mp_obj_new_list(0, NULL);
    for (size_t used; ; data += used, length -= used) {
        mp_obj_t result = python_filter_feed(MP_OBJ_TO_PTR(self), data, length, &used);
        if (result == MP_OBJ_NULL) return results;
        mp_obj_list_append(results, result);
    }
}
static MP_DEFINE_CONST_FUN_OBJ_2(stream_feed_obj, stream_feed);   // namecheck: ok MicroPython's macro

/* end(): the source ended. The results that were waiting for that: a document that is one number is whole only now. */
static mp_obj_t stream_end(mp_obj_t self)
{
    mp_obj_t result = python_filter_end(MP_OBJ_TO_PTR(self));
    return mp_obj_new_list(result != MP_OBJ_NULL, &result);
}
static MP_DEFINE_CONST_FUN_OBJ_1(stream_end_obj, stream_end);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t stream_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR_feed), MP_ROM_PTR(&stream_feed_obj) },
    { MP_ROM_QSTR(MP_QSTR_end), MP_ROM_PTR(&stream_end_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&stream_close_obj) },
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&stream_close_obj) },
};
static MP_DEFINE_CONST_DICT(stream_locals, stream_locals_table);   // namecheck: ok MicroPython's macro

static MP_DEFINE_CONST_OBJ_TYPE(filter_type, MP_QSTR_json_stream, MP_TYPE_FLAG_NONE, locals_dict, &stream_locals);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t json_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_json) },
    { MP_ROM_QSTR(MP_QSTR_stream), MP_ROM_PTR(&json_open_obj) },
};
static MP_DEFINE_CONST_DICT(json_globals, json_globals_table);   // namecheck: ok MicroPython's macro
const mp_obj_module_t json_stream_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &json_globals };
