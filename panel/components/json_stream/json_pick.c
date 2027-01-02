/* @req PLG-133 @req PLG-59 */
#include "json_pick.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* One kept value; its text lives at `offset` in the text arena, which may move until the document ends. */
typedef struct {
    size_t  path;
    size_t  offset;
    uint8_t kind;
} pick_value_t;

typedef struct {
    int  parent;    /* index of the parent path, -1 for a member of the root */
    bool element;   /* the last step is `[]` */
    bool live;      /* its latest value is one a first-member reader reaches */
    bool taken;     /* a value already arrived inside the parent's latest occurrence */
} pick_path_t;

struct json_pick {
    json_stream_t *stream;
    char          *scratch;
    pick_value_t  *values;
    size_t         value_count, value_room;
    char          *text;
    size_t         text_used, text_room;
    bool           failed;
    size_t         path_count;
    pick_path_t    paths[];
};

/* The path in `paths` that `paths[index]` is one step below: its index, -1 at the root, -2 when it is missing;
 * `element`: that step is `[]`. */
static int parent_of(const char *const paths[], size_t path_count, size_t index, bool *element)
{
    json_path_step_t step;
    const char *at = paths[index], *last = at, *next = at;
    while (json_path_step(&next, next == paths[index], &step)) {
        *element = !step.name;
        last = at;
        at = next;
    }
    size_t length = (size_t) (last - paths[index]);
    if (length == 0) {
        return -1;
    }
    for (size_t other = 0; other < path_count; other++) {
        if (paths[other] && strlen(paths[other]) == length && !memcmp(paths[other], paths[index], length)) {
            return (int) other;
        }
    }
    return -2;
}

/* Grow `*buffer` of `*room` elements of `size` bytes to hold `wanted`; false on no memory. */
static bool room_for(void **buffer, size_t *room, size_t wanted, size_t size)
{
    if (wanted <= *room) {
        return true;
    }
    size_t grown = *room ? *room : 8;
    while (grown < wanted) {
        if (grown > SIZE_MAX / 2 / size) {
            return false;
        }
        grown *= 2;
    }
    void *moved = realloc(*buffer, grown * size);
    if (!moved) {
        return false;
    }
    *buffer = moved;
    *room = grown;
    return true;
}

static void keep(json_pick_t *pick, size_t path, json_stream_kind_t kind, const char *data, size_t length)
{
    if (!room_for((void **) &pick->values, &pick->value_room, pick->value_count + 1, sizeof *pick->values)
        || !room_for((void **) &pick->text, &pick->text_room, pick->text_used + length + 1, 1)) {
        pick->failed = true;
        return;
    }
    memcpy(pick->text + pick->text_used, data, length);
    pick->text[pick->text_used + length] = '\0';
    pick->values[pick->value_count++] = (pick_value_t) {path, pick->text_used, (uint8_t) kind};
    pick->text_used += length + 1;
}

/* A container opened at `path`: what was taken below its previous occurrence no longer counts. */
static void reopen(json_pick_t *pick, size_t path)
{
    for (size_t child = 0; child < pick->path_count; child++) {
        if (pick->paths[child].parent == (int) path) {
            pick->paths[child].taken = false;
        }
    }
}

static void on_value(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    json_pick_t *pick = context;
    if (pick->failed || truncated) {
        pick->failed = true;
        return;
    }
    pick_path_t *at = &pick->paths[path];
    bool live = at->parent < 0 || pick->paths[at->parent].live;
    if (!at->element) {
        live = live && !at->taken;
        at->taken = true;
    }
    at->live = live;
    json_stream_kind_t kind = json_stream_value_kind(pick->stream);
    if (kind == JSON_STREAM_OBJECT || kind == JSON_STREAM_ARRAY) {
        reopen(pick, path);
    }
    if (live) {
        keep(pick, path, kind, data, length);
    }
}

json_pick_t *json_pick_open(const char *const paths[], size_t path_count, size_t longest)
{
    if (!paths || path_count == 0 || path_count > (SIZE_MAX - sizeof(json_pick_t)) / sizeof(pick_path_t)) {
        return NULL;
    }
    json_pick_t *pick = calloc(1, sizeof *pick + path_count * sizeof(pick_path_t));
    if (!pick) {
        return NULL;
    }
    pick->path_count = path_count;
    bool parents = true;
    for (size_t index = 0; index < path_count && parents; index++) {
        if (!paths[index]) {
            parents = false;
            break;
        }
        pick->paths[index].parent = parent_of(paths, path_count, index, &pick->paths[index].element);
        parents = pick->paths[index].parent != -2;
    }
    pick->scratch = parents ? malloc(longest ? longest : 1) : NULL;
    pick->stream = pick->scratch ? json_stream_open(paths, path_count, pick->scratch, longest ? longest : 1, on_value, pick)
                                 : NULL;
    if (!pick->stream) {
        json_pick_close(pick);
        return NULL;
    }
    json_stream_options(pick->stream, JSON_STREAM_CONTAINERS | JSON_STREAM_FIRST_DOCUMENT);
    return pick;
}

bool json_pick_feed(json_pick_t *pick, const void *data, size_t length)
{
    return pick && json_stream_feed(pick->stream, data, length) && !pick->failed;
}

bool json_pick_end(json_pick_t *pick)
{
    return pick && json_stream_end(pick->stream) && !pick->failed;
}

json_pick_t *json_pick_read(const char *const paths[], size_t path_count, const char *text, size_t length)
{
    json_pick_t *pick = text ? json_pick_open(paths, path_count, length) : NULL;
    if (pick && json_pick_feed(pick, text, length) && json_pick_end(pick)) {
        return pick;
    }
    json_pick_close(pick);
    return NULL;
}

size_t json_pick_count(const json_pick_t *pick)
{
    return pick ? pick->value_count : 0;
}

size_t json_pick_path(const json_pick_t *pick, size_t index)
{
    return pick->values[index].path;
}

json_stream_kind_t json_pick_kind(const json_pick_t *pick, size_t index)
{
    return (json_stream_kind_t) pick->values[index].kind;
}

const char *json_pick_text(const json_pick_t *pick, size_t index)
{
    return pick->text + pick->values[index].offset;
}

bool json_pick_has(const json_pick_t *pick, size_t path, json_stream_kind_t *kind)
{
    for (size_t index = 0; index < json_pick_count(pick); index++) {
        if (pick->values[index].path == path) {
            *kind = json_pick_kind(pick, index);
            return true;
        }
    }
    return false;
}

const char *json_pick_first(const json_pick_t *pick, size_t path, json_stream_kind_t kind)
{
    for (size_t index = 0; index < json_pick_count(pick); index++) {
        if (pick->values[index].path == path) {
            return pick->values[index].kind == kind ? json_pick_text(pick, index) : NULL;
        }
    }
    return NULL;
}

const char *json_pick_within(const json_pick_t *pick, size_t index, size_t path, json_stream_kind_t kind)
{
    size_t container = json_pick_path(pick, index);
    for (size_t at = index + 1; at < json_pick_count(pick) && pick->values[at].path != container; at++) {
        if (pick->values[at].path == path) {
            return pick->values[at].kind == kind ? json_pick_text(pick, at) : NULL;
        }
    }
    return NULL;
}

void json_pick_close(json_pick_t *pick)
{
    if (pick) {
        json_stream_close(pick->stream);
        free(pick->scratch);
        free(pick->values);
        free(pick->text);
        free(pick);
    }
}
