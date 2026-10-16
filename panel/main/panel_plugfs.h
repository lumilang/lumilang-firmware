#pragma once
/*
 * @req PLG-107
 *
 * This board's plugin storage: the one PluginFS mount, the lock every touch
 * of it takes, and what a screen or a receiver asks of it (list, find,
 * remove, lend bytes to a stored app). Compiled into every image; the debug
 * broker's receiver (panel_plug_mqtt.c, PANEL_MQTT_PLUG) and the store
 * installer (panel_plug_install.c) are two writers of it.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pluginfs.h"

/* One PluginFS entry, copied out: a pointer would not survive the lock. */
typedef struct {
    char     id[PLUGINFS_PLUGIN_ID_LEN];
    char     version[PLUGINFS_VERSION_LEN];
    uint32_t length;
} panel_plugfs_entry_t;

#define PANEL_PLUGFS_LIST_MAX PLUGINFS_MAX_ENTRIES

/* Mount (formatting a blank partition once) and register the lend of stored
 * bytes to plug_open(). Safe to call again; a target with no `storage`
 * partition stays unmounted and every call below refuses by name. */
void panel_plugfs_mount(void);

/* The mounted PluginFS, or NULL. Every touch of it holds the lock. */
pluginfs_t *panel_plugfs_fs(void);
void panel_plugfs_lock(void);
void panel_plugfs_unlock(void);

/* An external writer holds the single write session: the broker receiver must
 * neither supersede nor drop it. Set and cleared under the lock. */
void panel_plugfs_hold(bool held);
bool panel_plugfs_held(void);

const char *panel_plugfs_error_name(pluginfs_err_t code);

/* Copies every occupied entry into `out` (room for `max`) and returns how many
 * the board has, which may exceed `max`. Zero with no storage. */
size_t panel_plugfs_list(panel_plugfs_entry_t *out, size_t max);
bool panel_plugfs_find(const char *id, panel_plugfs_entry_t *out);

/* Removes `id`; false with the sentence in `why` when storage is unmounted,
 * a writer is open, the id is pinned or absent. The _locked form is for a
 * caller already holding the lock. */
bool panel_plugfs_remove(const char *id, char *why, size_t why_size);
bool panel_plugfs_remove_locked(const char *id, char *why, size_t why_size);

/* Remember the heap copy a plugin now runs as its override of `id`, freeing
 * the previous one; the lock is held by the caller. */
void panel_plugfs_loaded_set(const char *id, uint8_t *bytes, uint32_t length);
