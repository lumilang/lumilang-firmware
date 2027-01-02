/* @req DEV-14 @req PLG-46 @req PLG-47 @req PLG-103 @req PLG-133 */
#include "push_header.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json_pick.h"
#include "panel_ota_mqtt.h"   /* panel_ota_mqtt_hex32() */
#include "plug_request.h"     /* plug_request_id_ok() */
#include "store_url.h"        /* store_target_ok() */

enum {
    ID, SIZE, SHA256, VERSION, TARGET, KIND, REQUIRES, REQUIRED, SET, MEMBER,
    MEMBER_ID, MEMBER_SIZE, MEMBER_SHA256, MEMBER_VERSION, CAPS, CAP, PATHS,
};
static const char *const HEADER_PATHS[PATHS] = {
    ".id", ".size", ".sha256", ".version", ".target", ".kind", ".requires", ".requires[]", ".set", ".set[]",
    ".set[].id", ".set[].size", ".set[].sha256", ".set[].version", ".caps", ".caps[]",
};

/* Value `index`'s text when it is of `kind`, else NULL. */
static const char *text_of(const json_pick_t *pick, size_t index, json_stream_kind_t kind)
{
    return json_pick_kind(pick, index) == kind ? json_pick_text(pick, index) : NULL;
}

bool push_header_read(push_header_t *header, const char *text, size_t length)
{
    memset(header, 0, sizeof *header);
    header->pick = text ? json_pick_read(HEADER_PATHS, PATHS, text, strnlen(text, length)) : NULL;
    if (!header->pick) {
        return false;
    }
    header->id = json_pick_first(header->pick, ID, JSON_STREAM_STRING);
    header->sha256 = json_pick_first(header->pick, SHA256, JSON_STREAM_STRING);
    header->version = json_pick_first(header->pick, VERSION, JSON_STREAM_STRING);
    header->target = json_pick_first(header->pick, TARGET, JSON_STREAM_STRING);
    header->kind = json_pick_first(header->pick, KIND, JSON_STREAM_STRING);
    header->size = json_pick_first(header->pick, SIZE, JSON_STREAM_NUMBER);
    return true;
}

void push_header_close(push_header_t *header)
{
    json_pick_close(header->pick);
    header->pick = NULL;
}

/* A positive size; one past UINT32_MAX is held at UINT32_MAX, which no partition fits. */
static const char *size_of(const char *text, uint32_t *size)
{
    double value = text ? strtod(text, NULL) : 0;
    if (value <= 0) {
        return "the header names no size";
    }
    *size = value >= (double) UINT32_MAX ? UINT32_MAX : (uint32_t) value;
    return NULL;
}

static const char *digest_of(const char *text, uint8_t want[32])
{
    return text && panel_ota_mqtt_hex32(text, want) ? NULL : "the header names no sha256, or not 64 hex characters of one";
}

const char *push_header_firmware(const push_header_t *header, const char *chip, uint32_t *size, uint8_t want[32])
{
    uint32_t declared = 0;
    const char *why = size_of(header->size, &declared);
    why = why ? why : digest_of(header->sha256, want);
    if (!why && header->target && !store_target_ok(header->target, chip)) {
        why = "the header names another chip's target";   /* it would write, boot and fall back without a word */
    }
    if (!why) {
        *size = declared;
    }
    return why;
}

/* One member's id, size, sha256 and version, checked; the id joins the store's file names, so its charset too. */
static const char *member_of(const char *id, const char *size_text, const char *sha256, const char *version,
                             char id_out[PLUGINFS_PLUGIN_ID_LEN], uint32_t *size, uint8_t want[32],
                             char version_out[PLUGINFS_VERSION_LEN])
{
    if (!plug_request_id_ok(id)) {
        return "the header names no plugin id, or one too long or too strange "
               "to store (A-Z a-z 0-9 . _ - only)";
    }
    const char *why = size_of(size_text, size);
    why = why ? why : digest_of(sha256, want);
    if (!why) {
        snprintf(id_out, PLUGINFS_PLUGIN_ID_LEN, "%s", id);
        snprintf(version_out, PLUGINFS_VERSION_LEN, "%s", version ? version : "1");
    }
    return why;
}

