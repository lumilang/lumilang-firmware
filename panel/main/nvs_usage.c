/* @req DEV-46. Used, free and total NVS entries, the namespace count, and the namespaces holding most entries. */
#include "nvs_usage.h"

#ifdef ESP_PLATFORM
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "nvs.h"

static nvs_usage_t s_usage;

static size_t entries_in(const char *name)
{
    nvs_handle_t handle;
    size_t entries = 0;
    if (nvs_open(name, NVS_READONLY, &handle) == ESP_OK) {
        (void) nvs_get_used_entry_count(handle, &entries);   /* leaves 0 when it fails */
        nvs_close(handle);
    }
    return entries;
}

static bool ranked(const char *name)
{
    for (int rank = 0; rank < NVS_USAGE_TOP; rank++) {
        if (!strcmp(s_usage.top[rank].name, name)) {
            return true;
        }
    }
    return false;
}

static void rank_namespace(const char *name, size_t entries)
{
    int rank = NVS_USAGE_TOP;
    while (rank > 0 && entries > s_usage.top[rank - 1].entries) {
        rank--;
    }
    if (rank == NVS_USAGE_TOP) {
        return;
    }
    memmove(&s_usage.top[rank + 1], &s_usage.top[rank], (NVS_USAGE_TOP - 1 - rank) * sizeof(s_usage.top[0]));
    snprintf(s_usage.top[rank].name, sizeof(s_usage.top[rank].name), "%s", name);
    s_usage.top[rank].entries = entries;
}

/* Each entries_in() reads every used entry from flash, so this runs only when the counts moved. */
static void rank_namespaces(void)
{
    memset(s_usage.top, 0, sizeof(s_usage.top));
    char previous[sizeof(s_usage.top[0].name)] = "";
    nvs_iterator_t cursor = NULL;
    esp_err_t found = nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY, &cursor);
    while (found == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(cursor, &info);
        if (strcmp(info.namespace_name, previous) && !ranked(info.namespace_name)) {
            rank_namespace(info.namespace_name, entries_in(info.namespace_name));
        }
        snprintf(previous, sizeof(previous), "%s", info.namespace_name);
        found = nvs_entry_next(&cursor);
    }
    nvs_release_iterator(cursor);
}

const nvs_usage_t *nvs_usage_read(void)
{
    nvs_stats_t stats;
    if (nvs_get_stats(NULL, &stats) != ESP_OK) {
        return NULL;
    }
    /* A rewrite of the same size moves only free entries, so it costs no walk; the ranking may lag such a move. */
    if (stats.used_entries != s_usage.used || stats.namespace_count != s_usage.namespaces) {
        rank_namespaces();
        s_usage.used = stats.used_entries;
        s_usage.namespaces = stats.namespace_count;
    }
    s_usage.free = stats.free_entries;
    s_usage.total = stats.total_entries;
    return &s_usage;
}
#else
const nvs_usage_t *nvs_usage_read(void)
{
    return NULL;
}
#endif
