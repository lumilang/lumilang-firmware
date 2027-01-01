#pragma once
/*
 * `json_pick` - the values at a set of paths, kept whole and in document order, for a caller that reads a short
 * message member by member (PLG-133). Built on json_stream with JSON_STREAM_CONTAINERS and JSON_STREAM_FIRST_DOCUMENT.
 * A member named twice counts once, its first, as does every member under it; each array element counts. Paths
 * are json_stream's, jq's, and every path's parent (the path without its last step, spelled alike) must be in the set as well.
 */
#include <stdbool.h>
#include <stddef.h>

#include "json_stream.h"

typedef struct json_pick json_pick_t;

/* Start reading for `paths`, no value longer than `longest` bytes. NULL when a path does not parse, a parent is
 * missing, or on no memory. Hazard: the path strings are read in place until json_pick_close(). */
json_pick_t *json_pick_open(const char *const paths[], size_t path_count, size_t longest);

/* The next bytes, in order, once each. False once the document is refused, a value is longer than `longest`, or
 * memory ran out; bytes after the first whole document are ignored. */
bool json_pick_feed(json_pick_t *pick, const void *data, size_t length);

/* No more bytes: true when they made one whole document and every value was kept. */
bool json_pick_end(json_pick_t *pick);

/* open, one feed of `length` bytes and end; NULL when any of them fails. */
json_pick_t *json_pick_read(const char *const paths[], size_t path_count, const char *text, size_t length);

/* How many values were kept; values are numbered in document order. */
size_t json_pick_count(const json_pick_t *pick);

/* Value `index`'s path, as an index into the `paths` given to json_pick_open(). */
size_t json_pick_path(const json_pick_t *pick, size_t index);

json_stream_kind_t json_pick_kind(const json_pick_t *pick, size_t index);

/* Value `index`'s text, NUL-terminated: a string decoded and cut at an embedded NUL, a number or literal as written,
 * `{` or `[` for a container. Hazard: a later feed may move it. */
const char *json_pick_text(const json_pick_t *pick, size_t index);

/* The first value at `path`: true and its kind when there is one. */
bool json_pick_has(const json_pick_t *pick, size_t path, json_stream_kind_t *kind);

/* The first value at `path` when it is of `kind`, else NULL. */
const char *json_pick_first(const json_pick_t *pick, size_t path, json_stream_kind_t kind);

/* The same, inside the occurrence of a container that value `index` opened: an array element or a member object.
 * `path` must be one of that container's own members. */
const char *json_pick_within(const json_pick_t *pick, size_t index, size_t path, json_stream_kind_t kind);

void json_pick_close(json_pick_t *pick);