/* Whether the optional member at `path` is absent or an array. */
static bool list_shape(const json_pick_t *pick, size_t path)
{
    json_stream_kind_t kind;
    return !json_pick_has(pick, path, &kind) || kind == JSON_STREAM_ARRAY;
}

static const char *read_required(const json_pick_t *pick, push_plugin_t *plugin)
{
    if (!list_shape(pick, REQUIRES)) {
        return "\"requires\" is not an array";
    }
    for (size_t index = 0; index < json_pick_count(pick); index++) {
        if (json_pick_path(pick, index) != REQUIRED) {
            continue;
        }
        if (plugin->required_count >= PUSH_HEADER_LIST_MAX) {
            return "\"requires\" names more plugins than a single push can declare";
        }
        const char *name = text_of(pick, index, JSON_STREAM_STRING);
        if (!name || !*name || strlen(name) >= PLUGINFS_PLUGIN_ID_LEN) {
            return "\"requires\" names something that is not a plugin id";
        }
        snprintf(plugin->required_ids[plugin->required_count++], PLUGINFS_PLUGIN_ID_LEN, "%s", name);
    }
    return NULL;
}

/* The `set` member whose value is `index`. */
static const char *read_member(const json_pick_t *pick, size_t index, push_plugin_t *plugin)
{
    int slot = plugin->member_count;
    const char *why = member_of(json_pick_within(pick, index, MEMBER_ID, JSON_STREAM_STRING),
                                json_pick_within(pick, index, MEMBER_SIZE, JSON_STREAM_NUMBER),
                                json_pick_within(pick, index, MEMBER_SHA256, JSON_STREAM_STRING),
                                json_pick_within(pick, index, MEMBER_VERSION, JSON_STREAM_STRING),
                                plugin->member_ids[slot], &plugin->member_sizes[slot], plugin->member_digests[slot],
                                plugin->member_versions[slot]);
    plugin->member_count += !why;
    return why;
}

static const char *read_members(const json_pick_t *pick, push_plugin_t *plugin)
{
    if (!list_shape(pick, SET)) {
        return "\"set\" is not an array";
    }
    for (size_t index = 0; index < json_pick_count(pick); index++) {
        if (json_pick_path(pick, index) != MEMBER) {
            continue;
        }
        if (plugin->member_count >= PUSH_HEADER_LIST_MAX) {
            return "\"set\" names more sibling members than a single push can admit at once";
        }
        const char *why = read_member(pick, index, plugin);
        if (why) {
            return why;
        }
    }
    return NULL;
}

const char *push_header_plugin(const push_header_t *header, push_plugin_t *plugin)
{
    memset(plugin, 0, sizeof *plugin);
    const char *why = member_of(header->id, header->size, header->sha256, header->version, plugin->id, &plugin->size,
                                plugin->want, plugin->version);
    why = why ? why : read_required(header->pick, plugin);
    return why ? why : read_members(header->pick, plugin);
}

bool push_header_caps(const push_header_t *header, bool (*announced)(const char *name, const void *context), const void *context,
                      char *missing, size_t room)
{
    if (!list_shape(header->pick, CAPS)) {
        snprintf(missing, room, "(caps is not an array)");
        return false;
    }
    for (size_t index = 0; index < json_pick_count(header->pick); index++) {
        const char *name = text_of(header->pick, index, JSON_STREAM_STRING);
        if (json_pick_path(header->pick, index) == CAP && (!name || !announced(name, context))) {
            snprintf(missing, room, "%s", name ? name : "(not a name)");
            return false;
        }
    }
    return true;
}
