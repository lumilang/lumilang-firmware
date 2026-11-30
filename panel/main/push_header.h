/* @req DEV-14 @req PLG-46 @req PLG-47 @req PLG-103 @req PLG-133
 * The begin header a firmware or plugin push over the broker opens with, and the checks both pushes make of it. No
 * ESP-IDF here: the host tier compiles and tests it (panel/test/test_push_header.c). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pluginfs.h"

/* A set's primary member takes one PluginFS entry, so `set` and `requires` name at most this many more. */
#define PUSH_HEADER_LIST_MAX ((int) PLUGINFS_MAX_ENTRIES - 1)

/* A member named twice counts once, its first; each field is NULL when absent or of another type. */
typedef struct push_header {
    struct json_pick *pick;
    const char *id, *sha256, *version, *target, *kind;   /* strings */
    const char *size;                                    /* a number, as written */
} push_header_t;

/* `text` up to its NUL or `length`; false when that is no whole JSON document, or on no memory. Bytes after the
 * document are ignored. */
bool push_header_read(push_header_t *header, const char *text, size_t length);

void push_header_close(push_header_t *header);

/* The firmware push's refusal (size, sha256, then a `target` other than `chip`), NULL with `size` and `want` filled. */
const char *push_header_firmware(const push_header_t *header, const char *chip, uint32_t *size, uint8_t want[32]);

/* A plugin push's member and the ones it names (PLG-47). */
typedef struct {
    char     id[PLUGINFS_PLUGIN_ID_LEN];
    uint32_t size;
    uint8_t  want[32];
    char     version[PLUGINFS_VERSION_LEN];    /* "1" when the header names none */
    char     required_ids[PUSH_HEADER_LIST_MAX][PLUGINFS_PLUGIN_ID_LEN];
    int      required_count;
    char     member_ids[PUSH_HEADER_LIST_MAX][PLUGINFS_PLUGIN_ID_LEN];
    uint32_t member_sizes[PUSH_HEADER_LIST_MAX];
    uint8_t  member_digests[PUSH_HEADER_LIST_MAX][32];
    char     member_versions[PUSH_HEADER_LIST_MAX][PLUGINFS_VERSION_LEN];
    int      member_count;
} push_plugin_t;

/* The plugin push's refusal (its own id, size and sha256, then `requires`, then each `set` member's), NULL with
 * `plugin` filled. */
const char *push_header_plugin(const push_header_t *header, push_plugin_t *plugin);

/* Whether every name in the optional `caps` array is announced; false with the first that is not, or why, in
 * `missing`. @req PLG-103 */
bool push_header_caps(const push_header_t *header, bool (*announced)(const char *name, const void *context), const void *context,
                      char *missing, size_t room);
